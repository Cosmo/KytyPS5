#ifndef EMULATOR_SRC_UWP_MACROS_H_
#define EMULATOR_SRC_UWP_MACROS_H_

#include "padHost.h"

#include <filesystem>
#include <functional>
#include <string>

// Macros (docs/macros.md): button presses for a game from a text file in the data folder's _Macros (<title ID>.txt, else default.txt), for
// unattended test runs and replays of recorded play, while the setting "macros" is on. A file runs on a thread of its own from the game's first
// presented frame and presses player 1's pad on top of the controller (Pad::SetMacroPad); View + Menu + both bumpers records player 1's own
// presses into a file that runs the same way.
namespace Kyty::Uwp::Macros {

// Emulator thread, at a game's start while the setting "macros" is on: reads the game's file and runs it. A line it cannot read is logged, and
// then nothing of the file runs; recording works either way.
void Start(const std::filesystem::path& user_data, const std::string& title_id);
// Whether Start ran: the recording chord records only then (otherwise View + Menu + both bumpers opens the game menu as View + Menu does).
[[nodiscard]] bool Enabled();
// For the overlay's macro row: the game's file (_Macros\<name>; empty: none was found or read) and whether it has run to its end.
struct Status {
	std::wstring file;
	bool         done = false;
};
[[nodiscard]] Status CurrentStatus();
// Each presented frame (window.cpp): the first one starts the game time.
void FramePresented();
// The input thread, when View + Menu + both bumpers are released: starts a recording, or stops it and saves it.
void ToggleRecording();
// The input thread: player 1's own controller state at each change (padHost.cpp), for a recording.
void OnPlayerState(const Pad::HostPadState& state);
// When the game ends (window.cpp): stops the file, lets go of its presses and saves a recording.
void Stop();
// The app's notices ("Recording macro", "Saved ..."), shown by `handler` (app.cpp: a system notification on the UI thread).
void SetNoticeHandler(std::function<void(const std::wstring& title, const std::wstring& text)> handler);

} // namespace Kyty::Uwp::Macros

#endif // EMULATOR_SRC_UWP_MACROS_H_
