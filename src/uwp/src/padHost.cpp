#include "padHost.h"

#include "libs/controller.h"
#include "macros.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <deque>
#include <mutex>

// The app's pad state goes to the emulator's controller library as host input (the library's keyboard-style path): each player's to the pad of
// the player's user (Libs::Controller::HostPlayerId), player 1's always connected once the emulator started, the others' while their
// controller is. The state is forwarded as changes, since every call adds a state to the pad's history.
namespace Kyty::Uwp::Pad {

namespace {

namespace C = Libs::Controller;

constexpr uint32_t BUTTONS[] = {PAD_BUTTON_L3,  PAD_BUTTON_R3,       PAD_BUTTON_OPTIONS, PAD_BUTTON_UP,     PAD_BUTTON_RIGHT, PAD_BUTTON_DOWN,
                                PAD_BUTTON_LEFT, PAD_BUTTON_L1,      PAD_BUTTON_R1,      PAD_BUTTON_TRIANGLE, PAD_BUTTON_CIRCLE, PAD_BUTTON_CROSS,
                                PAD_BUTTON_SQUARE};

constexpr float STANDARD_GRAVITY = 9.80665f;
constexpr float PI               = 3.14159265f;
// The emulated motion: full stick deflection turns the pad 180 degrees, and the pad follows the stick at up to 1800 degrees a second, inside the
// range of a DualSense's gyroscope, so that a game sees a motion a real pad could make.
constexpr float MAX_ANGLE = PI;
constexpr float MAX_RATE  = 10.0f * PI;

std::mutex                              g_mutex;
std::array<HostPadState, MAX_PLAYERS> g_last {};
std::array<bool, MAX_PLAYERS>         g_ready_before {};
// What each player's controllers send (SetPlayerState), and a macro's part of player 1's pad (SetMacroPad).
std::array<HostPadState, MAX_PLAYERS> g_controller {};
MacroPad                              g_macro {};

bool Valid(int player) {
	return player >= 0 && player < MAX_PLAYERS;
}

uint64_t NowMicroseconds() {
	LARGE_INTEGER counter {};
	LARGE_INTEGER frequency {};
	QueryPerformanceCounter(&counter);
	QueryPerformanceFrequency(&frequency);
	// Whole seconds and the rest apart: counter * 1000000 overflows 64 bits after 2^64 / 10^6 counts (21 days at 10 MHz).
	const auto ticks = static_cast<uint64_t>(counter.QuadPart);
	const auto freq  = static_cast<uint64_t>(frequency.QuadPart);
	return ticks / freq * 1000000u + ticks % freq * 1000000u / freq;
}

struct Quat {
	float x = 0.0f;
	float y = 0.0f;
	float z = 0.0f;
	float w = 1.0f;
};

Quat Multiply(const Quat& a, const Quat& b) {
	return {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
	        a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}

Quat Conjugate(const Quat& q) {
	return {-q.x, -q.y, -q.z, q.w};
}

Quat AxisAngle(float x, float y, float z, float angle) {
	const float s = std::sin(angle * 0.5f);
	return {x * s, y * s, z * s, std::cos(angle * 0.5f)};
}

// The pad's orientation for a state (pad to world; y is up when the pad lies flat): turned about the world's up axis, leaned about its forward
// axis, tipped about its left-right axis.
Quat Target(const HostPadState& state) {
	return Multiply(Multiply(AxisAngle(0.0f, 1.0f, 0.0f, -state.turn * MAX_ANGLE), AxisAngle(0.0f, 0.0f, 1.0f, state.tilt_x * MAX_ANGLE)),
	                AxisAngle(1.0f, 0.0f, 0.0f, -state.tilt_y * MAX_ANGLE));
}

// An emulated pad: its orientation, when its sensors were last sent, and whether it rests at its target (and was sent so). Until `real_until`
// a real controller's sensors come instead (SetPlayerMotion).
struct Motion {
	Quat     orientation {};
	uint64_t time       = 0;
	bool     settled    = true;
	uint64_t real_until = 0;
};
// How long a real controller's sensors keep the emulated motion off after their last sample.
constexpr uint64_t REAL_MOTION_HOLD_US = 200000;
std::array<Motion, MAX_PLAYERS> g_motions {};

// The motion sensors as the pad feels them: gravity in the pad's frame, and the turn per second (in the pad's frame too, as a gyroscope measures).
void SendMotion(int player, const std::array<float, 3>& rate, uint64_t now) {
	auto&       motion   = g_motions[player];
	const Quat  up       = Multiply(Multiply(Conjugate(motion.orientation), {0.0f, STANDARD_GRAVITY, 0.0f, 0.0f}), motion.orientation);
	const float accel[3] = {up.x, up.y, up.z};
	C::SetSensor(C::HostPlayerId(player), C::Sensor::Accel, accel, now);
	C::SetSensor(C::HostPlayerId(player), C::Sensor::Gyro, rate.data(), now);
	motion.time = now;
}

// One step of a player's emulated pad toward `target`, at most MAX_RATE for the time since the last one. The controller library turns its own
// orientation by the gyroscope's rate times the same time, so it follows the pad exactly.
void StepMotion(int player, const Quat& target) {
	auto&      motion = g_motions[player];
	auto&      pad    = motion.orientation;
	const auto now    = NowMicroseconds();
	Quat       delta  = Multiply(Conjugate(pad), target);
	if (delta.w < 0.0f) {
		delta = {-delta.x, -delta.y, -delta.z, -delta.w}; // the shorter way round
	}
	const float half_sin = std::sqrt(delta.x * delta.x + delta.y * delta.y + delta.z * delta.z);
	const float angle    = 2.0f * std::atan2(half_sin, delta.w);
	if (angle < 1e-4f) {
		if (!motion.settled) {
			pad = target;
			SendMotion(player, {0.0f, 0.0f, 0.0f}, now); // at rest: the turning stops
			motion.settled = true;
		}
		return;
	}
	// The library ignores a gyroscope sample that comes long after the one before: a motion starts with a sample at rest, the first step
	// follows on the next poll.
	const uint64_t elapsed = now - motion.time;
	if (motion.settled || now <= motion.time || elapsed > 90000) {
		SendMotion(player, {0.0f, 0.0f, 0.0f}, now);
		motion.settled = false;
		return;
	}
	const float dt   = static_cast<float>(elapsed) * 0.000001f;
	const float step = std::min(angle, MAX_RATE * dt);
	const float x    = delta.x / half_sin;
	const float y    = delta.y / half_sin;
	const float z    = delta.z / half_sin;
	pad              = Multiply(pad, AxisAngle(x, y, z, step));
	const float norm = std::sqrt(pad.x * pad.x + pad.y * pad.y + pad.z * pad.z + pad.w * pad.w);
	pad              = {pad.x / norm, pad.y / norm, pad.z / norm, pad.w / norm};
	SendMotion(player, {x * step / dt, y * step / dt, z * step / dt}, now);
}

// The presses a macro sent the game (MacroPresses): what was down at the last change, where its sticks pointed, and the last presses, oldest
// first. Each press is an entry of its own, with the buttons that went down together, and so is each stick move (RecentPress).
struct Press {
	uint32_t buttons   = 0;
	uint32_t held      = 0; // of `buttons`, still down; a stick move's 1 while it lasts
	int      stick     = -1;
	int      direction = 0;
	uint64_t start_ms  = 0;
	uint64_t end_ms    = 0;
};
uint32_t           g_macro_down = 0;
std::array<int, 2> g_macro_directions {-1, -1}; // per stick, -1: in the middle or not the macro's
std::deque<Press>  g_macro_presses;

void AddMacroPress(const Press& press) {
	g_macro_presses.push_back(press);
	if (g_macro_presses.size() > RECENT_PRESSES) {
		g_macro_presses.pop_front();
	}
}

// A stick's direction in eighths clockwise from up, or -1 within a quarter of the way from the middle (y 0 is up).
int StickDirection(uint8_t x, uint8_t y) {
	const float dx = static_cast<float>(x) - 128.0f;
	const float dy = 128.0f - static_cast<float>(y);
	if (dx * dx + dy * dy <= 32.0f * 32.0f) {
		return -1;
	}
	const float eighths = std::atan2(dx, dy) / (3.14159265f / 4.0f);
	return (static_cast<int>(std::lround(eighths)) + 8) % 8;
}

void NoteMacroPresses(const MacroPad& pad) {
	const uint64_t now  = GetTickCount64();
	uint32_t       up   = g_macro_down & ~pad.buttons;
	const uint32_t down = pad.buttons & ~g_macro_down;
	g_macro_down        = pad.buttons;
	for (auto press = g_macro_presses.rbegin(); press != g_macro_presses.rend() && up != 0; ++press) {
		const uint32_t released = press->stick < 0 ? press->held & up : 0;
		if (released != 0) {
			press->held &= ~released;
			up &= ~released;
			if (press->held == 0) {
				press->end_ms = now;
			}
		}
	}
	if (down != 0) {
		AddMacroPress({down, down, -1, 0, now, 0});
	}
	// A stick's move ends when it turns to another eighth or goes back to the middle.
	for (int stick = 0; stick < 2; stick++) {
		const auto x         = static_cast<size_t>(stick) * 2;
		const int  direction = pad.stick_set[stick] ? StickDirection(pad.sticks[x], pad.sticks[x + 1]) : -1;
		if (direction == g_macro_directions[stick]) {
			continue;
		}
		g_macro_directions[stick] = direction;
		for (auto press = g_macro_presses.rbegin(); press != g_macro_presses.rend(); ++press) {
			if (press->stick == stick && press->held != 0) {
				press->held   = 0;
				press->end_ms = now;
				break;
			}
		}
		if (direction >= 0) {
			AddMacroPress({0, 1, stick, direction, now, 0});
		}
	}
}

// The state the game gets: the controllers', and for player 1 a macro's on top.
HostPadState Combined(int player) {
	HostPadState state = g_controller[player];
	if (player != 0) {
		return state;
	}
	state.buttons |= g_macro.buttons & ~(PAD_BUTTON_L2 | PAD_BUTTON_R2);
	if ((g_macro.buttons & PAD_BUTTON_L2) != 0) {
		state.axes[static_cast<size_t>(Axis::TriggerLeft)] = 255;
	}
	if ((g_macro.buttons & PAD_BUTTON_R2) != 0) {
		state.axes[static_cast<size_t>(Axis::TriggerRight)] = 255;
	}
	for (size_t stick = 0; stick < 2; stick++) {
		if (g_macro.stick_set[stick]) {
			state.axes[stick * 2]     = g_macro.sticks[stick * 2];
			state.axes[stick * 2 + 1] = g_macro.sticks[stick * 2 + 1];
		}
	}
	return state;
}

// Sends a player's state to the emulator's pad as changes (g_mutex held).
void Forward(int player) {
	const HostPadState state = Combined(player);
	// Until the emulator's controller library exists there is nothing to forward to; once it does, the first state goes in full.
	const bool ready = C::GetActiveControllerId() != -1;
	if (!ready) {
		g_ready_before[player] = false;
		return;
	}
	const auto id   = C::HostPlayerId(player);
	auto&      last = g_last[player];
	if (!g_ready_before[player]) {
		last                   = {};
		g_ready_before[player] = true;
		g_motions[player]      = {};
	}

	// A macro's presses, for the overlay's Macro section.
	if (player == 0) {
		NoteMacroPresses(g_macro);
	}
	const uint32_t changed = state.buttons ^ last.buttons;
	for (const auto button: BUTTONS) {
		if ((changed & button) != 0) {
			C::SetButton(id, button, (state.buttons & button) != 0);
		}
	}
	constexpr C::Axis AXES[] = {C::Axis::LeftX, C::Axis::LeftY, C::Axis::RightX, C::Axis::RightY, C::Axis::TriggerLeft, C::Axis::TriggerRight};
	for (size_t i = 0; i < 6; i++) {
		if (state.axes[i] != last.axes[i]) {
			C::SetAxis(id, AXES[i], state.axes[i]);
		}
	}
	// The fingers don't press the touchpad's button (as on a DualSense): its click is the state's button alone.
	if (state.touch != last.touch || (state.touch && (state.touch_x != last.touch_x || state.touch_y != last.touch_y))) {
		C::SetTouchPad(id, 0, state.touch, state.touch_x, state.touch_y, false);
	}
	if (state.touch2 != last.touch2 || (state.touch2 && (state.touch2_x != last.touch2_x || state.touch2_y != last.touch2_y))) {
		C::SetTouchPad(id, 1, state.touch2, state.touch2_x, state.touch2_y, false);
	}
	if ((changed & PAD_BUTTON_TOUCH_PAD) != 0) {
		C::SetButton(id, PAD_BUTTON_TOUCH_PAD, (state.buttons & PAD_BUTTON_TOUCH_PAD) != 0);
	}
	last = state;
}

} // namespace

void SetPlayerConnected(int player, bool connected) {
	// Player 1's pad is always connected (as the keyboard's is on a desktop); the others sign their user in when they first connect.
	if (Valid(player)) {
		C::SetHostPlayerConnected(player, connected);
	}
}

void SetPlayerState(int player, const HostPadState& state) {
	if (!Valid(player)) {
		return;
	}
	if (player == 0) {
		Macros::OnPlayerState(state); // a recording takes the controller's presses, not a macro's
	}
	std::lock_guard lock(g_mutex);
	g_controller[player] = state;
	Forward(player);
}

void SetMacroPad(const MacroPad& pad) {
	std::lock_guard lock(g_mutex);
	if (g_macro == pad) {
		return;
	}
	g_macro = pad;
	Forward(0);
}

void StepPlayerMotion(int player) {
	if (!Valid(player)) {
		return;
	}
	std::lock_guard lock(g_mutex);
	if (!g_ready_before[player] || C::GetActiveControllerId() == -1 || NowMicroseconds() < g_motions[player].real_until) {
		return;
	}
	StepMotion(player, Target(g_last[player]));
}

void SetPlayerMotion(int player, const std::array<float, 3>& accel, const std::array<float, 3>& gyro, uint64_t time) {
	if (!Valid(player)) {
		return;
	}
	std::lock_guard lock(g_mutex);
	if (!g_ready_before[player] || C::GetActiveControllerId() == -1) {
		return;
	}
	const auto id = C::HostPlayerId(player);
	C::SetSensor(id, C::Sensor::Accel, accel.data(), time);
	C::SetSensor(id, C::Sensor::Gyro, gyro.data(), time);
	auto& motion      = g_motions[player];
	motion.real_until = NowMicroseconds() + REAL_MOTION_HOLD_US;
	motion.settled    = false; // the emulated motion starts again from a sample at rest when the real one stops
}

std::vector<RecentPress> MacroPresses() {
	std::vector<RecentPress> result;
	std::lock_guard          lock(g_mutex);
	const uint64_t           now = GetTickCount64();
	for (const auto& press: g_macro_presses) {
		const bool held = press.held != 0;
		result.push_back({press.buttons, press.stick, press.direction, held, (held ? now : press.end_ms) - press.start_ms});
	}
	return result;
}

HostPadFeedback GetPlayerFeedback(int player) {
	if (!Valid(player)) {
		return {};
	}
	const auto feedback = C::GetHostFeedback(player);
	return {feedback.large_motor,       feedback.small_motor,   feedback.trigger_resistance, feedback.trigger_vibration,
	        feedback.trigger_frequency, feedback.trigger_shots, feedback.haptic_left,        feedback.haptic_right,
	        feedback.light_bar_set,     feedback.light_bar,     feedback.trigger_blocks};
}

} // namespace Kyty::Uwp::Pad
