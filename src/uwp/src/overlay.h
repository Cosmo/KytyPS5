#ifndef EMULATOR_SRC_UWP_OVERLAY_H_
#define EMULATOR_SRC_UWP_OVERLAY_H_

#include <winrt/Windows.UI.Xaml.Controls.h>

#include <cstdint>
#include <memory>

namespace Kyty::Uwp {

// The overlay over a running game, in the system's look: the game and how long it has run, and
// performance at the top left (frame rate, frame times, memory, shaders), the controllers at the
class GameOverlay {
public:
	// UI thread: adds the overlay to the game's page, at `index` among its children.
	GameOverlay(winrt::Windows::UI::Xaml::Controls::Grid const& page, uint32_t index,
	            winrt::hstring const& game_name);
	~GameOverlay();

	void               Show(bool shown);
	[[nodiscard]] bool Shown() const;

private:
	struct State;
	std::shared_ptr<State> m_state;
};

// The overlay's settings as tiles, for the settings page and the game menu: what it shows (Off is OverlayShown) and its size in `overlay`,
// the controllers, the log and the compile notice in `on_screen` (the game menu passes one panel for both), changed in `settings`. Only
// what isn't clear from its name has a text. `changed` runs after each change.
void AddOverlaySettings(winrt::Windows::UI::Xaml::Controls::Panel const&      overlay,
                        winrt::Windows::UI::Xaml::Controls::Panel const&      on_screen,
} // namespace Kyty::Uwp

#endif // EMULATOR_SRC_UWP_OVERLAY_H_
