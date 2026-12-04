#include "macros.h"

#include "emulatorHost.h"
#include "fileAccess.h"
#include "log.h"

#include "graphics/host_gpu/shaderWatch.h"

#include <windows.h>
#include <fileapifromapp.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <cwchar>
#include <cwctype>
#include <memory>
#include <mutex>
#include <optional>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

// The file format, the conditions and the recording follow docs/macros.md.
namespace Kyty::Uwp::Macros {

namespace {

namespace ShaderWatch = Libs::Graphics::ShaderWatch;

constexpr int      FORMAT_VERSION = 1;
constexpr uint64_t MAX_FILE_BYTES = 64 * 1024;
// How often a wait looks at its conditions and at the loops' `until`: more than once a frame.
constexpr DWORD TICK_MS = 4;
// A recording: a stick counts as moved when it moves this far (of 100), and as at rest closer to the middle than this; at most a line per this
// many milliseconds per stick; waits rounded to this many milliseconds.
constexpr int      STICK_STEP       = 5;
constexpr uint64_t STICK_LINE_MS    = 100;
constexpr uint64_t RECORD_ROUND_MS  = 10;

struct ButtonName {
	std::string_view name;
	uint32_t         bit;
};
constexpr ButtonName BUTTON_NAMES[] = {
    {"cross", Pad::PAD_BUTTON_CROSS}, {"circle", Pad::PAD_BUTTON_CIRCLE}, {"square", Pad::PAD_BUTTON_SQUARE},     {"triangle", Pad::PAD_BUTTON_TRIANGLE},
    {"l1", Pad::PAD_BUTTON_L1},       {"r1", Pad::PAD_BUTTON_R1},         {"l2", Pad::PAD_BUTTON_L2},             {"r2", Pad::PAD_BUTTON_R2},
    {"l3", Pad::PAD_BUTTON_L3},       {"r3", Pad::PAD_BUTTON_R3},         {"options", Pad::PAD_BUTTON_OPTIONS},   {"touchpad", Pad::PAD_BUTTON_TOUCH_PAD},
    {"up", Pad::PAD_BUTTON_UP},       {"down", Pad::PAD_BUTTON_DOWN},     {"left", Pad::PAD_BUTTON_LEFT},         {"right", Pad::PAD_BUTTON_RIGHT}};

uint64_t NowMs() {
	return GetTickCount64();
}

// When the game presented its first frame (NowMs; 0 before), whether Start ran, and whether the file ran to its end.
std::atomic<uint64_t> g_first_frame_ms {0};
std::atomic_bool      g_enabled {false};
std::atomic_bool      g_done {false};

// The game time: since the game's first presented frame.
uint64_t GameMs() {
	const uint64_t first = g_first_frame_ms.load();
	return first == 0 ? 0 : NowMs() - first;
}

// ---- Reading a file

struct Condition {
	enum class Kind { Time, Log, Shader };
	Kind        kind = Kind::Time;
	uint64_t    ms   = 0; // Time: the game time
	std::string text;     // Log: the text a line contains
	uint64_t    hash = 0; // Shader: the game shader's hash
};

enum class Op { Press, Hold, Release, ReleaseAll, Wait, WaitUntil, At, Stick, Loop, End };

struct Command {
	Op                       op   = Op::Wait;
	int                      line = 0;
	uint32_t                 buttons = 0;  // Press, Hold, Release
	uint64_t                 ms      = 0;  // Press, Wait, Stick: how long (Stick 0: until changed); At: the game time
	int                      stick   = 0;  // Stick: 0 left, 1 right
	uint8_t                  x       = 128; // Stick: the pad's axes
	uint8_t                  y       = 128;
	uint32_t                 count   = 0;  // Loop: passes (0: until the game ends, or until `until`)
	std::optional<Condition> until;        // WaitUntil, Loop until
	std::optional<uint64_t>  within;       // WaitUntil, Loop until: gives up after this long
	size_t                   match   = 0;  // Loop: its End; End: its Loop
};

struct Program {
	std::vector<Command>     commands;
	std::vector<std::string> notes; // logged after the file's first line
	int                      error_line = 0;
	std::string              error;
};

struct Token {
	std::string text;
	bool        quoted = false;
};

// The words of a line in lower case, and its quoted texts as they are; # starts a comment. False for a quote that is not closed.
bool Tokenize(std::string_view line, std::vector<Token>& tokens) {
	tokens.clear();
	size_t i = 0;
	while (i < line.size()) {
		const char c = line[i];
		if (c == ' ' || c == '\t' || c == '\r') {
			i++;
			continue;
		}
		if (c == '#') {
			break;
		}
		if (c == '"') {
			const size_t close = line.find('"', i + 1);
			if (close == std::string_view::npos) {
				return false;
			}
			tokens.push_back({std::string(line.substr(i + 1, close - i - 1)), true});
			i = close + 1;
			continue;
		}
		size_t end = i;
		while (end < line.size() && line[end] != ' ' && line[end] != '\t' && line[end] != '\r' && line[end] != '#' && line[end] != '"') {
			end++;
		}
		std::string word(line.substr(i, end - i));
		for (auto& ch: word) {
			ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
		}
		tokens.push_back({std::move(word), false});
		i = end;
	}
	return true;
}

// "1.5" in thousandths (1500); nothing for anything else.
std::optional<uint64_t> Thousandths(std::string_view text) {
	uint64_t whole  = 0;
	size_t   i      = 0;
	bool     digits = false;
	for (; i < text.size() && std::isdigit(static_cast<unsigned char>(text[i])) != 0; i++) {
		whole  = whole * 10 + static_cast<uint64_t>(text[i] - '0');
		digits = true;
		if (whole > 100000000) {
			return {};
		}
	}
	uint64_t fraction = 0;
	if (i < text.size() && text[i] == '.') {
		uint64_t place = 100;
		for (i++; i < text.size() && std::isdigit(static_cast<unsigned char>(text[i])) != 0; i++) {
			fraction += static_cast<uint64_t>(text[i] - '0') * place;
			place /= 10;
			digits = true;
		}
	}
	if (!digits || i != text.size()) {
		return {};
	}
	return whole * 1000 + fraction;
}

// A time or a duration in milliseconds: "32s", "1.5s", "120ms", "1:50", "1:53.5".
std::optional<uint64_t> ParseTime(std::string_view text) {
	if (text.size() > 2 && text.substr(text.size() - 2) == "ms") {
		const auto value = Thousandths(text.substr(0, text.size() - 2));
		return value ? std::optional<uint64_t>((*value + 500) / 1000) : std::nullopt;
	}
	if (text.size() > 1 && text.back() == 's') {
		return Thousandths(text.substr(0, text.size() - 1));
	}
	if (const size_t colon = text.find(':'); colon != std::string_view::npos && colon > 0) {
		const auto minutes = Thousandths(text.substr(0, colon));
		const auto seconds = Thousandths(text.substr(colon + 1));
		if (minutes && seconds && *minutes % 1000 == 0) {
			return *minutes / 1000 * 60000 + *seconds;
		}
	}
	return {};
}

// "l1+r1": the buttons; an unknown name in `unknown`.
std::optional<uint32_t> ParseButtons(std::string_view text, std::string& unknown) {
	uint32_t buttons = 0;
	size_t   start   = 0;
	while (start <= text.size()) {
		const size_t end  = std::min(text.find('+', start), text.size());
		const auto   name = text.substr(start, end - start);
		bool         known = false;
		for (const auto& button: BUTTON_NAMES) {
			if (name == button.name) {
				buttons |= button.bit;
				known = true;
			}
		}
		if (!known) {
			unknown = std::string(name);
			return {};
		}
		start = end + 1;
	}
	return buttons;
}

// A stick's position as the pad's axis (0..255; the file's y goes up, the pad's down).
uint8_t AxisFrom(int value) {
	return static_cast<uint8_t>(std::lround((value + 100) * 255.0 / 200.0));
}

// "l_stick@+000+100": which stick and where (-100..100 each, signed).
bool ParseStick(std::string_view text, Command& command) {
	int stick = -1;
	if (text.starts_with("l_stick@")) {
		stick = 0;
	} else if (text.starts_with("r_stick@")) {
		stick = 1;
	} else {
		return false;
	}
	text.remove_prefix(8);
	std::array<int, 2> values {};
	for (auto& value: values) {
		if (text.empty() || (text[0] != '+' && text[0] != '-')) {
			return false;
		}
		const bool negative = text[0] == '-';
		size_t     i        = 1;
		int        number   = 0;
		for (; i < text.size() && i <= 3 && std::isdigit(static_cast<unsigned char>(text[i])) != 0; i++) {
			number = number * 10 + (text[i] - '0');
		}
		if (i == 1 || number > 100) {
			return false;
		}
		value = negative ? -number : number;
		text.remove_prefix(i);
	}
	if (!text.empty()) {
		return false;
	}
	command.stick = stick;
	command.x     = AxisFrom(values[0]);
	command.y     = AxisFrom(-values[1]);
	return true;
}

// A condition from tokens[at], and `within <time>` after it; `at` moves past them. Empty with `error` set when they can't be read.
std::optional<Condition> ParseCondition(const std::vector<Token>& tokens, size_t& at, std::optional<uint64_t>& within, std::string& error) {
	Condition condition;
	if (at >= tokens.size()) {
		error = "a condition is missing";
		return {};
	}
	const auto& word = tokens[at];
	if (!word.quoted && word.text == "log") {
		if (at + 1 >= tokens.size() || !tokens[at + 1].quoted || tokens[at + 1].text.empty()) {
			error = "log needs a text in quotes";
			return {};
		}
		condition.kind = Condition::Kind::Log;
		condition.text = tokens[at + 1].text;
		at += 2;
	} else if (!word.quoted && word.text == "shader") {
		const std::string_view hex = at + 1 < tokens.size() && !tokens[at + 1].quoted ? std::string_view(tokens[at + 1].text) : std::string_view();
		uint64_t               hash = 0;
		bool                   ok   = hex.size() > 2 && hex.size() <= 18 && hex.starts_with("0x");
		for (size_t i = 2; ok && i < hex.size(); i++) {
			const char c = hex[i];
			ok           = std::isxdigit(static_cast<unsigned char>(c)) != 0;
			hash         = hash * 16 + static_cast<uint64_t>(std::isdigit(static_cast<unsigned char>(c)) != 0 ? c - '0' : c - 'a' + 10);
		}
		if (!ok || hash == 0) {
			error = "shader needs a hash such as 0x1a2b3c4d5e6f7081";
			return {};
		}
		condition.kind = Condition::Kind::Shader;
		condition.hash = hash;
		at += 2;
	} else if (const auto time = word.quoted ? std::nullopt : ParseTime(word.text)) {
		condition.ms = *time;
		at += 1;
	} else {
		error = "'" + word.text + "' is no condition (a time, log \"...\" or shader 0x...)";
		return {};
	}
	if (at < tokens.size() && !tokens[at].quoted && tokens[at].text == "within") {
		const auto time = at + 1 < tokens.size() && !tokens[at + 1].quoted ? ParseTime(tokens[at + 1].text) : std::nullopt;
		if (!time) {
			error = "within needs a time such as 2:00";
			return {};
		}
		within = *time;
		at += 2;
	}
	return condition;
}

// One line's command; false with `error` set when it can't be read.
bool ParseCommand(const std::vector<Token>& tokens, Command& command, std::string& error) {
	const auto& first = tokens[0];
	if (first.quoted) {
		error = "a line starts with a command, not with a text in quotes";
		return false;
	}
	const auto time_at = [&](size_t i) { return i < tokens.size() && !tokens[i].quoted ? ParseTime(tokens[i].text) : std::nullopt; };
	size_t     used    = 1;
	if (first.text == "wait") {
		if (tokens.size() > 1 && !tokens[1].quoted && tokens[1].text == "until") {
			size_t at   = 2;
			command.op    = Op::WaitUntil;
			command.until = ParseCondition(tokens, at, command.within, error);
			if (!command.until) {
				return false;
			}
			used = at;
		} else {
			const auto time = time_at(1);
			if (!time) {
				error = "wait needs a time such as 0.5s, or until";
				return false;
			}
			command.op = Op::Wait;
			command.ms = *time;
			used       = 2;
		}
	} else if (first.text == "at") {
		const auto time = time_at(1);
		if (!time) {
			error = "at needs a game time such as 1:50";
			return false;
		}
		command.op = Op::At;
		command.ms = *time;
		used       = 2;
	} else if (first.text == "hold" || first.text == "release") {
		if (first.text == "release" && tokens.size() > 1 && !tokens[1].quoted && tokens[1].text == "all") {
			command.op = Op::ReleaseAll;
		} else {
			std::string unknown;
			const auto  buttons = tokens.size() > 1 && !tokens[1].quoted ? ParseButtons(tokens[1].text, unknown) : std::nullopt;
			if (!buttons) {
				error = unknown.empty() ? first.text + " needs buttons such as cross or l1+r1" : "'" + unknown + "' is no button";
				return false;
			}
			command.op      = first.text == "hold" ? Op::Hold : Op::Release;
			command.buttons = *buttons;
		}
		used = 2;
	} else if (first.text == "loop") {
		command.op = Op::Loop;
		if (tokens.size() > 1 && !tokens[1].quoted && tokens[1].text == "until") {
			size_t at     = 2;
			command.until = ParseCondition(tokens, at, command.within, error);
			if (!command.until) {
				return false;
			}
			used = at;
		} else if (tokens.size() > 1) {
			const auto count = !tokens[1].quoted ? Thousandths(tokens[1].text) : std::nullopt;
			if (!count || *count == 0 || *count % 1000 != 0) {
				error = "loop takes a number of passes, until, or nothing";
				return false;
			}
			command.count = static_cast<uint32_t>(*count / 1000);
			used          = 2;
		}
	} else if (first.text == "end") {
		command.op = Op::End;
	} else if (first.text.find("_stick@") != std::string::npos) {
		if (!ParseStick(first.text, command)) {
			error = "a stick is written as l_stick@+000+100 (x then y, -100 to +100)";
			return false;
		}
		command.op = Op::Stick;
		if (tokens.size() > 1) {
			const auto time = time_at(1);
			if (!time) {
				error = "after a stick comes nothing or a time such as 0.75s";
				return false;
			}
			command.ms = *time;
			used       = 2;
		}
	} else {
		std::string unknown;
		const auto  buttons = ParseButtons(first.text, unknown);
		if (!buttons) {
			error = "'" + first.text + "' is no command or button";
			return false;
		}
		const auto time = time_at(1);
		if (!time) {
			error = "a press needs a time such as 0.12s (or use hold)";
			return false;
		}
		command.op      = Op::Press;
		command.buttons = *buttons;
		command.ms      = *time;
		used            = 2;
	}
	if (used < tokens.size()) {
		error = "'" + tokens[used].text + "' is not expected here";
		return false;
	}
	return true;
}

Program Parse(std::string_view text) {
	Program             program;
	std::vector<Token>  tokens;
	std::vector<size_t> loops;
	bool                first_line = true;
	int                 line       = 0;
	size_t              start      = 0;
	const auto fail = [&](int at, std::string error) {
		program.error_line = at;
		program.error      = std::move(error);
		return program;
	};
	while (start < text.size()) {
		const size_t end = std::min(text.find('\n', start), text.size());
		const auto   row = text.substr(start, end - start);
		start            = end + 1;
		line++;
		if (!Tokenize(row, tokens)) {
			return fail(line, "a quote is not closed");
		}
		if (tokens.empty()) {
			continue;
		}
		if (!tokens[0].quoted && tokens[0].text == "version") {
			const auto number = tokens.size() == 2 && !tokens[1].quoted ? Thousandths(tokens[1].text) : std::nullopt;
			if (!first_line || !number || *number % 1000 != 0) {
				return fail(line, first_line ? "version needs a whole number" : "the version line comes first");
			}
			if (*number / 1000 != FORMAT_VERSION) {
				program.notes.push_back("version " + std::to_string(*number / 1000) + " is unknown, read as version " + std::to_string(FORMAT_VERSION) +
				                        ": it may not work");
			}
			first_line = false;
			continue;
		}
		if (first_line) {
			program.notes.push_back("no version line, read as version " + std::to_string(FORMAT_VERSION));
			first_line = false;
		}
		Command     command;
		std::string error;
		command.line = line;
		if (!ParseCommand(tokens, command, error)) {
			return fail(line, error);
		}
		if (command.op == Op::Loop) {
			loops.push_back(program.commands.size());
		} else if (command.op == Op::End) {
			if (loops.empty()) {
				return fail(line, "end without a loop");
			}
			command.match                         = loops.back();
			program.commands[loops.back()].match = program.commands.size();
			loops.pop_back();
		}
		program.commands.push_back(std::move(command));
	}
	if (!loops.empty()) {
		return fail(program.commands[loops.back()].line, "the loop has no end");
	}
	return program;
}

// "0.12s", "2.5s", "3s".
std::string Seconds(uint64_t ms) {
	char text[32];
	if (ms % 1000 == 0) {
		std::snprintf(text, sizeof(text), "%llus", static_cast<unsigned long long>(ms / 1000));
	} else if (ms % 100 == 0) {
		std::snprintf(text, sizeof(text), "%llu.%llus", static_cast<unsigned long long>(ms / 1000), static_cast<unsigned long long>(ms % 1000 / 100));
	} else {
		std::snprintf(text, sizeof(text), "%llu.%02llus", static_cast<unsigned long long>(ms / 1000), static_cast<unsigned long long>(ms % 1000 / 10));
	}
	return text;
}

// A game time: "45.5s", "2:05.37".
std::string GameTime(uint64_t ms) {
	if (ms < 60000) {
		return Seconds(ms);
	}
	const auto seconds = Seconds(ms % 60000);
	const auto padded  = (ms % 60000 < 10000 ? "0" : "") + seconds.substr(0, seconds.size() - 1);
	return std::to_string(ms / 60000) + ":" + padded;
}

// ---- Running a file

// The emulator's log from where a condition started: whether a line has contained the text since.
class LogWatch {
public:
	explicit LogWatch(std::string text): m_text(std::move(text)) {
		m_file = CreateFile2FromAppW(EmulatorHost::Get().LogFile().c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
		                             OPEN_EXISTING, nullptr);
		LARGE_INTEGER size {};
		if (m_file != INVALID_HANDLE_VALUE && GetFileSizeEx(m_file, &size)) {
			m_position = size.QuadPart;
		}
	}
	~LogWatch() {
		if (m_file != INVALID_HANDLE_VALUE) {
			CloseHandle(m_file);
		}
	}
	LogWatch(const LogWatch&)            = delete;
	LogWatch& operator=(const LogWatch&) = delete;

	bool Seen() {
		LARGE_INTEGER size {};
		if (m_seen || m_file == INVALID_HANDLE_VALUE || !GetFileSizeEx(m_file, &size)) {
			return m_seen;
		}
		if (size.QuadPart < m_position) { // a new log
			m_position = 0;
			m_partial.clear();
		}
		while (size.QuadPart > m_position && !m_seen) {
			char          buffer[16384];
			DWORD         read = 0;
			LARGE_INTEGER at {};
			at.QuadPart = m_position;
			if (!SetFilePointerEx(m_file, at, nullptr, FILE_BEGIN) ||
			    !ReadFile(m_file, buffer, static_cast<DWORD>(std::min<int64_t>(sizeof(buffer), size.QuadPart - m_position)), &read, nullptr) ||
			    read == 0) {
				break;
			}
			m_position += read;
			m_partial.append(buffer, read);
			size_t line = 0;
			for (size_t newline = m_partial.find('\n'); newline != std::string::npos; newline = m_partial.find('\n', line)) {
				if (std::string_view(m_partial).substr(line, newline - line).find(m_text) != std::string_view::npos) {
					m_seen = true;
					break;
				}
				line = newline + 1;
			}
			m_partial.erase(0, line);
			if (m_partial.size() > 65536) {
				m_partial.erase(0, m_partial.size() - 65536);
			}
		}
		return m_seen;
	}

private:
	std::string m_text;
	HANDLE      m_file     = INVALID_HANDLE_VALUE;
	int64_t     m_position = 0;
	std::string m_partial;
	bool        m_seen = false;
};

class Runner {
public:
	Runner(std::vector<Command> commands, std::stop_token stop): m_commands(std::move(commands)), m_stop(std::move(stop)) {}

	void Run() {
		// The game time starts at the game's first presented frame: nothing runs before it.
		while (g_first_frame_ms.load() == 0) {
			if (m_stop.stop_requested()) {
				return;
			}
			Sleep(10);
		}
		const Flow flow = RunRange(0, m_commands.size());
		m_pad = {};
		Pad::SetMacroPad(m_pad);
		if (flow != Flow::Stop) {
			g_done = true;
		}
		Log(flow == Flow::Stop ? "macros: stopped, the game ended\n" : "macros: done\n");
	}

private:
	enum class Flow { Next, Stop, Break };

	// A `wait until` or `loop until` that runs: when it started, and what watches its condition.
	struct Active {
		const Command*            command    = nullptr;
		uint64_t                  started_ms = 0;
		std::unique_ptr<LogWatch> log;
		int                       slot    = -1;
		bool                      gave_up = false;
	};

	void Apply() { Pad::SetMacroPad(m_pad); }

	void Begin(Active& active, const Command& command) {
		active.command    = &command;
		active.started_ms = NowMs();
		const auto& until = *command.until;
		if (until.kind == Condition::Kind::Log) {
			active.log = std::make_unique<LogWatch>(until.text);
		} else if (until.kind == Condition::Kind::Shader) {
			for (int slot = 0; slot < ShaderWatch::SLOTS; slot++) {
				if ((m_slots & (1u << slot)) == 0) {
					m_slots |= 1u << slot;
					active.slot = slot;
					ShaderWatch::Watch(slot, until.hash);
					break;
				}
			}
			if (active.slot < 0) {
				Log("macros: line %d: more than %d shader waits at once; this one never holds\n", command.line, ShaderWatch::SLOTS);
			}
		}
	}

	void End(Active& active) {
		if (active.slot >= 0) {
			ShaderWatch::Watch(active.slot, 0);
			m_slots &= ~(1u << active.slot);
			active.slot = -1;
		}
		active.log.reset();
	}

	// Whether the condition holds, or its `within` ran out (gave_up).
	static bool Ends(Active& active) {
		const auto& command = *active.command;
		if (command.within && NowMs() - active.started_ms >= *command.within) {
			active.gave_up = true;
			return true;
		}
		const auto& until = *command.until;
		switch (until.kind) {
			case Condition::Kind::Time: return GameMs() >= until.ms;
			case Condition::Kind::Log: return active.log->Seen();
			case Condition::Kind::Shader: return active.slot >= 0 && ShaderWatch::Seen(active.slot);
		}
		return false;
	}

	// A running `loop until` whose condition holds (the outermost): it ends at once, also in the middle of a pass.
	bool CheckLoops() {
		for (auto* loop: m_loops) {
			if (Ends(*loop)) {
				m_break = loop;
				return true;
			}
		}
		return false;
	}

	template <typename Done>
	Flow WaitFor(Done&& done) {
		m_waits++;
		for (;;) {
			if (m_stop.stop_requested()) {
				return Flow::Stop;
			}
			if (CheckLoops()) {
				return Flow::Break;
			}
			if (done()) {
				return Flow::Next;
			}
			Sleep(TICK_MS);
		}
	}

	Flow Wait(uint64_t ms) {
		const uint64_t until = NowMs() + ms;
		return WaitFor([until] { return NowMs() >= until; });
	}

	Flow RunRange(size_t begin, size_t end) {
		for (size_t i = begin; i < end; i++) {
			const auto& command = m_commands[i];
			Flow        flow    = Flow::Next;
			switch (command.op) {
				case Op::Press:
					m_pad.buttons |= command.buttons;
					Apply();
					flow = Wait(command.ms);
					if (flow == Flow::Next) {
						m_pad.buttons &= ~command.buttons;
						Apply();
					}
					break;
				case Op::Hold:
					m_pad.buttons |= command.buttons;
					Apply();
					break;
				case Op::Release:
					m_pad.buttons &= ~command.buttons;
					Apply();
					break;
				case Op::ReleaseAll:
					m_pad = {};
					Apply();
					break;
				case Op::Wait: flow = Wait(command.ms); break;
				case Op::At: flow = WaitFor([&] { return GameMs() >= command.ms; }); break;
				case Op::WaitUntil: {
					Active wait;
					Begin(wait, command);
					flow = WaitFor([&] { return Ends(wait); });
					End(wait);
					if (flow == Flow::Next && wait.gave_up) {
						Log("macros: line %d: gave up waiting after %s\n", command.line, GameTime(*command.within).c_str());
					}
					break;
				}
				case Op::Stick: {
					const auto stick          = static_cast<size_t>(command.stick);
					const auto axis           = stick * 2;
					m_pad.stick_set[stick] = true;
					m_pad.sticks[axis]             = command.x;
					m_pad.sticks[axis + 1]         = command.y;
					Apply();
					if (command.ms != 0) {
						flow = Wait(command.ms);
						if (flow == Flow::Next) {
							m_pad.stick_set[stick] = false;
							m_pad.sticks[axis]             = 128;
							m_pad.sticks[axis + 1]         = 128;
							Apply();
						}
					}
					break;
				}
				case Op::Loop:
					flow = command.until ? RunLoopUntil(i) : RunLoop(i);
					i    = command.match;
					break;
				case Op::End: break;
			}
			if (flow != Flow::Next) {
				return flow;
			}
		}
		return Flow::Next;
	}

	// `loop` and `loop N`. A pass that waited for nothing waits a tick, so that an endless loop of holds does not spin.
	Flow RunLoop(size_t at) {
		const auto& loop = m_commands[at];
		for (uint32_t pass = 0; loop.count == 0 || pass < loop.count; pass++) {
			const uint64_t waits = m_waits;
			Flow           flow  = RunRange(at + 1, loop.match);
			if (flow == Flow::Next && waits == m_waits) {
				flow = Wait(TICK_MS);
			}
			if (flow != Flow::Next) {
				return flow;
			}
		}
		return Flow::Next;
	}

	// `loop until`: ends the moment its condition holds; what the loop pressed or held is let go then, sticks it set stay.
	Flow RunLoopUntil(size_t at) {
		const auto&    loop    = m_commands[at];
		const uint32_t buttons = m_pad.buttons;
		Active         until;
		Begin(until, loop);
		m_loops.push_back(&until);
		Flow flow = Flow::Next;
		while (!Ends(until)) {
			const uint64_t waits = m_waits;
			flow                 = RunRange(at + 1, loop.match);
			if (flow == Flow::Next && waits == m_waits) {
				flow = Wait(TICK_MS);
			}
			if (flow != Flow::Next) {
				break;
			}
		}
		m_loops.pop_back();
		if (flow == Flow::Break && m_break == &until) {
			flow = Flow::Next;
		}
		if (flow == Flow::Next) {
			if (m_pad.buttons != buttons) {
				m_pad.buttons = buttons;
				Apply();
			}
			if (until.gave_up) {
				Log("macros: line %d: gave up the loop after %s\n", loop.line, GameTime(*loop.within).c_str());
			}
		}
		End(until);
		return flow;
	}

	std::vector<Command> m_commands;
	std::stop_token      m_stop;
	Pad::MacroPad        m_pad;
	std::vector<Active*> m_loops;
	Active*              m_break = nullptr;
	uint32_t             m_slots = 0;
	uint64_t             m_waits = 0;
};

std::jthread g_runner;

// ---- Recording

// Player 1's controller at a moment: the buttons (L2 and R2 down past half way) and the sticks (-100..100, y up; 0 near the middle).
struct Snapshot {
	uint64_t           ms      = 0;
	uint32_t           buttons = 0;
	std::array<int, 4> sticks {}; // left x, left y, right x, right y
};

constexpr uint32_t RECORDED_BUTTONS = ~(Pad::PAD_BUTTON_TOUCH_PAD | Pad::PAD_BUTTON_L2 | Pad::PAD_BUTTON_R2);

Snapshot FromState(const Pad::HostPadState& state) {
	Snapshot snapshot;
	snapshot.buttons = state.buttons & RECORDED_BUTTONS;
	if (state.axes[static_cast<size_t>(Pad::Axis::TriggerLeft)] > 127) {
		snapshot.buttons |= Pad::PAD_BUTTON_L2;
	}
	if (state.axes[static_cast<size_t>(Pad::Axis::TriggerRight)] > 127) {
		snapshot.buttons |= Pad::PAD_BUTTON_R2;
	}
	for (size_t axis = 0; axis < 4; axis++) {
		const int value          = static_cast<int>(std::lround((state.axes[axis] - 127.5) * 200.0 / 255.0));
		snapshot.sticks[axis] = axis % 2 == 1 ? -value : value;
	}
	for (size_t stick = 0; stick < 2; stick++) {
		if (std::abs(snapshot.sticks[stick * 2]) < STICK_STEP && std::abs(snapshot.sticks[stick * 2 + 1]) < STICK_STEP) {
			snapshot.sticks[stick * 2]     = 0;
			snapshot.sticks[stick * 2 + 1] = 0;
		}
	}
	return snapshot;
}

bool StickMoved(const Snapshot& a, const Snapshot& b, size_t stick) {
	const int dx = std::abs(a.sticks[stick * 2] - b.sticks[stick * 2]);
	const int dy = std::abs(a.sticks[stick * 2 + 1] - b.sticks[stick * 2 + 1]);
	const bool centered = b.sticks[stick * 2] == 0 && b.sticks[stick * 2 + 1] == 0;
	return dx >= STICK_STEP || dy >= STICK_STEP || (centered && (dx != 0 || dy != 0));
}

std::string ButtonNames(uint32_t buttons) {
	std::string names;
	for (const auto& button: BUTTON_NAMES) {
		if ((buttons & button.bit) != 0) {
			names += (names.empty() ? "" : "+") + std::string(button.name);
		}
	}
	return names;
}

std::string StickLine(size_t stick, int x, int y) {
	char text[32];
	std::snprintf(text, sizeof(text), "%s_stick@%+04d%+04d", stick == 0 ? "l" : "r", x, y);
	return text;
}

// A recording as a file that runs again: `at` its start, then holds and releases with waits between, rounded to 10 ms; a press that overlaps
// nothing as `cross 0.12s`; sticks when they move by STICK_STEP, at most one line per STICK_LINE_MS each.
std::string Compose(const std::vector<Snapshot>& snapshots) {
	struct Event {
		uint64_t ms      = 0;
		int      kind    = 0; // 0 down, 1 up, 2 stick
		uint32_t buttons = 0;
		size_t   stick   = 0;
		int      x       = 0;
		int      y       = 0;
	};
	std::vector<Event> events;
	const auto&        first = snapshots.front();
	if (first.buttons != 0) {
		events.push_back({first.ms, 0, first.buttons});
	}
	std::array<uint64_t, 2>                         stick_ms {};
	std::array<std::pair<int, int>, 2>              stick_at {};
	std::array<std::optional<std::pair<int, int>>, 2> pending {};
	for (size_t stick = 0; stick < 2; stick++) {
		stick_at[stick] = {first.sticks[stick * 2], first.sticks[stick * 2 + 1]};
		stick_ms[stick] = first.ms;
		if (stick_at[stick] != std::pair {0, 0}) {
			events.push_back({first.ms, 2, 0, stick, stick_at[stick].first, stick_at[stick].second});
		}
	}
	const auto flush = [&](uint64_t now) {
		for (size_t stick = 0; stick < 2; stick++) {
			if (pending[stick] && now >= stick_ms[stick] + STICK_LINE_MS) {
				stick_ms[stick] += STICK_LINE_MS;
				stick_at[stick] = *pending[stick];
				events.push_back({stick_ms[stick], 2, 0, stick, stick_at[stick].first, stick_at[stick].second});
				pending[stick].reset();
			}
		}
	};
	for (size_t i = 1; i < snapshots.size(); i++) {
		const auto& before = snapshots[i - 1];
		const auto& now    = snapshots[i];
		flush(now.ms);
		if (const uint32_t up = before.buttons & ~now.buttons; up != 0) {
			events.push_back({now.ms, 1, up});
		}
		if (const uint32_t down = now.buttons & ~before.buttons; down != 0) {
			events.push_back({now.ms, 0, down});
		}
		for (size_t stick = 0; stick < 2; stick++) {
			const std::pair position {now.sticks[stick * 2], now.sticks[stick * 2 + 1]};
			if (position == stick_at[stick] && !pending[stick]) {
				continue;
			}
			if (now.ms >= stick_ms[stick] + STICK_LINE_MS) {
				pending[stick].reset();
				if (position != stick_at[stick]) {
					stick_ms[stick] = now.ms;
					stick_at[stick] = position;
					events.push_back({now.ms, 2, 0, stick, position.first, position.second});
				}
			} else {
				pending[stick] = position;
			}
		}
	}
	flush(UINT64_MAX);
	std::stable_sort(events.begin(), events.end(), [](const Event& a, const Event& b) { return a.ms < b.ms; });

	const uint64_t start = first.ms;
	const auto     round = [start](uint64_t ms) { return (ms - start + RECORD_ROUND_MS / 2) / RECORD_ROUND_MS * RECORD_ROUND_MS; };
	std::string    text  = "version 1\n# recorded by KytyPS5\nat " + GameTime(start) + "\n";
	uint64_t       at    = 0;
	for (size_t i = 0; i < events.size(); i++) {
		const auto& event = events[i];
		if (const uint64_t time = round(event.ms); time > at) {
			text += "wait " + Seconds(time - at) + "\n";
			at = time;
		}
		if (event.kind == 0 && i + 1 < events.size() && events[i + 1].kind == 1 && events[i + 1].buttons == event.buttons) {
			const uint64_t up = std::max(round(events[i + 1].ms), at + RECORD_ROUND_MS);
			text += ButtonNames(event.buttons) + " " + Seconds(up - at) + "\n";
			at = up;
			i++;
		} else if (event.kind == 0) {
			text += "hold " + ButtonNames(event.buttons) + "\n";
		} else if (event.kind == 1) {
			text += "release " + ButtonNames(event.buttons) + "\n";
		} else {
			text += StickLine(event.stick, event.x, event.y) + "\n";
		}
	}
	return text;
}

std::mutex            g_mutex; // the folder, the title, the file's name, the recording and the notice handler
std::wstring          g_file_name;
std::filesystem::path g_folder;
std::string           g_title_id;
Snapshot              g_latest;
bool                  g_recording = false;
std::vector<Snapshot> g_snapshots;
std::function<void(const std::wstring&, const std::wstring&)> g_notice;

void Notify(const std::wstring& title, const std::wstring& text) {
	std::function<void(const std::wstring&, const std::wstring&)> notice;
	{
		std::lock_guard lock(g_mutex);
		notice = g_notice;
	}
	if (notice) {
		notice(title, text);
	}
}

// _Macros\<title ID>.recorded.txt, or with the time when that exists already.
std::filesystem::path RecordingPath(const std::filesystem::path& folder, const std::string& title_id) {
	const std::wstring base = std::filesystem::path(title_id.empty() ? std::string("game") : title_id).wstring() + L".recorded";
	auto               path = folder / (base + L".txt");
	if (!IsFile(path)) {
		return path;
	}
	const std::time_t now = std::time(nullptr);
	std::tm           local {};
	localtime_s(&local, &now);
	wchar_t stamp[32];
	std::wcsftime(stamp, 32, L"-%Y%m%d-%H%M", &local);
	path = folder / (base + stamp + L".txt");
	for (int n = 2; IsFile(path) && n < 100; n++) {
		path = folder / (base + stamp + L"-" + std::to_wstring(n) + L".txt");
	}
	return path;
}

void SaveRecording(const std::vector<Snapshot>& snapshots, const std::filesystem::path& folder, const std::string& title_id) {
	const auto path  = RecordingPath(folder, title_id);
	const auto error = WriteFileReplacing(path, Compose(snapshots));
	if (error != 0) {
		Log("macros: the recording could not be saved as %ls: error %u\n", path.c_str(), error);
		Notify(L"Macro not saved", L"_Macros can't be written");
		return;
	}
	Log("macros: recording saved as %ls (%zu changes)\n", path.c_str(), snapshots.size() - 1);
	Notify(L"Macro saved", L"_Macros\\" + path.filename().wstring());
}

// ---- Finding a game's file

std::wstring Lower(std::wstring text) {
	for (auto& c: text) {
		c = static_cast<wchar_t>(std::towlower(c));
	}
	return text;
}

// The file for the game in `folder`: <title ID>.txt or <title ID>, else default.txt or default (names in any case).
std::optional<std::filesystem::path> FindFile(const std::filesystem::path& folder, const std::string& title_id) {
	std::vector<std::wstring> names;
	WIN32_FIND_DATAW          data {};
	HANDLE find = FindFirstFileExFromAppW((folder / L"*").c_str(), FindExInfoBasic, &data, FindExSearchNameMatch, nullptr, 0);
	if (find == INVALID_HANDLE_VALUE) {
		return {};
	}
	do {
		if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
			names.emplace_back(data.cFileName);
		}
	} while (FindNextFileW(find, &data));
	FindClose(find);
	const auto named = [&](const std::wstring& name) -> std::optional<std::wstring> {
		for (const auto& file: names) {
			if (Lower(file) == name) {
				return file;
			}
		}
		return {};
	};
	for (const std::wstring& base: {Lower(std::filesystem::path(title_id).wstring()), std::wstring(L"default")}) {
		if (base.empty()) {
			continue;
		}
		const auto with_txt = named(base + L".txt");
		const auto plain    = named(base);
		if (with_txt && plain) {
			Log("macros: %ls is used, %ls is ignored\n", with_txt->c_str(), plain->c_str());
		}
		if (with_txt || plain) {
			return folder / (with_txt ? *with_txt : *plain);
		}
	}
	return {};
}

} // namespace

void Start(const std::filesystem::path& user_data, const std::string& title_id) {
	if (g_enabled.exchange(true)) {
		return;
	}
	const auto folder = user_data / L"_Macros";
	{
		std::lock_guard lock(g_mutex);
		g_folder   = folder;
		g_title_id = title_id;
	}
	const auto file = FindFile(folder, title_id);
	if (!file) {
		Log("macros: on; no file for %s in %ls (<title ID>.txt or default.txt)\n", title_id.c_str(), folder.c_str());
		return;
	}
	const auto name = L"_Macros\\" + file->filename().wstring();
	WIN32_FILE_ATTRIBUTE_DATA attributes {};
	if (GetFileAttributesExFromAppW(file->c_str(), GetFileExInfoStandard, &attributes) != 0 &&
	    ((static_cast<uint64_t>(attributes.nFileSizeHigh) << 32u) | attributes.nFileSizeLow) > MAX_FILE_BYTES) {
		Log("macros: %ls is over 64 KB: it is not read\n", name.c_str());
		return;
	}
	auto text = ReadTextFile(*file);
	if (!text) {
		Log("macros: %ls cannot be read\n", name.c_str());
		return;
	}
	if (text->starts_with("\xEF\xBB\xBF")) {
		text->erase(0, 3);
	}
	auto program = Parse(*text);
	if (!program.error.empty()) {
		Log("macros: %ls line %d: %s; nothing of the file runs\n", name.c_str(), program.error_line, program.error.c_str());
		return;
	}
	Log("macros: %ls, %zu lines\n", name.c_str(), program.commands.size());
	{
		std::lock_guard lock(g_mutex);
		g_file_name = file->filename().wstring();
	}
	for (const auto& note: program.notes) {
		Log("macros: %s\n", note.c_str());
	}
	g_runner = std::jthread([commands = std::move(program.commands)](std::stop_token stop) mutable {
		Runner runner(std::move(commands), std::move(stop));
		runner.Run();
	});
}

bool Enabled() {
	return g_enabled.load();
}

Status CurrentStatus() {
	std::lock_guard lock(g_mutex);
	return {g_file_name, g_done.load()};
}

void FramePresented() {
	if (g_first_frame_ms.load(std::memory_order_relaxed) == 0) {
		uint64_t expected = 0;
		g_first_frame_ms.compare_exchange_strong(expected, std::max<uint64_t>(NowMs(), 1));
	}
}

void ToggleRecording() {
	if (!g_enabled.load()) {
		return;
	}
	std::unique_lock lock(g_mutex);
	if (!g_recording) {
		Snapshot first = g_latest;
		first.ms       = GameMs();
		g_snapshots    = {first};
		g_recording    = true;
		lock.unlock();
		Log("macros: recording\n");
		Notify(L"Recording macro", L"View + Menu + both bumpers again saves it");
		return;
	}
	g_recording           = false;
	const auto snapshots  = std::move(g_snapshots);
	const auto folder     = g_folder;
	const auto title_id   = g_title_id;
	g_snapshots.clear();
	lock.unlock();
	SaveRecording(snapshots, folder, title_id);
}

void OnPlayerState(const Pad::HostPadState& state) {
	if (!g_enabled.load(std::memory_order_relaxed)) {
		return;
	}
	std::lock_guard lock(g_mutex);
	g_latest    = FromState(state);
	g_latest.ms = GameMs();
	if (!g_recording) {
		return;
	}
	const auto& last = g_snapshots.back();
	if (g_latest.buttons != last.buttons || StickMoved(last, g_latest, 0) || StickMoved(last, g_latest, 1)) {
		g_snapshots.push_back(g_latest);
	}
}

void Stop() {
	if (g_runner.joinable()) {
		g_runner.request_stop();
		g_runner.join();
	}
	Pad::SetMacroPad({});
	std::unique_lock lock(g_mutex);
	if (!g_recording) {
		return;
	}
	g_recording          = false;
	const auto snapshots = std::move(g_snapshots);
	const auto folder    = g_folder;
	const auto title_id  = g_title_id;
	g_snapshots.clear();
	lock.unlock();
	Log("macros: the game ended during a recording\n");
	SaveRecording(snapshots, folder, title_id);
}

void SetNoticeHandler(std::function<void(const std::wstring& title, const std::wstring& text)> handler) {
	std::lock_guard lock(g_mutex);
	g_notice = std::move(handler);
}

} // namespace Kyty::Uwp::Macros
