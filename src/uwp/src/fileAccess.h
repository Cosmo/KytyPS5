#ifndef EMULATOR_SRC_UWP_FILEACCESS_H_
#define EMULATOR_SRC_UWP_FILEACCESS_H_

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Small file helpers for the app's own code, on the *FromApp functions like the emulator's file
// layer (common/platform/sysWindowsFileIO.cpp).
namespace Kyty::Uwp {

[[nodiscard]] bool                       IsFile(const std::filesystem::path& path);
[[nodiscard]] std::optional<std::string> ReadTextFile(const std::filesystem::path& path);
// A file of up to 32 MB (a game's images), or nothing when it can't be read.
[[nodiscard]] std::optional<std::vector<uint8_t>> ReadBinaryFile(const std::filesystem::path& path);
// Writes `data` to `path` as a whole: into a file next to it first, which then takes its place, so that a reader never sees half of it. Makes
// the folder when it's missing. A Windows error, or 0.
[[nodiscard]] uint32_t WriteFileReplacing(const std::filesystem::path& path, std::string_view data);
// Why the app may not list `folder` (a Windows error, also logged), or 0 when it may: it exists
// and grants the app read access.
[[nodiscard]] uint32_t ListError(const std::filesystem::path& folder);
// Why the app may not write in `folder` (a Windows error), or 0 when it may: a test file is made
// there and deleted again.
[[nodiscard]] uint32_t WriteError(const std::filesystem::path& folder);
// The same for the C library and the other plain Windows calls (the logs, the frame dumps), which reach only folders that grant apps
// access themselves: not the ones the *FromApp functions reach through the file broker, such as the Xbox's USB drives.
[[nodiscard]] uint32_t DirectWriteError(const std::filesystem::path& folder);
// Waits (up to 2 seconds) while game folders and the user data folder deny access: the Xbox gives
// a starting app access to its USB drives a few hundred milliseconds late. The log says when it
// waits and for how long, and names a folder that still cannot be opened.
void WaitForGameFolders();
// The game folders the app could not read at the last check: WaitForGameFolders at app start, then CheckGameFolders. The library takes them
// from here instead of checking each time it shows (the Xbox may refuse its drives for a moment then).
[[nodiscard]] std::vector<std::filesystem::path> UnreadableGameFolders();
// Checks the game folders now (one try each; the library's scan, and its note while it shows), keeps the result for UnreadableGameFolders and
// returns it. The log says when the result changes.
std::vector<std::filesystem::path> CheckGameFolders();
// Whether the app runs on an Xbox, where game folders are on a drive set up on a PC.
[[nodiscard]] bool IsXbox();
// The command that gives UWP apps (ALL APPLICATION PACKAGES) read access to `folder`, or write
// access too. On the Xbox it is for a PC with the drive plugged in, where the drive's letter is
// unknown: X:.
[[nodiscard]] std::wstring GrantCommand(std::filesystem::path folder, bool write = false);
// The subfolders of `folder`; empty when it can't be listed.
[[nodiscard]] std::vector<std::filesystem::path> Subfolders(const std::filesystem::path& folder);

} // namespace Kyty::Uwp

#endif // EMULATOR_SRC_UWP_FILEACCESS_H_
