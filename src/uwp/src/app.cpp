#include "app.h"

#include "emulatorHost.h"
#include "fileAccess.h"
#include "gameImages.h"
#include "gameLibrary.h"
#include "gameSource.h"
#include "input.h"
#include "launcher.h"
#include "log.h"
#include "graphics/host_gpu/d3d12/presentationStubs.h"
#include "overlay.h"
#include "settingsPage.h"
#include "trophiesPage.h"
#include "trophyToast.h"
#include "controlsPage.h"
#include "settings.h"

#include <windows.h>
#include <fileapifromapp.h>

#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Windows.ApplicationModel.DataTransfer.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Display.Core.h>
#include <winrt/Windows.Storage.h>
#include <winrt/Windows.UI.Xaml.Controls.Primitives.h>
#include <winrt/Windows.System.h>
#include <winrt/Windows.UI.Core.h>
#include <winrt/Windows.UI.ViewManagement.h>
#include <winrt/Windows.UI.Xaml.Input.h>
#include <winrt/Windows.UI.Xaml.Controls.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Kyty::Uwp {

namespace xaml       = winrt::Windows::UI::Xaml;
namespace activation = winrt::Windows::ApplicationModel::Activation;

namespace {

// On an Xbox the app's window has 1920 x 1080 pixels whatever mode the TV is in, so without this the game's picture went to the screen at 1080p
// and the console scaled that up. RetroArch makes its picture the size of the TV's mode (HdmiDisplayInformation), and the DirectX team's notes
// on UWP for Xbox Series X|S allow a 4K swap chain that the console scales as needed. The factor by which the TV's mode is larger than the window's
// pixels (1 elsewhere): the panel's pixel scale grows by it, so the swap chain gets the TV's size and its inverse transform keeps it in the panel.
	static float logged = 0.0f;
	if (!IsXbox() || composition_scale <= 0.0f) {
		return 1.0f;
	}
	float scale = 1.0f;
	try {
		const auto hdmi = winrt::Windows::Graphics::Display::Core::HdmiDisplayInformation::GetForCurrentView();
		if (hdmi == nullptr) {
			return 1.0f;
		}
		const auto  mode          = hdmi.GetCurrentDisplayMode();
		const auto  bounds        = xaml::Window::Current().Bounds();
		const float window_pixels = bounds.Width * composition_scale;
		if (mode == nullptr || window_pixels <= 0.0f) {
			return 1.0f;
		}
		scale = std::max(1.0f, static_cast<float>(mode.ResolutionWidthInRawPixels()) / window_pixels);
		if (scale != logged) {
			logged = scale;
			Log("screen: the TV is at %ux%u, the window has %.0fx%.0f pixels: the picture is made %.2f times larger\n", mode.ResolutionWidthInRawPixels(),
			    mode.ResolutionHeightInRawPixels(), window_pixels, bounds.Height * composition_scale, scale);
		}
	} catch (winrt::hresult_error const& error) {
		Log("screen: the TV's mode could not be read (0x%08x)\n", static_cast<uint32_t>(error.code()));
		return 1.0f;
	}
	return scale;
}

constexpr wchar_t GameMarkup[] = LR"xaml(
<Grid xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation"
      xmlns:x="http://schemas.microsoft.com/winfx/2006/xaml"
      Background="Black">
  <SwapChainPanel x:Name="Panel" HorizontalAlignment="Center" VerticalAlignment="Center" />
      </StackPanel>
  </Grid>

  <Grid x:Name="Menu" Visibility="Collapsed">
      <Grid.RowDefinitions>
        <RowDefinition Height="Auto" />
        <RowDefinition Height="Auto" />
        <RowDefinition Height="*" />
      </Grid.RowDefinitions>
                 Foreground="{ThemeResource SystemControlForegroundBaseMediumBrush}" />
      <TextBlock x:Name="MenuTitle" Grid.Row="1" Style="{StaticResource SubtitleTextBlockStyle}"
        <ListView x:Name="MenuItems" SelectionMode="None" IsItemClickEnabled="True" Margin="-12,0">
          <ListView.ItemContainerStyle>
            <Style TargetType="ListViewItem">
              <Setter Property="CornerRadius" Value="0" />
            </Style>
          </ListView.ItemContainerStyle>
        </ListView>
        <TextBlock x:Name="MenuStatus" Style="{StaticResource CaptionTextBlockStyle}" Margin="0,12,0,0"
                   Foreground="{ThemeResource SystemControlForegroundBaseMediumBrush}" Visibility="Collapsed"
                   Text="Saving, then back to the library..." />
      </StackPanel>
    </Grid>
  </Grid>
</Grid>)xaml";

// Shown instead of the game when it can't start.
constexpr wchar_t ProblemMarkup[] = LR"(
<Grid xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation"
      xmlns:x="http://schemas.microsoft.com/winfx/2006/xaml"
      xmlns:muxc="using:Microsoft.UI.Xaml.Controls" Padding="48">
  <StackPanel MaxWidth="640" VerticalAlignment="Center" Spacing="16">
    <TextBlock Text="The game can't start" Style="{StaticResource TitleTextBlockStyle}" />
    <TextBlock x:Name="Game" Style="{StaticResource BodyTextBlockStyle}" TextWrapping="Wrap"
               Opacity="0.7" />
    <muxc:InfoBar x:Name="Problem" IsOpen="True" IsClosable="False" Severity="Error" />
    <TextBox x:Name="Command" IsReadOnly="True" FontFamily="Consolas" TextWrapping="Wrap" />
    <StackPanel Orientation="Horizontal" Spacing="8">
      <Button x:Name="CopyCommand" Content="Copy command"
              Style="{StaticResource AccentButtonStyle}" />
      <Button x:Name="Retry" Content="Retry" />
    </StackPanel>
  </StackPanel>
</Grid>)";

// A kyty://run activation: a game folder (?game=<folder>) or a title ID (?title=<ID>, looked
struct RunRequest {
	std::filesystem::path folder;
	std::string           title_id;
	// How many times the app restarted for this game (retry=<n>, see EmulatorHost::RestartForAddressCollision).
	uint32_t retry = 0;
};

// The arguments as a kyty:// link to `host`, or nothing. The scheme is KYTY_UWP_PROTOCOL of the build ("kyty", or another name for a build
// installed next to it).
std::optional<winrt::Windows::Foundation::Uri> KytyLink(winrt::hstring const& arguments, std::wstring_view host) {
	if (arguments.empty()) {
		return std::nullopt;
	}
	try {
		winrt::Windows::Foundation::Uri uri(arguments);
		if (std::wstring_view(uri.SchemeName()).substr(0, 4) != L"kyty" || uri.Host() != host) {
			return std::nullopt;
		}
		return uri;
	} catch (const winrt::hresult_error&) {
	}
	return std::nullopt;
}

// A trophy notification's link: kyty://trophy?title=<title ID>&name=<the trophy's name>. It comes back as the notification's activation
// argument, so the scheme is never resolved and any build's name works.
struct TrophyLink {
	std::string title_id;
	std::string name;
};

winrt::hstring TrophyLinkArguments(const std::string& title_id, const std::string& name) {
	using winrt::Windows::Foundation::Uri;
	return L"kyty://trophy?title=" + Uri::EscapeComponent(winrt::to_hstring(title_id)) + L"&name=" + Uri::EscapeComponent(winrt::to_hstring(name));
}

std::optional<TrophyLink> TrophyLinkFromArguments(winrt::hstring const& arguments) {
	const auto uri = KytyLink(arguments, L"trophy");
	if (!uri) {
		return std::nullopt;
	}
	try {
		TrophyLink link;
		for (const auto& entry: uri->QueryParsed()) {
			if (entry.Name() == L"title") {
				link.title_id = winrt::to_string(entry.Value());
			} else if (entry.Name() == L"name") {
				link.name = winrt::to_string(entry.Value());
			}
		}
		if (!link.title_id.empty()) {
			return link;
		}
	} catch (const winrt::hresult_error&) {
	}
	return std::nullopt;
}

// While a game runs: shows a trophy's details over it (SetUpGameMenu).
std::function<void(const TrophyLink&)> g_trophy_over_game;

std::optional<RunRequest> RunRequestFromArguments(winrt::hstring const& arguments) {
	const auto uri = KytyLink(arguments, L"run");
	if (!uri) {
		return std::nullopt;
	}
	try {
		RunRequest request;
		bool       found = false;
		for (const auto& entry: uri->QueryParsed()) {
			if (entry.Name() == L"game") {
				request.folder = std::filesystem::path(std::wstring(entry.Value()));
				found          = true;
			} else if (entry.Name() == L"title") {
				request.title_id = winrt::to_string(entry.Value());
				found            = true;
			} else if (entry.Name() == L"retry") {
				request.retry = static_cast<uint32_t>(std::wcstoul(std::wstring(entry.Value()).c_str(), nullptr, 10));
			}
		}
		if (found) {
			return request;
		}
	} catch (const winrt::hresult_error&) {
	}
	return std::nullopt;
}

struct GameProblem {
	winrt::hstring title;
	winrt::hstring message;
	// The command that fixes it, if one does.
	winrt::hstring command;
};

// Why the game in `game` can't start, if it can't. Game folders have to grant UWP apps read
// access ("ALL APPLICATION PACKAGES", see docs/uwp.md); files are then read directly, as fast
// as on the desktop.
std::optional<GameProblem> CheckGame(const std::filesystem::path& game) {
	const auto                eboot = game / L"eboot.bin";
	WIN32_FILE_ATTRIBUTE_DATA attributes {};
	if (IsArchivePath(game)) {
		// the archive itself must be readable and hold the game
		if (GetFileAttributesExFromAppW(game.c_str(), GetFileExInfoStandard, &attributes) == 0) {
			Log("cannot read %ls (error %lu)\n", game.c_str(), GetLastError());
			return GameProblem {L"The archive can't be read", winrt::hstring(game.wstring())};
		}
		if (GameFileExists(eboot)) {
			return std::nullopt;
		}
		return GameProblem {L"No game in this archive", L"The archive has no eboot.bin at its root."};
	}
	if (GetFileAttributesExFromAppW(eboot.c_str(), GetFileExInfoStandard, &attributes)) {
		return std::nullopt;
	}
	const auto error = GetLastError();
	Log("cannot read %ls (error %lu)\n", eboot.c_str(), error);
	if (error == ERROR_ACCESS_DENIED) {
		const auto games = game.has_parent_path() ? game.parent_path() : game;
		return GameProblem {
		    L"KytyPS5 may not read this folder",
		    IsXbox() ? L"Apps need read access to your games folder, which a PC gives: plug the "
		               L"drive (NTFS) into a PC, open the folder's Properties > Security > Edit > "
		               L"Add, enter ALL APPLICATION PACKAGES and keep Read & execute, or run this "
		               L"command there, with the drive's letter for X:. Then plug it back in and retry."
		             : L"Give apps read access to your games folder, then retry: in Explorer, open "
		               L"the folder's Properties > Security > Edit > Add, enter ALL APPLICATION "
		               L"PACKAGES and keep Read & execute. Or run this command:",
		    winrt::hstring(GrantCommand(games))};
	}
	if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) {
		return GameProblem {L"No game in this folder", L"The folder has no eboot.bin."};
	}
	return GameProblem {L"The game can't be read",
	                        winrt::to_hstring(static_cast<uint32_t>(error))};
}

xaml::UIElement CreateProblemPage(winrt::hstring const& subject, GameProblem const& problem,
                                  std::function<xaml::UIElement()> retry) {
	auto page = xaml::Markup::XamlReader::Load(ProblemMarkup).as<xaml::FrameworkElement>();
	page.FindName(L"Game").as<xaml::Controls::TextBlock>().Text(subject);
	auto info = page.FindName(L"Problem").as<winrt::Microsoft::UI::Xaml::Controls::InfoBar>();
	info.Title(problem.title);
	info.Message(problem.message);
	auto       command     = page.FindName(L"Command").as<xaml::Controls::TextBox>();
	auto       copy        = page.FindName(L"CopyCommand").as<xaml::Controls::Button>();
	const auto has_command = problem.command.empty() ? xaml::Visibility::Collapsed
	                                                 : xaml::Visibility::Visible;
	command.Text(problem.command);
	command.Visibility(has_command);
	copy.Click([text = problem.command](auto const&, auto const&) {
		winrt::Windows::ApplicationModel::DataTransfer::DataPackage package;
		package.SetText(text);
		winrt::Windows::ApplicationModel::DataTransfer::Clipboard::SetContent(package);
	});
	page.FindName(L"Retry").as<xaml::Controls::Button>().Click(
	    [retry = std::move(retry)](auto const&, auto const&) {
		    xaml::Window::Current().Content(retry());
	    });
	return page;
}

winrt::fire_and_forget ShowLaunchBackdrop(xaml::Controls::Image image, std::filesystem::path path) {
	if (auto bitmap = co_await LoadImageAsync(image.Dispatcher(), path, 1920)) {
		image.Source(bitmap);
		image.Opacity(1.0);
	}
}

}


// Sets up the game menu and the overlay of the page of `game`.
void SetUpGameMenu(xaml::Controls::Grid const& page, GameEntry const& game, winrt::hstring const& title) {
	auto trophies_view = page.FindName(L"MenuTrophies").as<xaml::Controls::Grid>();

	// The overlay goes under the menu, over the launch screen: its log shows the start too.
	uint32_t menu_index = 0;
	page.Children().IndexOf(menu, menu_index);
	auto overlay = std::make_shared<GameOverlay>(page, menu_index, title);
	overlay->Show(OverlayShown());
		const bool shown = !overlay->Shown();
		overlay->Show(shown);
		SetOverlayShown(shown);
	};

		const auto shown_if = [](bool shown) { return shown ? xaml::Visibility::Visible : xaml::Visibility::Collapsed; };
		list.Visibility(shown_if(view == MenuView::Entries));
		trophies_view.Visibility(shown_if(view == MenuView::Trophies));
	// The running game's trophies, read anew each time so that the ones earned in this session show.
		set_view(MenuView::Trophies);
	};
		set_view(MenuView::Entries);
		FocusControl(items.ContainerFromIndex(from));

		menu.Visibility(open ? xaml::Visibility::Visible : xaml::Visibility::Collapsed);
		if (open) {
			set_view(MenuView::Entries);
			menu.UpdateLayout();
		}
	};
	const auto is_open = [menu] { return menu.Visibility() == xaml::Visibility::Visible; };

	// A trophy notification selected during the game: the trophy's details over it, the game's input paused while they show (and after them
	// while the menu is open).
	g_trophy_over_game = [is_open](const TrophyLink& link) {
		PauseGameInput(true);
		ShowTrophyDetails(link.title_id, link.name, [is_open] {
				PauseGameInput(false);
			}
		});
	};

			show(false);
			return;
		}
		if (is(trophies)) {
			open_trophies();
			return;
		}
			return;
		}
		items.IsEnabled(false);
		status.Visibility(xaml::Visibility::Visible);
		EmulatorHost::Get().QuitToLibrary();
	});

	// B (or Escape) goes back from Settings or Trophies to the entries and closes the menu from there; View + Menu (or Escape) opens it.
	// View + Menu with both triggers pulled (or F3) shows or hides the overlay.
	menu.KeyDown([show, in_subview, close_subview](auto const&, xaml::Input::KeyRoutedEventArgs const& args) {
		if (args.Key() == winrt::Windows::System::VirtualKey::GamepadB ||
		    args.Key() == winrt::Windows::System::VirtualKey::Escape) {
			args.Handled(true);
			if (in_subview()) {
				close_subview();
		}
	});
	winrt::Windows::UI::Core::CoreWindow::GetForCurrentThread().KeyDown(
	    [show, is_open, toggle_overlay](auto const&, winrt::Windows::UI::Core::KeyEventArgs const& args) {
			    args.Handled(true);
			    show(true);
		    } else if (args.VirtualKey() == winrt::Windows::System::VirtualKey::F3) {
			    args.Handled(true);
			    toggle_overlay();
		    }
	    });
	const auto dispatcher = page.Dispatcher();
	OnChords(
	    [dispatcher, show, is_open] {
		    (void)dispatcher.RunAsync(winrt::Windows::UI::Core::CoreDispatcherPriority::Normal,
		                              [show, is_open] { show(!is_open()); });
	    },
	    [dispatcher, toggle_overlay] {
		    (void)dispatcher.RunAsync(winrt::Windows::UI::Core::CoreDispatcherPriority::Normal,
		                              [toggle_overlay] { toggle_overlay(); });
	    });
}

// The emulator's page: a panel the emulator presents to, filling the window, under the game's
// launch screen until the game runs, and the game menu.
xaml::UIElement CreateEmulatorPage(std::filesystem::path game) {
	auto page = xaml::Markup::XamlReader::Load(GameMarkup).as<xaml::Controls::Grid>();
	const auto entry = ReadGame(game);
	const auto title = winrt::to_hstring(entry.name);
	SetUpGameMenu(page, entry, title);
	// Trophies the game unlocks show as system notifications, made on the UI thread from a copy of the name; selecting one opens the trophy.
	Libs::Graphics::SetTrophyUnlockHandler(
	    [dispatcher = page.Dispatcher(), title_id = entry.title_id](std::string_view name, int32_t /*grade*/, std::span<const std::byte> /*icon_png*/) {
		    (void)dispatcher.RunAsync(winrt::Windows::UI::Core::CoreDispatcherPriority::Normal, [title_id, name = std::string(name)] {
			    ShowTrophyToast(name, std::wstring(TrophyLinkArguments(title_id, name)));
		    });
	    });
	page.FindName(L"Title").as<xaml::Controls::TextBlock>().Text(title);
	auto panel = page.FindName(L"Panel").as<xaml::Controls::SwapChainPanel>();
	// The game's picture is 16:9: the panel is the largest 16:9 rectangle that fits the window (black bars around it), so the picture is never stretched.
	page.SizeChanged([panel](auto const& sender, auto const&) {
		const auto   area   = sender.template as<xaml::FrameworkElement>();
		const double width  = area.ActualWidth();
		const double height = area.ActualHeight();
		if (width <= 0.0 || height <= 0.0) {
			return;
		}
		double panel_width  = width;
		double panel_height = width * 9.0 / 16.0;
		if (panel_height > height) {
			panel_height = height;
			panel_width  = height * 16.0 / 9.0;
		}
		panel.Width(panel_width);
		panel.Height(panel_height);
	});
        EmulatorHost::Get().SetPanelSize(static_cast<float>(panel.ActualWidth()),
		                                                     static_cast<float>(panel.ActualHeight()),
		                                                     panel.CompositionScaleX() * output,
		                                                     panel.CompositionScaleY() * output);
	};
	panel.SizeChanged([report_size](auto const& sender, auto const&) {
		report_size(sender.template as<xaml::Controls::SwapChainPanel>());
	});
	panel.CompositionScaleChanged(
	    [report_size](xaml::Controls::SwapChainPanel const& sender, auto const&) { report_size(sender); });
	// On Xbox, B navigates back; in a game it is Circle.
	winrt::Windows::UI::Core::SystemNavigationManager::GetForCurrentView().BackRequested(
	    [](auto const&, winrt::Windows::UI::Core::BackRequestedEventArgs const& args) {
		    args.Handled(true);
	    });
	panel.Loaded([report_size, game = std::move(game)](auto const& sender, auto const&) {
		auto loaded = sender.template as<xaml::Controls::SwapChainPanel>();
		report_size(loaded);
		EmulatorHost::Get().Start(loaded, game);
	});
	return page;
}

// The game's page, or why it can't start.
xaml::UIElement CreateGamePage(std::filesystem::path game) {
	if (const auto problem = CheckGame(game)) {
		return CreateProblemPage(game.wstring().c_str(), *problem,
		                         [game] { return CreateGamePage(game); });
	}
	return CreateEmulatorPage(std::move(game));
}

// The page for a game identified by its title ID.
xaml::UIElement CreateTitlePage(std::string title_id) {
	if (const auto game = FindGame(title_id)) {
		return CreateGamePage(game->folder);
	}
	std::wstring folders;
	for (const auto& folder: GameFolders()) {
		folders += L"\n" + folder.wstring();
	}
	return CreateProblemPage(winrt::to_hstring(title_id),
	                         {L"No game with this title ID",
	                          winrt::hstring(L"It isn't in the game folders:") + folders.c_str()},
	                         [title_id] { return CreateTitlePage(title_id); });
}

	LauncherActions actions;
		SetLastPlayed(game.title_id);
		xaml::Window::Current().Content(CreateGamePage(game.folder));
	};
	actions.open_settings = [] {
		xaml::Window::Current().Content(CreateSettingsPage([](bool folders_changed) {
			xaml::Window::Current().Content(CreateLibraryPage(folders_changed));
		}));
	};
	actions.open_trophies = [] {
		xaml::Window::Current().Content(CreateTrophiesPage([] { xaml::Window::Current().Content(CreateLibraryPage()); }));
	};
	actions.open_controls = [] {
		xaml::Window::Current().Content(CreateControlsPage([] { xaml::Window::Current().Content(CreateLibraryPage()); }));
	};
}

} // namespace

App::App() {
	RequestedTheme(xaml::ApplicationTheme::Dark);
	// On Xbox, controllers move the focus instead of a mouse cursor.
	RequiresPointerMode(xaml::ApplicationRequiresPointerMode::WhenRequested);
	UnhandledException([](auto const&, xaml::UnhandledExceptionEventArgs const& args) {
		Log("unhandled exception: %ls\n", args.Message().c_str());
	});
}

void App::OnLaunched(activation::LaunchActivatedEventArgs const& args) {
	Show(args.Arguments());
}

void App::OnActivated(activation::IActivatedEventArgs const& args) {
	if (args.Kind() == activation::ActivationKind::Protocol) {
		Show(args.as<activation::ProtocolActivatedEventArgs>().Uri().AbsoluteUri());
	} else if (args.Kind() == activation::ActivationKind::ToastNotification) {
		// A trophy notification selected: its link (TrophyLinkArguments).
		Show(args.as<activation::ToastNotificationActivatedEventArgs>().Argument());
	} else {
		Show(L"");
	}
}

// Arguments left for the next start in LocalState\launch.txt, used once: the Xbox's Device Portal
// starts apps without arguments, so `uwp.ps1 launch` uploads them there first.
static winrt::hstring PendingLaunchArguments() {
	const auto file =
	    std::filesystem::path(winrt::Windows::Storage::ApplicationData::Current().LocalFolder().Path().c_str()) /
	    L"launch.txt";
	auto text = ReadTextFile(file);
	if (!text) {
		return {};
	}
	DeleteFileFromAppW(file.c_str());
	while (!text->empty() && std::isspace(static_cast<unsigned char>(text->back())) != 0) {
		text->pop_back();
	}
	Log("launch arguments from launch.txt\n");
	return winrt::to_hstring(*text);
}

void App::Show(winrt::hstring const& activation_arguments) {
	const auto arguments = activation_arguments.empty() ? PendingLaunchArguments() : activation_arguments;
	Log("activated, arguments: \"%ls\"\n", arguments.c_str());
	StartInput();
	{
		const auto settings = LoadSettings();
		SetControllerAssignment(settings.controller_auto, settings.controller_players, DsuServersInUse(settings));
	}
	if (!m_resources_loaded) {
		Resources().MergedDictionaries().Append(winrt::Microsoft::UI::Xaml::Controls::XamlControlsResources());
		m_resources_loaded = true;
	}
	auto window = xaml::Window::Current();
	// A trophy notification's link opens the trophy: over the game while one runs, else on the trophies page (back to the library).
	const auto trophy_link    = TrophyLinkFromArguments(arguments);
	const auto open_trophies = [](const TrophyLink& link) {
		return CreateTrophiesPage([] { xaml::Window::Current().Content(CreateLibraryPage()); }, link.title_id, link.name);
	};
	if (window.Content() == nullptr) {
		WaitForGameFolders();
		const auto run_request = RunRequestFromArguments(arguments);
		if (run_request) {
			EmulatorHost::Get().SetRestartAttempts(run_request->retry);
		}
		if (trophy_link) {
			window.Content(open_trophies(*trophy_link));
		} else if (auto request = run_request; !request) {
			window.Content(CreateLibraryPage());
		} else if (!request->title_id.empty()) {
			window.Content(CreateTitlePage(request->title_id));
		} else {
			window.Content(CreateGamePage(request->folder));
		}
	} else if (trophy_link) {
		if (g_trophy_over_game) {
			g_trophy_over_game(*trophy_link);
		} else {
			window.Content(open_trophies(*trophy_link));
		}
	}
	// On a PC the window opens 16:9 (the games' picture is); a console is always full screen. The preferred size applies from the next start of the app,
	// the resize to this one.
	namespace view = winrt::Windows::UI::ViewManagement;
	view::ApplicationView::PreferredLaunchWindowingMode(view::ApplicationViewWindowingMode::PreferredLaunchViewSize);
	view::ApplicationView::PreferredLaunchViewSize(winrt::Windows::Foundation::Size {1280.0f, 720.0f});
	window.Activate();
	(void)view::ApplicationView::GetForCurrentView().TryResizeView(winrt::Windows::Foundation::Size {1280.0f, 720.0f});
}

xaml::Markup::IXamlType App::GetXamlType(xaml::Interop::TypeName const& type) {
	return m_winui_types.GetXamlType(type);
}

xaml::Markup::IXamlType App::GetXamlType(winrt::hstring const& full_name) {
	return m_winui_types.GetXamlType(full_name);
}

winrt::com_array<xaml::Markup::XmlnsDefinition> App::GetXmlnsDefinitions() {
	return m_winui_types.GetXmlnsDefinitions();
}

} // namespace Kyty::Uwp
