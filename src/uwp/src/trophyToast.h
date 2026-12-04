#ifndef EMULATOR_SRC_UWP_TROPHYTOAST_H_
#define EMULATOR_SRC_UWP_TROPHYTOAST_H_

#include <string>

namespace Kyty::Uwp {

// A system notification for a trophy a game unlocked: the Xbox's popup (and its list of notifications), or Windows' notification on a PC. Two
// lines, the trophy's name and "Trophy earned!" in the console language, which the Xbox shows as one; no picture, as the Xbox refuses every picture in a notification
// (0x80004005, even the package's logo), so it shows the app's logo. Selecting it activates the app with `link` (App::OnActivated). UI thread.
void ShowTrophyToast(const std::string& name, const std::wstring& link);
// A system notification with a title and a line, for the app's own notices (the macros' recording). UI thread.
void ShowNoticeToast(const std::wstring& title, const std::wstring& text);

} // namespace Kyty::Uwp

#endif // EMULATOR_SRC_UWP_TROPHYTOAST_H_
