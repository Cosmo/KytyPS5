#include "controlsPage.h"

#include "input.h"
#include "settingTiles.h"
#include "settings.h"
#include "xboxLook.h"

#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.System.h>
#include <winrt/Windows.UI.Core.h>
#include <winrt/Windows.UI.Text.h>
#include <winrt/Windows.UI.Xaml.Automation.h>
#include <winrt/Windows.UI.Xaml.Controls.h>
#include <winrt/Windows.UI.Xaml.Documents.h>
#include <winrt/Windows.UI.Xaml.Input.h>
#include <winrt/Windows.UI.Xaml.Markup.h>
#include <winrt/Windows.UI.Xaml.Media.h>
#include <winrt/Windows.UI.Xaml.Shapes.h>
#include <winrt/Windows.UI.h>

#include <algorithm>
#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace Kyty::Uwp {

namespace {

namespace xaml = winrt::Windows::UI::Xaml;

// Laid out like the library's home screen and the trophies: its margins, its header and its controller hints. The mapping is in cards, as the
// Xbox's own Settings show controller shortcuts: a row of them that scrolls sideways, the D-pad moving from card to card.
constexpr wchar_t PageMarkup[] = LR"xaml(
<Grid xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation"
      xmlns:x="http://schemas.microsoft.com/winfx/2006/xaml"
      Background="{ThemeResource ApplicationPageBackgroundThemeBrush}">
  <Grid Padding="0,40,0,32">
    <Grid.RowDefinitions>
      <RowDefinition Height="Auto" />
      <RowDefinition Height="*" />
      <RowDefinition Height="Auto" />
    </Grid.RowDefinitions>

    <TextBlock x:Name="Title" Style="{StaticResource PageTitleTextBlockStyle}" Margin="48,0" />

    <ScrollViewer Grid.Row="1" Margin="0,24,0,0" HorizontalScrollMode="Enabled" HorizontalScrollBarVisibility="Hidden"
                  VerticalScrollMode="Disabled" VerticalScrollBarVisibility="Disabled">
      <StackPanel x:Name="Cards" Orientation="Horizontal" Spacing="24" Padding="48,0" XYFocusKeyboardNavigation="Enabled" />
    </ScrollViewer>

    <Border x:Name="Hints" Grid.Row="2" Style="{StaticResource HintBarStyle}" Margin="48,16,48,0" />
  </Grid>
</Grid>)xaml";

// A piece of the Xbox controller's side of a row: a name ("A button"), a button's symbol, the headset's symbol, or a word between ("+", "/").
struct Part {
	enum class Kind { Name, Button, Headset, Word };
	Kind         kind   = Kind::Name;
	XboxButton   button = XboxButton::A;
	std::wstring text;
};

Part Name(const wchar_t* text) {
	return {Part::Kind::Name, XboxButton::A, text};
}
Part Button(XboxButton button) {
	return {Part::Kind::Button, button, {}};
}
Part Headset() {
	return {Part::Kind::Headset, XboxButton::A, {}};
}
Part Word(const wchar_t* text) {
	return {Part::Kind::Word, XboxButton::A, text};
}

// One row of a card: the Xbox controller's side and what it does in the game.
struct Mapping {
	std::vector<Part> xbox;
	std::wstring      ps5;
};

// As the Xbox's cards of controller shortcuts (measured at 1920x1080, in effective pixels): #303030 (#444444 with the focus), the names with
// small white symbols, a line between the rows. A card is 400 wide, so that two and a part of the next fit on the screen.
constexpr double CARD_WIDTH         = 400;
constexpr double NAME_COLUMN_WIDTH  = 170;
constexpr double BUTTON_SYMBOL_SIZE = 16;
// How far up or down scrolls a card that is taller than the page: about two lines.
constexpr double SCROLL_STEP = 40;

xaml::Style AppStyle(const wchar_t* key) {
	return xaml::Application::Current().Resources().Lookup(winrt::box_value(key)).as<xaml::Style>();
}

// The Xbox controller's side of a row as one text, the symbols in it, so that it wraps like the text.
xaml::Controls::TextBlock XboxSide(const std::vector<Part>& parts) {
	xaml::Controls::TextBlock text;
	text.Style(AppStyle(L"BodyTextBlockStyle"));
	text.TextWrapping(xaml::TextWrapping::Wrap);
	for (size_t index = 0; index < parts.size(); index++) {
		const auto& part = parts[index];
		if (index > 0) {
			winrt::Windows::UI::Xaml::Documents::Run space;
			space.Text(L" ");
			text.Inlines().Append(space);
		}
		winrt::Windows::UI::Xaml::Documents::Run run;
		if (part.kind == Part::Kind::Button || part.kind == Part::Kind::Headset) {
			const auto symbol = part.kind == Part::Kind::Button ? GetButtonSymbol(part.button) : ControllerSymbol {HEADSET_SYMBOL_FONT, {HEADSET_SYMBOL[0], 0}};
			run.FontFamily(xaml::Media::FontFamily(symbol.font));
			run.FontSize(BUTTON_SYMBOL_SIZE);
			run.Text(symbol.glyph);
		} else {
			run.Text(part.text);
		}
		text.Inlines().Append(run);
	}
	return text;
}

xaml::Media::Brush ThemeBrush(const wchar_t* key) {
	return xaml::Application::Current().Resources().Lookup(winrt::box_value(key)).as<xaml::Media::Brush>();
}

// The start of a card's content: its title and what it is about.
xaml::Controls::StackPanel CardContent(const wchar_t* title, const wchar_t* about) {
	const auto                 body = AppStyle(L"BodyTextBlockStyle");
	xaml::Controls::StackPanel content;
	xaml::Controls::TextBlock  heading;
	heading.Style(body);
	heading.FontWeight(winrt::Windows::UI::Text::FontWeights::SemiBold());
	heading.Text(title);
	content.Children().Append(heading);
	xaml::Controls::TextBlock intro;
	intro.Style(body);
	intro.Foreground(ThemeBrush(L"SystemControlForegroundBaseMediumBrush"));
	intro.TextWrapping(xaml::TextWrapping::Wrap);
	intro.Text(about);
	intro.Margin(xaml::ThicknessHelper::FromLengths(0, 2, 0, 10));
	content.Children().Append(intro);
	return content;
}

// A row of a card, with a line above it.
xaml::Controls::Border CardRow(xaml::UIElement const& row) {
	const xaml::Media::SolidColorBrush line(winrt::Windows::UI::ColorHelper::FromArgb(0xFF, 0x55, 0x55, 0x55));
	xaml::Controls::Border             separated;
	separated.BorderBrush(line);
	separated.BorderThickness(xaml::ThicknessHelper::FromLengths(0, 1, 0, 0));
	separated.Padding(xaml::ThicknessHelper::FromLengths(0, 7, 0, 7));
	separated.Child(row);
	return separated;
}

// The card around `content`. It takes the focus, so that the D-pad goes from card to card.
xaml::Controls::ContentControl CardFrame(xaml::Controls::StackPanel const& content) {
	const xaml::Media::SolidColorBrush normal(winrt::Windows::UI::ColorHelper::FromArgb(0xFF, 0x30, 0x30, 0x30));
	const xaml::Media::SolidColorBrush focused(winrt::Windows::UI::ColorHelper::FromArgb(0xFF, 0x44, 0x44, 0x44));

	// Taller than the page, a card scrolls inside itself; its scroll bar shows that there is more.
	xaml::Controls::ScrollViewer scroller;
	scroller.VerticalScrollMode(xaml::Controls::ScrollMode::Enabled);
	scroller.VerticalScrollBarVisibility(xaml::Controls::ScrollBarVisibility::Auto);
	scroller.IsTabStop(false);
	scroller.Content(content);
	xaml::Controls::Border frame;
	frame.Background(normal);
	frame.Padding(xaml::ThicknessHelper::FromLengths(20, 16, 20, 16));
	frame.Child(scroller);
	xaml::Controls::ContentControl card;
	card.Width(CARD_WIDTH);
	card.IsTabStop(true);
	card.UseSystemFocusVisuals(true);
	card.HorizontalContentAlignment(xaml::HorizontalAlignment::Stretch);
	card.VerticalContentAlignment(xaml::VerticalAlignment::Stretch);
	card.Content(frame);
	card.GotFocus([frame, focused](auto const&, auto const&) { frame.Background(focused); });
	card.LostFocus([frame, normal](auto const&, auto const&) { frame.Background(normal); });
	// Up and down scroll a card that is taller than the page; at its ends they go on as usual.
	card.KeyDown([scroller](auto const&, xaml::Input::KeyRoutedEventArgs const& args) {
		using winrt::Windows::System::VirtualKey;
		const auto key  = args.Key();
		const bool down = key == VirtualKey::GamepadDPadDown || key == VirtualKey::GamepadLeftThumbstickDown || key == VirtualKey::Down;
		const bool up   = key == VirtualKey::GamepadDPadUp || key == VirtualKey::GamepadLeftThumbstickUp || key == VirtualKey::Up;
		const double offset = scroller.VerticalOffset();
		if (down && offset < scroller.ScrollableHeight()) {
			scroller.ChangeView(nullptr, std::min(offset + SCROLL_STEP, scroller.ScrollableHeight()), nullptr);
			args.Handled(true);
		} else if (up && offset > 0) {
			scroller.ChangeView(nullptr, std::max(offset - SCROLL_STEP, 0.0), nullptr);
			args.Handled(true);
		}
	});
	return card;
}

// A card of the mapping: its title and what it is about, then its rows, each the Xbox controller's side and what it does.
xaml::Controls::ContentControl Card(const wchar_t* title, const wchar_t* about, const std::vector<Mapping>& rows) {
	const auto body    = AppStyle(L"BodyTextBlockStyle");
	const auto content = CardContent(title, about);
	for (const auto& row: rows) {
		xaml::Controls::Grid table_row;
		table_row.ColumnSpacing(16);
		xaml::Controls::ColumnDefinition name_column;
		name_column.Width(xaml::GridLengthHelper::FromPixels(NAME_COLUMN_WIDTH));
		table_row.ColumnDefinitions().Append(name_column);
		table_row.ColumnDefinitions().Append(xaml::Controls::ColumnDefinition {});
		const auto xbox = XboxSide(row.xbox);
		table_row.Children().Append(xbox);
		xaml::Controls::TextBlock ps5;
		ps5.Style(body);
		ps5.TextWrapping(xaml::TextWrapping::Wrap);
		ps5.Text(row.ps5);
		xaml::Controls::Grid::SetColumn(ps5, 1);
		table_row.Children().Append(ps5);
		content.Children().Append(CardRow(table_row));
	}
	return CardFrame(content);
}

// The Connected card's rows (Controllers): per controller a dot at the one used last, its player, its symbol, then its name over its connection
// and battery, and the headset after one with a headset microphone (dimmed while the settings' microphone option is off). Rebuilt only when that
// changes.
struct ConnectedList {
	xaml::Controls::StackPanel  rows;
	std::optional<std::wstring> listed;
	bool                        headset_mic_option = false;
};

void ListConnected(ConnectedList& list) {
	const auto   controllers = ConnectedControllers();
	std::wstring listed;
	for (const auto& controller: controllers) {
		listed += std::to_wstring(controller.player) + controller.name + L"|" + controller.detail + (controller.latest ? L"*" : L"") +
		          (controller.headset_mic ? L"h" : L"") + L"\n";
	}
	if (list.listed == listed) {
		return;
	}
	list.listed     = listed;
	auto       rows = list.rows.Children();
	const auto body = AppStyle(L"BodyTextBlockStyle");
	const auto high = ThemeBrush(L"SystemControlForegroundBaseHighBrush");
	const auto dim  = ThemeBrush(L"SystemControlForegroundBaseMediumBrush");
	rows.Clear();
	if (controllers.empty()) {
		xaml::Controls::TextBlock none;
		none.Style(body);
		none.Foreground(dim);
		none.Text(L"No controllers connected");
		rows.Append(CardRow(none));
		return;
	}
	const auto symbol = GetControllerSymbol();
	for (const auto& controller: controllers) {
		xaml::Controls::Grid row;
		row.ColumnSpacing(8);
		for (const auto width: {xaml::GridLengthHelper::Auto(), xaml::GridLengthHelper::Auto(), xaml::GridLengthHelper::Auto(),
		                        xaml::GridLengthHelper::FromValueAndType(1.0, xaml::GridUnitType::Star), xaml::GridLengthHelper::Auto()}) {
			xaml::Controls::ColumnDefinition column;
			column.Width(width);
			row.ColumnDefinitions().Append(column);
		}
		// Each piece at the top of the row, beside the controller's name.
		const auto place = [&row](xaml::FrameworkElement const& element, int32_t column, double top) {
			element.VerticalAlignment(xaml::VerticalAlignment::Top);
			element.Margin(xaml::ThicknessHelper::FromLengths(0, top, 0, 0));
			xaml::Controls::Grid::SetColumn(element, column);
			row.Children().Append(element);
		};

		xaml::Shapes::Ellipse dot;
		dot.Width(6);
		dot.Height(6);
		dot.Fill(high);
		dot.Opacity(controller.latest ? 1.0 : 0.0);
		place(dot, 0, 7);

		xaml::Controls::TextBlock number;
		number.Style(body);
		number.Text(controller.player < 0 ? std::wstring(L"\u2013") : L"P" + std::to_wstring(controller.player + 1));
		place(number, 1, 0);

		// A DSU controller: the network symbol of Segoe MDL2 Assets.
		xaml::Controls::TextBlock icon;
		icon.FontFamily(xaml::Media::FontFamily(controller.network ? L"Segoe MDL2 Assets" : symbol.font));
		icon.Text(controller.network ? L"\xE701" : symbol.glyph);
		place(icon, 2, 2);

		xaml::Controls::StackPanel names;
		xaml::Controls::TextBlock  name;
		name.Style(body);
		name.TextWrapping(xaml::TextWrapping::Wrap);
		name.Text(controller.name);
		names.Children().Append(name);
		xaml::Controls::TextBlock detail;
		detail.Style(body);
		detail.Foreground(dim);
		detail.TextWrapping(xaml::TextWrapping::Wrap);
		detail.Text(controller.detail);
		names.Children().Append(detail);
		place(names, 3, 0);

		if (controller.headset_mic) {
			xaml::Controls::TextBlock headset;
			headset.FontFamily(xaml::Media::FontFamily(HEADSET_SYMBOL_FONT));
			headset.Text(HEADSET_SYMBOL);
			headset.Opacity(list.headset_mic_option ? 1.0 : 0.4);
			const auto* description = list.headset_mic_option ? L"Microphone" : L"Microphone (off in the settings)";
			xaml::Controls::ToolTipService::SetToolTip(headset, winrt::box_value(description));
			xaml::Automation::AutomationProperties::SetName(headset, description);
			place(headset, 4, 2);
		}
		rows.Append(CardRow(row));
	}
}

xaml::Controls::ContentControl ConnectedCard(ConnectedList& list) {
	const auto content = CardContent(L"Connected", L"The dot marks the controller used last.");
	content.Children().Append(list.rows);
	ListConnected(list);
	return CardFrame(content);
}

struct Page {
	std::function<void()>          back;
	std::function<void()>          open_players; // Controllers: A on the Connected card
	bool                           left = false;
	xaml::Controls::Grid           root {nullptr};
	winrt::event_token             unloaded;
	std::shared_ptr<ConnectedList> connected; // Controllers' Connected card
	xaml::DispatcherTimer          timer {nullptr}; // refreshes it while the page shows

	void Back() {
		if (!left) {
			left = true;
			back();
		}
	}
	void OpenPlayers() {
		if (!left) {
			left = true;
			open_players();
		}
	}
};

// Button layout (`controllers` false; its title after `place` when given), or Controllers: the Connected card first, whose A runs
// `open_players`, then the same cards.
xaml::UIElement BuildPage(std::function<void()> back, const wchar_t* place, bool controllers, std::function<void()> open_players = {}) {
	auto page          = std::make_shared<Page>();
	page->back         = std::move(back);
	page->open_players = std::move(open_players);
	page->root         = xaml::Markup::XamlReader::Load(PageMarkup).as<xaml::Controls::Grid>();
	const auto& root   = page->root;
	const auto  hints  = root.FindName(L"Hints").as<xaml::Controls::Border>();
	SetHints(hints, {{XboxButton::B, L"Back"}});
	const auto title = root.FindName(L"Title").as<xaml::Controls::TextBlock>();
	if (controllers) {
		title.Text(L"Controllers");
	} else if (place != nullptr) {
		SetPageTitle(title, place, L"Button layout");
	} else {
		title.Text(L"Button layout");
	}

	// The mapping of input.cpp (BUTTONS, MapReading, the chords), the headset of the settings page's controller options, and the app's own
	// shortcuts.
	const auto cards = root.FindName(L"Cards").as<xaml::Controls::StackPanel>();
	using B          = XboxButton;
	if (controllers) {
		page->connected                     = std::make_shared<ConnectedList>();
		page->connected->headset_mic_option = LoadSettings().headset_mic;
		const auto connected = ConnectedCard(*page->connected);
		// A (Enter, a click) opens Players, where each controller's player is chosen; the hint bar says so while the card has the focus.
		connected.GotFocus([hints](auto const&, auto const&) { SetHints(hints, {{XboxButton::A, L"Change players"}, {XboxButton::B, L"Back"}}); });
		connected.LostFocus([hints](auto const&, auto const&) { SetHints(hints, {{XboxButton::B, L"Back"}}); });
		connected.KeyDown([weak = std::weak_ptr<Page>(page)](auto const&, xaml::Input::KeyRoutedEventArgs const& args) {
			using winrt::Windows::System::VirtualKey;
			if (const auto key = args.Key(); key == VirtualKey::GamepadA || key == VirtualKey::Enter || key == VirtualKey::Space) {
				args.Handled(true);
				if (auto shared = weak.lock()) {
					shared->OpenPlayers();
				}
			}
		});
		connected.Tapped([weak = std::weak_ptr<Page>(page)](auto const&, auto const&) {
			if (auto shared = weak.lock()) {
				shared->OpenPlayers();
			}
		});
		cards.Children().Append(connected);
		page->timer = xaml::DispatcherTimer();
		page->timer.Interval(std::chrono::milliseconds(250));
		page->timer.Tick([connected = page->connected](auto const&, auto const&) { ListConnected(*connected); });
		page->timer.Start();
	}
	cards.Children().Append(Card(L"Buttons", L"Each Xbox button works as a DualSense button.",
	                             {
	                                 {{Name(L"A button"), Button(B::A)}, L"Cross"},
	                                 {{Name(L"B button"), Button(B::B)}, L"Circle"},
	                                 {{Name(L"X button"), Button(B::X)}, L"Square"},
	                                 {{Name(L"Y button"), Button(B::Y)}, L"Triangle"},
	                                 {{Name(L"D-pad"), Button(B::DPad)}, L"Directional buttons"},
	                                 {{Name(L"Menu button"), Button(B::Menu)}, L"Options"},
	                             }));
	cards.Children().Append(Card(L"Sticks, bumpers and triggers", L"They work as on a DualSense.",
	                             {
	                                 {{Name(L"Left stick"), Button(B::LeftStick)}, L"Left stick. Press the stick in for L3."},
	                                 {{Name(L"Right stick"), Button(B::RightStick)}, L"Right stick. Press the stick in for R3."},
	                                 {{Name(L"Left/right bumper"), Button(B::LeftBumper), Word(L"/"), Button(B::RightBumper)}, L"L1 / R1"},
	                                 {{Name(L"Left/right trigger"), Button(B::LeftTrigger), Word(L"/"), Button(B::RightTrigger)}, L"L2 / R2"},
	                             }));
	cards.Children().Append(Card(L"DualSense extras", L"What the Xbox controller does not have. Hold View for the touchpad and the motion sensors.",
	                             {
	                                 {{Name(L"View"), Button(B::View), Word(L"+"), Name(L"left stick"), Button(B::LeftStick)},
	                                  L"Touchpad. Move the stick to slide a finger across the touchpad, and press the stick in to click the touchpad. Let go of View to lift "
	                                  L"the finger."},
	                                 {{Name(L"View"), Button(B::View), Word(L"+"), Name(L"right stick"), Button(B::RightStick)},
	                                  L"Motion sensors. Up and down tip the controller forward and back, left and right lean it to the side."},
	                                 {{Name(L"View"), Button(B::View), Word(L"+"), Name(L"right stick pressed in"), Button(B::RightStick)},
	                                  L"Motion sensors. Left and right turn the controller as it lies flat. Up and down still tip it."},
	                                 {{Name(L"Headset speaker"), Headset()}, L"Plays the sound of player 1's DualSense speaker."},
	                                 {{Name(L"Headset microphone"), Headset()}, L"Works as player 1's DualSense microphone. Turn it on in Settings › Controller › Feedback and audio."},
	                             }));
	cards.Children().Append(Card(L"KytyPS5", L"Shortcuts during a game.",
	                             {
	                                 {{Name(L"View"), Button(B::View), Word(L"+"), Name(L"Menu"), Button(B::Menu)}, L"Opens the game menu."},
	                                 {{Name(L"View"), Button(B::View), Word(L"+"), Name(L"Menu"), Button(B::Menu), Word(L"+"), Button(B::LeftTrigger),
	                                   Word(L"+"), Button(B::RightTrigger)},
	                                  L"Shows or hides the overlay."},
	                             }));

	// Back: B, Escape or the window's back button (shown while the page is open).
	root.KeyDown([weak = std::weak_ptr<Page>(page)](auto const&, xaml::Input::KeyRoutedEventArgs const& args) {
		if (args.Key() == winrt::Windows::System::VirtualKey::GamepadB || args.Key() == winrt::Windows::System::VirtualKey::Escape) {
			args.Handled(true);
			if (auto shared = weak.lock()) {
				shared->Back();
			}
		}
	});
	auto navigation = winrt::Windows::UI::Core::SystemNavigationManager::GetForCurrentView();
	navigation.AppViewBackButtonVisibility(winrt::Windows::UI::Core::AppViewBackButtonVisibility::Visible);
	auto back_token = navigation.BackRequested(
	    [weak = std::weak_ptr<Page>(page)](auto const&, winrt::Windows::UI::Core::BackRequestedEventArgs const& args) {
		    args.Handled(true);
		    if (auto shared = weak.lock()) {
			    shared->Back();
		    }
	    });
	// The focus on the first card, for B and for going from card to card.
	root.Loaded([weak = winrt::make_weak(cards)](auto const&, auto const&) {
		if (auto shown = weak.get(); shown && shown.Children().Size() > 0) {
			shown.Children().GetAt(0).as<xaml::Controls::Control>().Focus(xaml::FocusState::Keyboard);
		}
	});
	// The page's state lives while the page is shown: this handler holds it and removes itself when the page goes.
	page->unloaded = root.Unloaded([page, navigation, back_token](auto const&, auto const&) {
		navigation.BackRequested(back_token);
		navigation.AppViewBackButtonVisibility(winrt::Windows::UI::Core::AppViewBackButtonVisibility::Collapsed);
		if (page->timer != nullptr) {
			page->timer.Stop();
		}
		page->left = true;
		page->root.Unloaded(page->unloaded);
	});
	return root;
}

} // namespace

xaml::UIElement CreateControlsPage(std::function<void()> back, const wchar_t* place) {
	return BuildPage(std::move(back), place, false);
}

xaml::UIElement CreateControllersPage(std::function<void()> back, std::function<void()> open_players) {
	return BuildPage(std::move(back), nullptr, true, std::move(open_players));
}

} // namespace Kyty::Uwp
