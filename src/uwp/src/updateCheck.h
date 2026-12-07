#ifndef EMULATOR_SRC_UWP_UPDATECHECK_H_
#define EMULATOR_SRC_UWP_UPDATECHECK_H_

#include <optional>
#include <string>

namespace Kyty::Uwp {

// Where the app's releases are, for the library's note about a newer one.
inline constexpr wchar_t RELEASES_PAGE[] = L"github.com/Cosmo/KytyPS5/releases";

// A release of the app newer than this one: its version ("1.1.26341.1200"), its title (empty when it's only the tag or the version), and its
// notes as plain text with **bold** kept.
struct NewerRelease {
	std::string  version;
	std::wstring title;
	std::wstring notes;
};

// Asks GitHub for the app's latest release (one request, at most 15 seconds) and returns it when it is newer than `current` ("1.1.26338.1546").
// Blocks: call it off the UI thread.
[[nodiscard]] std::optional<NewerRelease> FindNewerRelease(const std::string& current);

} // namespace Kyty::Uwp

#endif // EMULATOR_SRC_UWP_UPDATECHECK_H_
