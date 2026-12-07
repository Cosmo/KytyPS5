#include "settingsPage.h"

#include "controlsPage.h"
#include "controllerSettings.h"
#include "fileAccess.h"
#include "folderPanel.h"
#include "input.h"
#include "overlay.h"
#include "settingTiles.h"
#include "settings.h"
#include "trophiesPage.h"
#include "xboxLook.h"

#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Display.Core.h>
#include <winrt/Windows.Storage.Pickers.h>
#include <winrt/Windows.Storage.h>
#include <winrt/Windows.System.h>
#include <winrt/Windows.UI.Core.h>
#include <winrt/Windows.UI.Xaml.Controls.Primitives.h>
#include <winrt/Windows.UI.Xaml.Controls.h>
#include <winrt/Windows.UI.Xaml.Input.h>
#include <winrt/Windows.UI.Xaml.Markup.h>
#include <winrt/Windows.UI.Xaml.Media.h>
#include <winrt/Windows.UI.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace Kyty::Uwp {

namespace {

// The Xbox's current TV mode as the Your TV tile shows it ("4K · 120 Hz"; HdmiDisplayInformation, on the UI thread).
std::wstring TvModeName() {
	try {
		const auto hdmi = winrt::Windows::Graphics::Display::Core::HdmiDisplayInformation::GetForCurrentView();
		const auto mode = hdmi != nullptr ? hdmi.GetCurrentDisplayMode() : nullptr;
		if (mode != nullptr) {
			const auto   width  = mode.ResolutionWidthInRawPixels();
			const auto   height = mode.ResolutionHeightInRawPixels();
			std::wstring name   = width == 3840 && height == 2160   ? L"4K"
			                      : width == 2560 && height == 1440 ? L"1440p"
			                      : width == 1920 && height == 1080 ? L"1080p"
			                      : width == 1280 && height == 720  ? L"720p"
			                                                        : std::to_wstring(width) + L" \u00D7 " + std::to_wstring(height);
			return name + L" \u00B7 " + std::to_wstring(std::lround(mode.RefreshRate())) + L" Hz";
		}
	} catch (winrt::hresult_error const&) {
	}
	return L"Unknown";
}


namespace xaml = winrt::Windows::UI::Xaml;

struct Resolution {
	uint32_t       width;
	uint32_t       height;
	const wchar_t* name;
};
// The TV resolution the games are told (VideoOutGetOutputStatus): 1080p below 3840 × 2160, 4K from it. A game that doesn't ask always hears 4K, and
// the picture is scaled to the screen either way, so these two are all there is to choose.
constexpr std::array RESOLUTIONS = {
    Resolution {1920, 1080, L"1080p"},
    Resolution {3840, 2160, L"4K"},
};

// By the system's language ID, as the desktop launcher lists them.
constexpr std::array CONSOLE_LANGUAGES = {
    L"Japanese",
    L"English (United States)",
    L"French (France)",
    L"Spanish (Spain)",
    L"German",
    L"Italian",
    L"Dutch",
    L"Portuguese (Portugal)",
    L"Russian",
    L"Korean",
    L"Chinese (Traditional)",
    L"Chinese (Simplified)",
    L"Finnish",
    L"Swedish",
    L"Danish",
    L"Norwegian",
    L"Polish",
    L"Portuguese (Brazil)",
    L"English (United Kingdom)",
    L"Turkish",
    L"Spanish (Latin America)",
    L"Arabic",
    L"French (Canada)",
    L"Czech",
    L"Hungarian",
    L"Greek",
    L"Romanian",
    L"Thai",
    L"Vietnamese",
    L"Indonesian",
    L"Ukrainian",
};

constexpr wchar_t SettingsMarkup[] = LR"xaml(
<Grid xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation"
      xmlns:x="http://schemas.microsoft.com/winfx/2006/xaml"
      Background="{ThemeResource ApplicationPageBackgroundThemeBrush}" Padding="0,40,0,32">
  <Grid.RowDefinitions>
    <RowDefinition Height="Auto" />
    <RowDefinition Height="*" />
    <RowDefinition Height="Auto" />
  </Grid.RowDefinitions>
  <TextBlock x:Name="PageTitle" Text="Settings" Style="{StaticResource PageTitleTextBlockStyle}" Margin="48,0,48,20" />
  <!-- As the Xbox's Settings: the categories on the left (the chosen one in its green), the settings of the chosen one in columns of tiles
       (SettingTile, 219 wide, 36 between columns), and next to them the explanation of the one with the focus. -->
  <Grid x:Name="Main" Grid.Row="1" ColumnSpacing="24">
    <Grid.ColumnDefinitions>
      <ColumnDefinition Width="220" />
      <ColumnDefinition Width="*" />
    </Grid.ColumnDefinitions>
    <Grid>
      <Grid.RowDefinitions>
        <RowDefinition Height="*" />
        <RowDefinition Height="Auto" />
      </Grid.RowDefinitions>
      <ListView x:Name="Categories" SelectionMode="Single" Padding="0">
        <ListView.Resources>
          <SolidColorBrush x:Key="ListViewItemBackgroundSelected" Color="#54A81B" />
          <SolidColorBrush x:Key="ListViewItemBackgroundSelectedPointerOver" Color="#5FB526" />
          <SolidColorBrush x:Key="ListViewItemBackgroundSelectedPressed" Color="#4A9518" />
          <SolidColorBrush x:Key="ListViewItemForegroundSelected" Color="White" />
        </ListView.Resources>
        <ListView.ItemContainerStyle>
          <Style TargetType="ListViewItem">
            <Setter Property="CornerRadius" Value="0" />
            <Setter Property="Padding" Value="48,0,12,0" />
            <Setter Property="MinHeight" Value="34" />
          </Style>
        </ListView.ItemContainerStyle>
        <x:String>Display</x:String>
        <x:String>Overlay</x:String>
        <x:String>Controller</x:String>
        <x:String>System</x:String>
        <x:String>Storage</x:String>
        <x:String>Memory and quality</x:String>
        <x:String>Developer</x:String>
      </ListView>
      <TextBlock Grid.Row="1" Margin="48,12,12,0" Style="{StaticResource CaptionTextBlockStyle}" TextWrapping="Wrap"
                 Foreground="{ThemeResource SystemControlForegroundBaseMediumBrush}"
                 Text="Game settings apply to the next game you start." />
    </Grid>

    <Grid Grid.Column="1" Margin="0,0,36,0">
      <Grid.ColumnDefinitions>
        <ColumnDefinition Width="Auto" />
        <ColumnDefinition Width="*" />
      </Grid.ColumnDefinitions>
      <ScrollViewer x:Name="Panels" VerticalScrollBarVisibility="Hidden" Padding="0,0,0,16">
        <Grid>
          <!-- A category's settings: one column, or two groups with headings where one column would be taller than the screen, as the Xbox
               groups a page's settings in columns. -->
          <StackPanel x:Name="Display" Orientation="Horizontal" Spacing="36">
            <StackPanel x:Name="DisplayGames" Width="219" Spacing="8" />
            <StackPanel x:Name="DisplayPicture" Width="219" Spacing="8" />
          </StackPanel>

          <StackPanel x:Name="Overlay" Orientation="Horizontal" Spacing="18" Visibility="Collapsed">
            <StackPanel x:Name="OverlayGroup" Width="219" Spacing="8" />
            <StackPanel x:Name="OnScreenGroup" Width="219" Spacing="8" />
          </StackPanel>

          <!-- The category's pages as the Xbox shows a category's pages: wide tiles, two in a row; each opens full screen (Detail). -->
          <Grid x:Name="Controller" ColumnSpacing="8" RowSpacing="8" Visibility="Collapsed">
            <Grid.ColumnDefinitions>
              <ColumnDefinition Width="Auto" />
              <ColumnDefinition Width="Auto" />
            </Grid.ColumnDefinitions>
            <Grid.RowDefinitions>
              <RowDefinition Height="Auto" />
              <RowDefinition Height="Auto" />
            </Grid.RowDefinitions>
          </Grid>

          <!-- What the emulated console tells the games. -->
          <StackPanel x:Name="System" Width="219" Spacing="8" Visibility="Collapsed">
            <TextBox x:Name="UserName" Header="User name" MaxLength="16" />
          </StackPanel>

          <!-- Where games are found, and where their data is kept. The headings are as AddHeading makes them. -->
          <StackPanel x:Name="Storage" Width="474" Spacing="12" Visibility="Collapsed">
            <TextBlock Text="Game folders" Style="{StaticResource BodyTextBlockStyle}" Margin="0,0,0,-8" />
            <StackPanel x:Name="Folders" Spacing="8" />
            <!-- A menu where there is more than one way to choose (the Xbox's Development Files), else the picker at once. -->
            <Button x:Name="AddFolder" Content="Add folder" />
            <DropDownButton x:Name="AddFolderMenu" Content="Add folder" Visibility="Collapsed" />
            <TextBlock Text="Data folder" Style="{StaticResource BodyTextBlockStyle}" Margin="0,24,0,-8" />
            <!-- As a game folder's row: the path, its state under it. -->
            <StackPanel>
              <TextBlock x:Name="UserDataPath" TextWrapping="Wrap" />
              <TextBlock x:Name="UserDataStatus" Style="{StaticResource CaptionTextBlockStyle}" TextWrapping="Wrap" IsTextSelectionEnabled="True" />
            </StackPanel>
            <DropDownButton x:Name="ChooseUserData" Content="Choose folder" />
            <!-- Where the games' compiled shaders and pipelines go, as the data folder's row. -->
            <TextBlock Text="Shader cache" Style="{StaticResource BodyTextBlockStyle}" Margin="0,24,0,-8" />
            <StackPanel>
              <TextBlock x:Name="ShaderCachePath" TextWrapping="Wrap" />
              <TextBlock x:Name="ShaderCacheStatus" Style="{StaticResource CaptionTextBlockStyle}" TextWrapping="Wrap" IsTextSelectionEnabled="True" />
            </StackPanel>
            <StackPanel Orientation="Horizontal" Spacing="8">
              <DropDownButton x:Name="ChooseShaderCache" Content="Choose folder" />
              <Button x:Name="RemoveShaders" Content="Delete compiled shaders" />
            </StackPanel>
            <TextBlock x:Name="RemoveShadersStatus" Style="{StaticResource CaptionTextBlockStyle}" TextWrapping="Wrap" Visibility="Collapsed" />
            <!-- Where the logs and frame dumps go, as the data folder's row (shown where a folder can be chosen for them). -->
            <StackPanel x:Name="Logs" Spacing="12" Visibility="Collapsed">
              <TextBlock Text="Logs and dumps" Style="{StaticResource BodyTextBlockStyle}" Margin="0,24,0,-8" />
              <StackPanel>
                <TextBlock x:Name="LogsPath" TextWrapping="Wrap" />
                <TextBlock x:Name="LogsStatus" Style="{StaticResource CaptionTextBlockStyle}" TextWrapping="Wrap" IsTextSelectionEnabled="True" />
              </StackPanel>
              <DropDownButton x:Name="ChooseLogs" Content="Choose folder" />
            </StackPanel>
          </StackPanel>

          <StackPanel x:Name="Memory" Orientation="Horizontal" Spacing="36" Visibility="Collapsed">
            <StackPanel x:Name="MemoryGroup" Width="219" Spacing="8" />
            <StackPanel x:Name="TextureGroup" Width="219" Spacing="8" />
          </StackPanel>

          <StackPanel x:Name="Developer" Orientation="Horizontal" Spacing="36" Visibility="Collapsed">
            <StackPanel x:Name="DiagnosticsGroup" Width="219" Spacing="8" />
            <StackPanel Width="219" Spacing="8">
              <StackPanel x:Name="TestingGroup" Spacing="8" />
              <Button x:Name="ResetTrophies" Content="Reset all trophies" HorizontalAlignment="Stretch" Margin="0,8,0,0" />
              <TextBlock x:Name="ResetTrophiesStatus" Style="{StaticResource CaptionTextBlockStyle}" TextWrapping="Wrap" />
            </StackPanel>
          </StackPanel>
        </Grid>
      </ScrollViewer>
      <!-- The explanation of the setting with the focus, or of the category: a paragraph each for what it does, its effect and a warning. -->
      <StackPanel x:Name="Explanation" Grid.Column="1" Margin="24,0,0,0" MaxWidth="216" HorizontalAlignment="Left" VerticalAlignment="Top"
                  Spacing="12" />
    </Grid>
  </Grid>
  <!-- A category's page, full screen as on the Xbox: the category and the page as the title, the page's columns of tiles (a heading over
       each), and next to them the explanation of the tile with the focus. -->
  <Grid x:Name="Detail" Grid.RowSpan="2" Visibility="Collapsed">
    <Grid.RowDefinitions>
      <RowDefinition Height="Auto" />
      <RowDefinition Height="*" />
    </Grid.RowDefinitions>
    <TextBlock x:Name="DetailTitle" Style="{StaticResource PageTitleTextBlockStyle}" Margin="48,0,48,20" />
    <Grid Grid.Row="1" Margin="48,0,48,0">
      <Grid.ColumnDefinitions>
        <ColumnDefinition Width="Auto" />
        <ColumnDefinition Width="*" />
      </Grid.ColumnDefinitions>
      <ScrollViewer VerticalScrollBarVisibility="Hidden" Padding="0,0,0,16">
        <StackPanel x:Name="DetailColumns" Orientation="Horizontal" Spacing="36" />
      </ScrollViewer>
      <StackPanel x:Name="DetailExplanation" Grid.Column="1" Margin="36,0,0,0" MaxWidth="325" HorizontalAlignment="Left"
                  VerticalAlignment="Top" Spacing="12" />
    </Grid>
  </Grid>
  <Border x:Name="Hints" Grid.Row="2" Style="{StaticResource HintBarStyle}" Margin="48,16,48,0" />
</Grid>)xaml";

// Settings › Controller's pages.
enum class ControllerPage { Players, Servers, Feedback, Motion };

struct SettingsState {
	AppSettings settings = LoadSettings();
	// The open pages (Detail), the shown one last. Empty while the categories show.
	std::vector<ControllerPage> pages;
	// Focus to restore when returning from the Button layout page.
	winrt::weak_ref<xaml::Controls::Control> return_focus;
	winrt::event_token back_token {};
	bool folders_changed = false;
	bool left = false;
	std::function<void(bool)> back;
	// Opened at Players (SettingsStart::Players): open_players shows it once the page is loaded, and B from it leaves the page.
	bool                  players_only = false;
	std::function<void()> open_players;
	winrt::weak_ref<xaml::Controls::StackPanel> folders;
	// Back for the Development Files panel while it shows (ShowDevelopmentFilesPanel); false once it went.
	std::function<bool()> folder_back;
	// Held, not weak: with weak references these lines stayed empty on the Xbox. They have no handlers, so nothing leads from them
	// back to the state.
	xaml::Controls::TextBlock user_data_path {nullptr};
	xaml::Controls::TextBlock user_data_status {nullptr};
	xaml::Controls::TextBlock logs_path {nullptr};
	xaml::Controls::TextBlock logs_status {nullptr};
	xaml::Controls::TextBlock shader_cache_path {nullptr};
	xaml::Controls::TextBlock shader_cache_status {nullptr};
};

void ListFolders(const std::shared_ptr<SettingsState>& state);

// The data folder when none is chosen: the app's own folder, which on the Xbox is on the console's internal drive.
const wchar_t* DefaultDataFolderName() {
	return IsXbox() ? L"Internal storage" : L"Default folder";
}

// A chosen folder the app writes in (the data folder, the logs and dumps folder), and whether it may, as `write_error` tells for the calls
// that write there (with the command that allows it where it may not). Empty: the default folder.
void ShowWritableFolder(xaml::Controls::TextBlock const& path_text, xaml::Controls::TextBlock const& status, std::filesystem::path path,
                        uint32_t (*write_error)(const std::filesystem::path&)) {
	// No empty line under the path when there is nothing to say.
	status.Visibility(path.empty() ? xaml::Visibility::Collapsed : xaml::Visibility::Visible);
	if (path.empty()) {
		path_text.Text(DefaultDataFolderName());
		status.Text(L"");
		return;
	}
	path_text.Text(path.make_preferred().wstring());
	// Windows' "file not found", "path not found" and "device not ready": the folder or its drive is not there, which no access helps.
	constexpr std::array<uint32_t, 3> MISSING = {2, 3, 21};
	const auto                        error   = write_error(path);
	if (error == 0) {
		status.Text(L"Writable");
	} else if (std::find(MISSING.begin(), MISSING.end(), error) != MISSING.end()) {
		status.Text(L"Can't be found. Plug in the drive or choose another folder.");
	} else {
		// Only a PC can give apps access to a folder: on the Xbox, the drive goes to a PC for it, where its letter differs (GrantCommand writes X:).
		status.Text(L"Can't be written. Error code " + std::to_wstring(error) + L".\n" +
		                             (IsXbox() ? L"To allow it, plug the drive into a PC and run this there as administrator, with the drive's letter for X:\n"
		                                       : L"To allow it, run this as administrator:\n") +
		                             GrantCommand(path, true));
	}
}

// Saves, patches and trophies are written with the *FromApp functions (Common::File).
void ShowUserData(const std::shared_ptr<SettingsState>& state) {
	ShowWritableFolder(state->user_data_path, state->user_data_status, state->settings.user_data_path, WriteError);
}

// The compiled shaders, as the user's data, with the *FromApp functions (Common::File).
void ShowShaderCache(const std::shared_ptr<SettingsState>& state) {
	ShowWritableFolder(state->shader_cache_path, state->shader_cache_status, state->settings.shader_cache_path, WriteError);
}

// The logs and the frame dumps with the C library.
void ShowLogs(const std::shared_ptr<SettingsState>& state) {
	ShowWritableFolder(state->logs_path, state->logs_status, state->settings.logs_path, DirectWriteError);
}

// The system's folder picker: `chosen` gets the folder, unless none was chosen.
winrt::fire_and_forget PickFolder(std::function<void(const std::filesystem::path&)> chosen) {
	winrt::Windows::Storage::Pickers::FolderPicker picker;
	picker.FileTypeFilter().Append(L"*");
	const auto folder = co_await picker.PickSingleFolderAsync();
	if (folder == nullptr || folder.Path().empty()) {
		co_return;
	}
	chosen(std::filesystem::path(std::wstring(folder.Path())));
}

void AddGameFolder(const std::shared_ptr<SettingsState>& state, const std::filesystem::path& path) {
	auto& folders = state->settings.game_folders;
	if (std::find(folders.begin(), folders.end(), path) == folders.end()) {
		folders.push_back(path);
		SaveSettings(state->settings);
		state->folders_changed = true;
		ListFolders(state);
	}
}

// The system's folder picker.
winrt::fire_and_forget AddFolder(std::shared_ptr<SettingsState> state) {
	winrt::Windows::Storage::Pickers::FolderPicker picker;
	picker.FileTypeFilter().Append(L"*");
	const auto folder = co_await picker.PickSingleFolderAsync();
	if (folder == nullptr || folder.Path().empty()) {
		co_return;
	}
	AddGameFolder(state, std::filesystem::path(std::wstring(folder.Path())));
}

// A row per game folder: the path, whether the app may read it, and Remove.
void ListFolders(const std::shared_ptr<SettingsState>& state) {
	const auto panel = state->folders.get();
	if (panel == nullptr) {
		return;
	}
	panel.Children().Clear();
	if (state->settings.game_folders.empty()) {
		xaml::Controls::TextBlock none;
		none.Text(L"No folders added.");
		panel.Children().Append(none);
	}
	for (size_t index = 0; index < state->settings.game_folders.size(); index++) {
		auto folder = state->settings.game_folders[index];

		xaml::Controls::TextBlock path;
		path.Text(folder.make_preferred().wstring());
		path.TextWrapping(xaml::TextWrapping::Wrap);
		xaml::Controls::TextBlock status;
		const auto error = ListError(folder);
		status.Text(error == 0 ? winrt::hstring(L"Readable")
		                       : L"Can't be read. Error code " + winrt::to_hstring(error) + L". The library shows how to allow it.");
		status.Style(xaml::Application::Current().Resources().Lookup(winrt::box_value(L"CaptionTextBlockStyle"))
		                 .as<xaml::Style>());
		xaml::Controls::StackPanel text;
		text.Children().Append(path);
		text.Children().Append(status);

		xaml::Controls::Button remove;
		remove.Content(winrt::box_value(L"Remove"));
		remove.VerticalAlignment(xaml::VerticalAlignment::Center);
		remove.Click([state, folder](auto const&, auto const&) {
			auto& folders = state->settings.game_folders;
			folders.erase(std::remove(folders.begin(), folders.end(), folder), folders.end());
			SaveSettings(state->settings);
			state->folders_changed = true;
			ListFolders(state);
		});

		xaml::Controls::Grid row;
		row.ColumnSpacing(16);
		row.ColumnDefinitions().Append(xaml::Controls::ColumnDefinition());
		xaml::Controls::ColumnDefinition button_column;
		button_column.Width(xaml::GridLengthHelper::Auto());
		row.ColumnDefinitions().Append(button_column);
		row.Children().Append(text);
		row.Children().Append(remove);
		xaml::Controls::Grid::SetColumn(remove, 1);
		panel.Children().Append(row);
	}
}

// 0% to 100% in steps of 10: the controller's vibration and speaker volume.
std::vector<std::wstring> Percentages() {
	std::vector<std::wstring> names;
	for (int percent = 0; percent <= 100; percent += 10) {
		names.push_back(std::to_wstring(percent) + L"%");
	}
	return names;
}

} // namespace

xaml::UIElement CreateSettingsPage(std::function<void(bool folders_changed)> back, SettingsStart start) {
	auto page           = xaml::Markup::XamlReader::Load(SettingsMarkup).as<xaml::Controls::Grid>();
	auto state          = std::make_shared<SettingsState>();
	state->back         = std::move(back);
	state->players_only = start == SettingsStart::Players;
	state->folders  = winrt::make_weak(page.FindName(L"Folders").as<xaml::Controls::StackPanel>());
	auto& settings  = state->settings;
	const auto save = [state] { SaveSettings(state->settings); };

	SetHints(page.FindName(L"Hints").as<xaml::Controls::Border>(), {{XboxButton::A, L"Select"}, {XboxButton::B, L"Back"}});
	const auto panel       = [&page](const wchar_t* name) { return page.FindName(name).as<xaml::Controls::Panel>(); };
	const auto explanation = page.FindName(L"Explanation").as<xaml::Controls::StackPanel>();

	// Display: the TV, what games see, then upscaling and frame rate (two columns, as the Xbox's Settings group a page's tiles).
	const auto games   = panel(L"DisplayGames");
	const auto picture = panel(L"DisplayPicture");
	// A heading under other tiles keeps a gap above it.
	const auto heading = [](xaml::Controls::Panel const& column, const wchar_t* text) {
		const bool below = column.Children().Size() > 0;
		AddHeading(column, text);
		if (below) {
			auto added = column.Children().GetAt(column.Children().Size() - 1).as<xaml::FrameworkElement>();
			added.Margin(xaml::ThicknessHelper::FromLengths(0, 16, 0, 4));
		}
	};
	if (IsXbox()) {
		heading(games, L"Your TV");
		AddAction(
		    games, explanation, TvModeName().c_str(), L"Set in Xbox settings", [] {},
		    {L"This is the mode your console sends to your TV. To change it, go to Settings \u203A General \u203A TV & display options."});
	}
	heading(games, L"What games see");
	{
		std::vector<std::wstring> names;
		for (const auto& resolution: RESOLUTIONS) {
			names.emplace_back(resolution.name);
		}
		// Older sizes from the settings file (1280 x 720, 2560 x 1440) are told as 1080p, and show as it.
		const size_t selected = settings.screen_width >= 3840 && settings.screen_height >= 2160 ? 1 : 0;
		AddChoice(
		    games, explanation, L"PS5 resolution", std::move(names), selected,
		    [state, save](size_t index) {
			    state->settings.screen_width  = RESOLUTIONS[index].width;
			    state->settings.screen_height = RESOLUTIONS[index].height;
			    save();
		    },
		    {IsXbox() ? L"Some games choose how sharp to render based on this. 4K looks sharper but can lower the frame rate. Your TV's mode doesn't change."
		              : L"Some games choose how sharp to render based on this. 4K looks sharper but can lower the frame rate. Your display's mode doesn't "
		                L"change."});
	}
	{
		// The settings page's rates; another one from the settings file stays a choice of its own.
		std::vector<uint32_t> rates {30, 60, 120};
		const auto            current = std::clamp<uint32_t>(settings.vblank_frequency, 30, 360);
		if (std::find(rates.begin(), rates.end(), current) == rates.end()) {
			rates.insert(std::upper_bound(rates.begin(), rates.end(), current), current);
		}
		std::vector<std::wstring> names;
		for (const auto rate: rates) {
			names.push_back(std::to_wstring(rate) + L" Hz");
		}
		AddChoice(
		    games, explanation, L"PS5 refresh rate", std::move(names), static_cast<size_t>(std::find(rates.begin(), rates.end(), current) - rates.begin()),
		    [state, save, rates](size_t index) {
			    state->settings.vblank_frequency = rates[index];
			    save();
		    },
		    IsXbox() ? Paragraphs {L"The refresh rate the console reports to games. Most games are made for 60 Hz.",
		                           L"At 120 Hz, games with a 120 Hz mode switch to it, but the Xbox in Dev Mode shows at most 60 pictures a second, whatever your "
		                           L"TV is set to."}
		             : Paragraphs {L"The refresh rate the console reports to games. Most games are designed for 60 Hz.",
		                           L"At 120 Hz, games that offer a 120 Hz mode can run at up to 120 frames per second on a display that supports 120 Hz.",
		                           L"A lower rate limits games to that frame rate."});
	}
	AddSwitch(
	    games, explanation, L"PS5 Pro mode", settings.pro_mode,
	    [state, save](bool on) {
		    state->settings.pro_mode = on;
		    save();
	    },
	    {L"Games that support PS5 Pro use their Pro graphics settings. This is experimental, and some games may run out of memory sooner."});
	heading(picture, L"Upscaling");
	if (IsXbox()) {
		std::vector<std::wstring> names {L"Match TV", L"1080p"};
		AddChoice(
		    picture, explanation, L"Output resolution", std::move(names), settings.output_resolution == "1080p" ? 1 : 0,
		    [state, save](size_t index) {
			    state->settings.output_resolution = index == 1 ? "1080p" : "Match TV";
			    save();
		    },
		    {L"Match TV keeps 4K games sharp on a 4K TV. 1080p uses less memory, and your console scales the picture up to your TV."});
	}
#ifdef KYTY_HAS_FSR
	{
		// Upstream's --pssr-upscaler. DLSS is NVIDIA's and Vulkan's, so the Xbox has Linear and FSR (built in).
		std::vector<std::wstring> names {L"Linear", L"FSR"};
		AddChoice(
		    picture, explanation, L"PSSR upscaler", std::move(names), settings.pssr_upscaler == "FSR" ? 1 : 0,
		    [state, save](size_t index) {
			    state->settings.pssr_upscaler = index == 1 ? "FSR" : "Linear";
			    save();
		    },
		    {L"Some PS5 Pro games upscale their picture with PSSR, Sony's upscaler. FSR emulates PSSR with AMD's upscaler and gives a sharper picture. "
		     L"Linear is a plain scale."});
	}
#endif
	{
		const std::vector<std::string> values {"Off", "Low", "Medium", "High"};
		std::vector<std::wstring>      names {L"Off", L"Sharpness low", L"Sharpness medium", L"Sharpness high"};
		const auto                     found = std::find(values.begin(), values.end(), settings.fsr1_upscaling);
		AddChoice(
		    picture, explanation, L"FSR 1", std::move(names), found != values.end() ? static_cast<size_t>(found - values.begin()) : 0,
		    [state, save, values](size_t index) {
			    state->settings.fsr1_upscaling = values[index < values.size() ? index : 0];
			    save();
		    },
		    {L"Sharpens and upscales games that render below the output resolution. This is experimental and doesn't work with HDR."});
	}
#ifdef KYTY_HAS_FSR
	constexpr bool frame_generation = true;
#else
	constexpr bool frame_generation = false;
#endif
	if (!IsXbox() || frame_generation) {
		heading(picture, L"Frame rate");
	}
	// V-Sync is the PC's: on the Xbox the games' clock keeps the TV's pace (EmulatorHost::Start), and frames are shown as soon as they're ready.
	if (!IsXbox()) {
		AddSwitch(
		    picture, explanation, L"V-Sync", settings.vsync,
		    [state, save](bool on) {
			    state->settings.vsync = on;
			    save();
		    },
		    {L"Syncs each frame to the display's refresh for smooth, even motion, at the cost of slightly higher input latency.",
		     L"When off, frames are shown as soon as they're ready, with lower latency."});
	}
#ifdef KYTY_HAS_FSR
	AddSwitch(
	    picture, explanation, L"FSR frame generation", settings.fsr_frame_generation,
	    [state, save](bool on) {
		    state->settings.fsr_frame_generation = on;
		    save();
	    },
	    {L"Adds a generated frame between game frames for smoother motion. Works only with PS5 Pro games that use PSSR and run at half your refresh "
	     L"rate, like 30 fps at 60 Hz. This is experimental."});
#endif
	// Overlay: the same tiles as in the game menu's Overlay, in two groups.
	AddHeading(panel(L"OverlayGroup"), L"Overlay");
	AddHeading(panel(L"OnScreenGroup"), L"Also on screen");
	AddOverlaySettings(panel(L"OverlayGroup"), panel(L"OnScreenGroup"), explanation, std::shared_ptr<AppSettings>(state, &state->settings), save);

	// Controller: its pages as entries. Players and DSU servers are the same as in the game menu's Controllers.
	auto       main_view    = page.FindName(L"Main").as<xaml::UIElement>();
	auto       page_title   = page.FindName(L"PageTitle").as<xaml::UIElement>();
	auto       detail       = page.FindName(L"Detail").as<xaml::UIElement>();
	auto       detail_title = page.FindName(L"DetailTitle").as<xaml::Controls::TextBlock>();
	auto       columns      = page.FindName(L"DetailColumns").as<xaml::Controls::StackPanel>();
	auto       detail_text  = page.FindName(L"DetailExplanation").as<xaml::Controls::StackPanel>();
	const auto hints        = page.FindName(L"Hints").as<xaml::Controls::Border>();
	// Shows a page; set below, as the pages open each other.
	auto show_page = std::make_shared<std::function<void(ControllerPage)>>();
	const auto open_page = [state, weak_show = std::weak_ptr(show_page)](ControllerPage which) {
		if (const auto show = weak_show.lock()) {
			state->pages.push_back(which);
			(*show)(which);
		}
	};
	state->open_players = [open_page] { open_page(ControllerPage::Players); };
	const auto entries = panel(L"Controller");
	// The entries have no text, as the Xbox's: their names say where they go (the focus on one clears the text column).
	const auto add_entry = [&entries, &explanation](xaml::Controls::Button const& entry) {
		Explain(entry, explanation, {});
		entries.Children().Append(entry);
	};
	// In Segoe MDL2 Assets: People, Wifi (as the DSU controllers' symbol in the lists), Volume, Game.
	constexpr wchar_t PEOPLE_SYMBOL[] = {0xE716, 0};
	constexpr wchar_t WIFI_SYMBOL[]   = {0xE701, 0};
	constexpr wchar_t VOLUME_SYMBOL[] = {0xE767, 0};
	constexpr wchar_t GAME_SYMBOL[]   = {0xE7FC, 0};
	constexpr wchar_t ROTATE_SYMBOL[] = {0xE7AD, 0};
	const auto        players_entry   = MakeEntry(PEOPLE_SYMBOL, L"Players", [open_page] { open_page(ControllerPage::Players); });
	const auto        servers_entry   = MakeEntry(WIFI_SYMBOL, L"Remote Controllers", [open_page] { open_page(ControllerPage::Servers); });
	const auto        feedback_entry  = MakeEntry(VOLUME_SYMBOL, L"Feedback and audio", [open_page] { open_page(ControllerPage::Feedback); });
	const auto        motion_entry    = MakeEntry(ROTATE_SYMBOL, L"Motion sensors", [open_page] { open_page(ControllerPage::Motion); });
	// The controls page, and back here with the focus on its entry.
	auto layout_entry = MakeEntry(GAME_SYMBOL, L"Button layout", [] {});
	layout_entry.Click([state, weak_page = winrt::make_weak(page)](winrt::Windows::Foundation::IInspectable const& sender, auto const&) {
		auto shown = weak_page.get();
		if (shown == nullptr) {
			return;
		}
		state->return_focus = winrt::make_weak(sender.as<xaml::Controls::Control>());
		xaml::Window::Current().Content(CreateControlsPage([shown] { xaml::Window::Current().Content(shown); }, L"Controller"));
	});
	for (const auto& entry: {players_entry, servers_entry, feedback_entry, motion_entry, layout_entry}) {
		add_entry(entry);
	}
	// Remote Controllers (the DSU servers) shows only with Developer › Remote Controllers on; the others close up, two in a row.
	const auto place_entries = [players_entry, servers_entry, feedback_entry, motion_entry, layout_entry](bool dsu) {
		servers_entry.Visibility(dsu ? xaml::Visibility::Visible : xaml::Visibility::Collapsed);
		std::vector<xaml::Controls::Button> shown = {players_entry};
		if (dsu) {
			shown.push_back(servers_entry);
		}
		shown.push_back(feedback_entry);
		shown.push_back(motion_entry);
		shown.push_back(layout_entry);
		for (size_t index = 0; index < shown.size(); index++) {
			xaml::Controls::Grid::SetRow(shown[index], static_cast<int>(index / 2));
			xaml::Controls::Grid::SetColumn(shown[index], static_cast<int>(index % 2));
		}
	};
	place_entries(settings.dsu_enabled);

	*show_page = [state, save, main_view, page_title, detail, detail_title, columns, detail_text, hints, open_page](ControllerPage which) {
		columns.Children().Clear();
		detail_text.Children().Clear();
		SetHints(hints, {{XboxButton::A, L"Select"}, {XboxButton::B, L"Back"}});
		main_view.Visibility(xaml::Visibility::Collapsed);
		page_title.Visibility(xaml::Visibility::Collapsed);
		detail.Visibility(xaml::Visibility::Visible);
		SetPageTitle(detail_title, L"Controller",
		             which == ControllerPage::Players   ? L"Players"
		             : which == ControllerPage::Servers ? L"Remote Controllers"
		             : which == ControllerPage::Motion  ? L"Motion sensors"
		                                                : L"Feedback and audio");

		const auto settings = std::shared_ptr<AppSettings>(state, &state->settings);
		if (which == ControllerPage::Players) {
			AddPlayersColumns(columns, detail_text, hints, settings, save, [open_page] { open_page(ControllerPage::Servers); });
		} else if (which == ControllerPage::Servers) {
			AddServerColumns(columns, settings, save);
		} else if (which == ControllerPage::Motion) {
			const auto stick = AddColumn(columns, L"Right stick");
			AddChoice(
			    stick, detail_text, L"Right stick up", std::vector<std::wstring> {L"Tips back", L"Tips forward"},
			    state->settings.motion_stick_up_forward ? 1 : 0,
			    [state, save](size_t index) {
				    state->settings.motion_stick_up_forward = index == 1;
				    save();
			    },
			    {L"With View held, the right stick moves the motion sensors, as if you tilted a DualSense.",
			     L"Back suits games that aim up when you tilt the controller toward you. Forward suits games you steer by tipping it, such "
			     L"as rolling a ball. Applies when a game starts."});
		} else {
			const auto vibration = AddColumn(columns, L"Vibration");
			const auto audio     = AddColumn(columns, L"Speaker and microphone");
			AddChoice(
			    vibration, detail_text, L"Vibration intensity", Percentages(), std::min<size_t>((state->settings.controller_vibration + 5) / 10, 10),
			    [state, save](size_t index) {
				    state->settings.controller_vibration = static_cast<uint32_t>(index * 10);
				    save();
			    },
			    {L"Sets how strongly the controller vibrates, including haptic feedback played as rumble.",
			     L"At 0%, the controller doesn't vibrate. Impulse Triggers aren't affected."});
			AddSwitch(
			    vibration, detail_text, L"Haptics as gentle rumble", state->settings.haptic_rumble,
			    [state, save](bool on) {
				    state->settings.haptic_rumble = on;
				    save();
			    },
			    {L"Plays the DualSense's haptic feedback as gentle rumble.",
			     L"Short effects, such as footsteps or impacts, give a soft bump. Continuous effects, such as rain or an engine, bump only when they "
			     L"start.",
			     L"Game audio isn't affected."});
			AddSwitch(
			    vibration, detail_text, L"Impulse Triggers", state->settings.impulse_triggers,
			    [state, save](bool on) {
				    state->settings.impulse_triggers = on;
				    save();
			    },
			    {L"Plays the DualSense's adaptive trigger effects as vibration in the Xbox controller's triggers.",
			     L"A trigger that would resist or vibrate rumbles softly while you press it. A trigger that would give way rumbles once.",
			     L"Pressed all the way down, a trigger stops vibrating."});
			AddSwitch(
			    audio, detail_text, L"Speaker on the headset", state->settings.headset_speaker,
			    [state, save](bool on) {
				    state->settings.headset_speaker = on;
				    save();
			    },
			    // The Xbox doesn't report a controller's headset (input.h): there it is always the chat headset.
			    {IsXbox() ? L"Plays sound meant for player 1's DualSense speaker on your chat headset, such as one plugged into the controller."
			              : L"Plays sound meant for player 1's DualSense speaker on a headset plugged into player 1's controller, or else on your "
			                L"Windows communications device.",
			     L"Without a headset, it plays with the rest of the game audio."});
			AddChoice(
			    audio, detail_text, L"Speaker volume", Percentages(), std::min<size_t>((state->settings.controller_speaker_volume + 5) / 10, 10),
			    [state, save](size_t index) {
				    state->settings.controller_speaker_volume = static_cast<uint32_t>(index * 10);
				    save();
			    },
			    {L"Sets the volume of sound meant for the DualSense speaker.", L"At 50%, it plays at the game's own volume. 100% is 6 dB louder."});
			AddSwitch(
			    audio, detail_text, L"Headset microphone", state->settings.headset_mic,
			    [state, save](bool on) {
				    state->settings.headset_mic = on;
				    save();
				    if (on) {
					    RequestMicrophoneAccess();
				    }
			    },
			    {IsXbox() ? L"Lets games use your chat headset's microphone as player 1's DualSense microphone, for example to blow into."
			              : L"Lets games use the microphone of a headset plugged into player 1's controller, or else your Windows communications "
			                L"microphone, as player 1's DualSense microphone.",
			     L"When this is off, games don't find a microphone.",
			     IsXbox() ? L"The first time, you're asked to allow KytyPS5 to use your microphone. If you decline, you can allow it later in the "
			                L"privacy settings."
			              : L"The first time, you're asked to allow KytyPS5 to use your microphone. If you decline, you can allow it later in "
			                L"Windows privacy settings."});
		}
		columns.UpdateLayout();
		FocusFirst(columns);
	};
	// Back from a page: to the page under it (the focus on the tile that opened this one), or to the categories' entries.
	const auto close_page = [state, show_page, main_view, page_title, detail, columns, detail_text, players_entry, servers_entry, feedback_entry,
	                         motion_entry] {
		const auto closed = state->pages.back();
		state->pages.pop_back();
		if (!state->pages.empty()) {
			(*show_page)(state->pages.back());
			FocusFirst(columns, L"servers");
			return;
		}
		if (state->players_only) {
			if (!state->left) {
				state->left = true;
				state->back(state->folders_changed);
			}
			return;
		}
		columns.Children().Clear();
		detail_text.Children().Clear();
		detail.Visibility(xaml::Visibility::Collapsed);
		main_view.Visibility(xaml::Visibility::Visible);
		page_title.Visibility(xaml::Visibility::Visible);
		main_view.UpdateLayout();
		(closed == ControllerPage::Players   ? players_entry
		 : closed == ControllerPage::Servers ? servers_entry
		 : closed == ControllerPage::Motion  ? motion_entry
		                                     : feedback_entry)
		    .Focus(xaml::FocusState::Keyboard);
	};

	auto user_name = page.FindName(L"UserName").as<xaml::Controls::TextBox>();
	user_name.Text(winrt::to_hstring(settings.user_name));
	// The games take up to 16 bytes of UTF-8 (a longer or empty name keeps the default, Kyty): the box takes no more, so that letters outside
	// ASCII, which take 2 to 4 bytes, can't make the name silently fall back.
	user_name.BeforeTextChanging([](auto const&, xaml::Controls::TextBoxBeforeTextChangingEventArgs const& args) {
		if (winrt::to_string(args.NewText()).size() > 16) {
			args.Cancel(true);
		}
	});
	user_name.TextChanged([state, save](winrt::Windows::Foundation::IInspectable const& sender, auto const&) {
		state->settings.user_name = winrt::to_string(sender.as<xaml::Controls::TextBox>().Text());
		save();
	});
	Explain(user_name, explanation,
	        {L"The name the games show for player 1.", L"Players 2 to 4 are called Player 2, Player 3 and Player 4.",
	         L"It fits 16 letters. Accented and non-Latin letters take more room. An empty name shows as Kyty."});

	{
		std::vector<std::wstring> languages(CONSOLE_LANGUAGES.begin(), CONSOLE_LANGUAGES.end());
		AddChoice(
		    panel(L"System"), explanation, L"Console language", std::move(languages),
		    std::min<size_t>(settings.console_language, CONSOLE_LANGUAGES.size() - 1),
		    [state, save](size_t index) {
			    state->settings.console_language = static_cast<uint32_t>(index);
			    save();
		    },
		    {L"The system language the games use for text and speech, where a game offers it.", L"Trophy names follow it too."});
	}
	AddChoice(
	    panel(L"System"), explanation, L"Audio output", {L"TV", L"AV amplifier", L"Sound bar", L"Headphones"},
	    std::min<size_t>(settings.audio_output, 3),
	    [state, save](size_t index) {
		    state->settings.audio_output = static_cast<uint32_t>(index);
		    save();
	    },
	    {L"The audio device the games see: a TV, an AV amplifier (7.1), a sound bar (5.1) or headphones."});
	AddSwitch(
	    panel(L"System"), explanation, L"3D audio", settings.audio_3d,
	    [state, save](bool on) {
		    state->settings.audio_3d = on;
		    save();
	    },
	    {L"Lets games that support PS5 3D audio place sounds around you.",
	     L"With Headphones as the audio output it uses headphone surround (HRTF)."});
	AddSwitch(
	    panel(L"System"), explanation, L"Skip intro logos", settings.skip_intro_logos,
	    [state, save](bool on) {
		    state->settings.skip_intro_logos = on;
		    save();
	    },
	    {L"Skips the logo videos that play when a game starts, in games that support it.", L"Other games play their intro logos as usual."});
	AddSwitch(
	    panel(L"System"), explanation, L"Home screen music", settings.home_screen_music,
	    [state, save](bool on) {
		    state->settings.home_screen_music = on;
		    save();
	    },
	    {L"Plays a game's music in the library while its cover has the focus, in games that have it."});
	AddSwitch(
	    panel(L"System"), explanation, L"Check for updates", settings.check_for_updates,
	    [state, save](bool on) {
		    state->settings.check_for_updates = on;
		    save();
	    },
	    {L"When the app starts, it checks GitHub for a newer version and shows it in the library."});
	AddSwitch(
	    panel(L"System"), explanation, L"Trophy notifications", settings.trophy_notifications,
	    [state, save](bool on) {
		    state->settings.trophy_notifications = on;
		    save();
	    },
	    {L"Shows a notification when you earn a trophy.", L"When off, trophies are still earned and kept."});
	AddSwitch(
	    panel(L"System"), explanation, L"Network connection", settings.network_connected,
	    [state, save](bool on) {
		    state->settings.network_connected = on;
		    save();
	    },
	    {IsXbox() ? L"Lets games use the console's local network connection." : L"Lets games use your computer's local network connection.",
	     L"When off, games are told that there is no network."});
	AddSwitch(
	    panel(L"System"), explanation, L"Emulate PSN sign-in", settings.emulate_psn,
	    [state, save](bool on) {
		    state->settings.emulate_psn = on;
		    save();
	    },
	    {L"Tells games that you are signed in to PSN, for games that need it."});
	AddSwitch(
	    panel(L"System"), explanation, L"Close game dialogs by themselves", settings.dialog_auto_close,
	    [state, save](bool on) {
		    state->settings.dialog_auto_close = on;
		    save();
	    },
	    {L"A message a game shows, such as an error or the PSN sign-in, presses its button by itself after 5 seconds."});

	// Memory and quality. Game memory paging: Automatic is "not set" (on where the app's memory limit is small), the others are the cap in MB.
	const auto memory   = panel(L"MemoryGroup");
	const auto textures = panel(L"TextureGroup");
	AddHeading(memory, L"Memory");
	AddHeading(textures, L"Textures");
	{
		std::vector<std::pair<uint32_t, std::wstring>> choices = {{0xFFFFFFFFu, L"Automatic"},         {0, L"Off: all game memory stays in RAM"},
		                                                          {1500, L"Up to 1500 MB in RAM"},  {2000, L"Up to 2000 MB in RAM"},
		                                                          {3000, L"Up to 3000 MB in RAM"},  {4000, L"Up to 4000 MB in RAM"},
		                                                          {5120, L"Up to 5120 MB in RAM"}};
		if (std::none_of(choices.begin(), choices.end(), [&](const auto& choice) { return choice.first == settings.guest_ram_budget_mb; })) {
			choices.emplace_back(settings.guest_ram_budget_mb, L"Up to " + std::to_wstring(settings.guest_ram_budget_mb) + L" MB in RAM, from the settings file");
		}
		std::vector<std::wstring> names;
		size_t                    selected = choices.size();
		for (size_t index = 0; index < choices.size(); index++) {
			names.push_back(choices[index].second);
			if (choices[index].first == settings.guest_ram_budget_mb) {
				selected = index;
			}
		}
		AddChoice(
		    memory, explanation, L"Game memory paging", std::move(names), selected,
		    [state, choices, save](size_t index) {
			    state->settings.guest_ram_budget_mb = choices[index].first;
			    save();
		    },
		    {L"When game memory goes over its limit, the parts the game has not used lately move to the swap file. They load back when the game "
		     L"needs them.",
		     IsXbox() ? L"Automatic turns it on, with a limit that fits the console's memory. The MB choices set the limit for the game's memory. It "
		                L"is lower while the GPU needs the room."
		              : L"Automatic turns this on when the app may use 8 GB or less, as on the Xbox. The MB choices set the limit for the game's memory. "
		                L"It is lower while the GPU needs the room.",
		     L"Off can crash games that need more memory than there is."});
	}
	AddChoice(
	    textures, explanation, L"Texture detail", {L"Full", L"Half resolution", L"Quarter resolution", L"Eighth resolution", L"Sixteenth resolution"},
	    std::min<uint32_t>(settings.texture_mip_skip, 4),
	    [state, save](size_t index) {
		    state->settings.texture_mip_skip = static_cast<uint32_t>(index);
		    save();
	    },
	    {L"Big compressed textures with mipmaps load at a lower resolution to save GPU memory.",
	     L"Surfaces seen up close look blurrier. Distant surfaces look the same."});
	{
		constexpr std::array<uint32_t, 5> TEXTURE_SIZES = {256, 512, 1024, 2048, 4096};
		std::vector<std::wstring>         names;
		size_t                            selected = 3;
		for (size_t index = 0; index < TEXTURE_SIZES.size(); index++) {
			names.push_back(std::to_wstring(TEXTURE_SIZES[index]) + L" px");
			if (TEXTURE_SIZES[index] == settings.texture_mip_skip_min_size) {
				selected = index;
			}
		}
		AddChoice(
		    textures, explanation, L"Textures count as big from", std::move(names), selected,
		    [state, TEXTURE_SIZES, save](size_t index) {
			    state->settings.texture_mip_skip_min_size = TEXTURE_SIZES[index];
			    save();
		    },
		    {L"Only textures at least this large get a lower resolution. The size is the longer side, in pixels.",
		     L"Smaller textures keep their full resolution."});
	}
	AddSwitch(
	    textures, explanation, L"Shrink uncompressed textures too", settings.texture_mip_skip_uncompressed,
	    [state, save](bool on) {
		    state->settings.texture_mip_skip_uncompressed = on;
		    save();
	    },
	    {L"Uncompressed textures with mipmaps get a lower resolution as well.", L"Saves more memory, but some text and menu images can become blurry."});
	AddChoice(
	    textures, explanation, L"Texture sharpness", {L"Full", L"One level softer", L"Two levels softer", L"Three levels softer", L"Four levels softer"},
	    std::min<uint32_t>(settings.texture_lod_bias, 4),
	    [state, save](size_t index) {
		    state->settings.texture_lod_bias = static_cast<uint32_t>(index);
		    save();
	    },
	    {L"Textures are drawn from their smaller versions. This saves no memory.", L"Can be a little faster when the GPU is the limit, but blurrier."});
	AddSwitch(
	    textures, explanation, L"Anisotropic filtering", settings.anisotropic_filtering,
	    [state, save](bool on) {
		    state->settings.anisotropic_filtering = on;
		    save();
	    },
	    {L"Keeps textures sharp on surfaces seen at an angle, where the game asks for it.", L"Off uses plain filtering instead. It can be a little faster."});
	AddSwitch(
	    textures, explanation, L"Accurate texture synchronization", settings.accurate_texture_sync,
	    [state, save](bool on) {
		    state->settings.accurate_texture_sync = on;
		    save();
	    },
	    {L"Can fix missing textures and incorrect transparency in some games.", L"May reduce performance."});
	AddSwitch(
	    textures, explanation, L"Read back linear images", settings.readback_linear_images,
	    [state, save](bool on) {
		    state->settings.readback_linear_images = on;
		    save();
	    },
	    {L"Copies the images the GPU writes without tiling back to the game's memory after each submission, for games that read them.",
	     L"Makes games slower."});
	AddSwitch(
	    textures, explanation, L"Read back small tiled images", settings.readback_tiled_images,
	    [state, save](bool on) {
		    state->settings.readback_tiled_images = on;
		    save();
	    },
	    {L"Copies small images the GPU writes in tiled layout back to the game's memory after each submission. Some games read GPU results "
	     L"from them, for example for water physics.",
	     L"Can make games slower."});
	AddSwitch(
	    textures, explanation, L"Read back storage images", settings.readback_storage_images,
	    [state, save](bool on) {
		    state->settings.readback_storage_images = on;
		    save();
	    },
	    {L"Copies images that shaders write back to the game's memory when the game asks the GPU for its results. The images of the two "
	     L"switches above are copied then too.",
	     L"Can make games slower."});
	AddSwitch(
	    textures, explanation, L"Mip statistics", settings.lod_stats,
	    [state, save](bool on) {
		    state->settings.lod_stats = on;
		    save();
	    },
	    {L"Reports the textures a game binds in the GPU's mip statistics, which games can read."});
	{
		std::vector<std::pair<uint32_t, std::wstring>> choices = {{0, L"Off"}, {128, L"128 MB"}, {256, L"256 MB"}, {512, L"512 MB"}, {768, L"768 MB"}, {1024, L"1024 MB"}};
		if (std::none_of(choices.begin(), choices.end(), [&](const auto& choice) { return choice.first == settings.swap_pool_mb; })) {
			choices.emplace_back(settings.swap_pool_mb, std::to_wstring(settings.swap_pool_mb) + L" MB, from the settings file");
		}
		std::vector<std::wstring> names;
		size_t                    selected = choices.size();
		for (size_t index = 0; index < choices.size(); index++) {
			names.push_back(choices[index].second);
			if (choices[index].first == settings.swap_pool_mb) {
				selected = index;
			}
		}
		AddChoice(
		    memory, explanation, L"Compressed swap pool", std::move(names), selected,
		    [state, choices, save](size_t index) {
			    state->settings.swap_pool_mb = choices[index].first;
			    save();
		    },
		    {L"Keeps recently swapped game memory compressed in RAM, so it comes back faster than from the swap file.",
		     L"A bigger pool holds more, but leaves the game less RAM. Takes effect the next time a game starts."});
	}
	AddSwitch(
	    memory, explanation, L"Compact GPU memory allocation", settings.gpu_memory_savings,
	    [state, save](bool on) {
		    state->settings.gpu_memory_savings = on;
		    save();
	    },
	    {L"Uses smaller blocks of GPU memory and makes some buffers only when they are needed.",
	     L"Saved about 300 MB in a test, with no visible difference.",
	     IsXbox() ? L"Off can crash games when memory runs out." : L"Off can crash games on the Xbox when memory runs out."});

	// Storage: game folders, and the data folder. Where the Xbox's Development Files can be read (the system's folder picker doesn't show it),
	// Add folder opens a menu: the picker (File Explorer, as the Xbox shows it) or a panel with Development Files' folders. Choose folder always
	// does, as it also goes back to the default folder.
	ListFolders(state);
	const bool development_files = IsXbox() && DevelopmentFilesReadable();
	// Saves need writing, which the Xbox may not allow there.
	const bool development_files_writable = development_files && DevelopmentFilesWritable();
	const auto picker_name       = IsXbox() ? L"File Explorer" : L"Browse";
	const auto menu = [](std::vector<std::pair<std::wstring, std::function<void()>>> items) {
		xaml::Controls::MenuFlyout flyout;
		flyout.Placement(xaml::Controls::Primitives::FlyoutPlacementMode::BottomEdgeAlignedLeft);
		for (auto& [text, chosen]: items) {
			xaml::Controls::MenuFlyoutItem item;
			item.Text(text);
			item.Click([chosen = std::move(chosen)](auto const&, auto const&) { chosen(); });
			flyout.Items().Append(item);
		}
		return flyout;
	};
	// The Development Files panel over the page; the focus returns to `button` when it goes.
	const auto show_panel = [state, weak_page = winrt::make_weak(page)](winrt::weak_ref<xaml::Controls::Control> const& button, std::wstring caption,
	                                                                    bool count_games, std::function<void(const std::filesystem::path&)> chosen) {
		const auto shown = weak_page.get();
		if (shown == nullptr) {
			return;
		}
		state->folder_back = ShowDevelopmentFilesPanel(shown, {std::move(caption), count_games, std::move(chosen), [button] {
			                                                       if (const auto control = button.get()) {
				                                                       control.Focus(xaml::FocusState::Keyboard);
			                                                       }
		                                                       }});
	};

	auto add_folder      = page.FindName(L"AddFolder").as<xaml::Controls::Button>();
	auto add_folder_menu = page.FindName(L"AddFolderMenu").as<xaml::Controls::DropDownButton>();
	add_folder.Click([state](auto const&, auto const&) { AddFolder(state); });
	if (development_files) {
		add_folder.Visibility(xaml::Visibility::Collapsed);
		add_folder_menu.Visibility(xaml::Visibility::Visible);
		const auto button = winrt::make_weak(add_folder_menu.as<xaml::Controls::Control>());
		add_folder_menu.Flyout(menu({{picker_name, [state] { AddFolder(state); }},
		                             {L"Development Files", [show_panel, state, button] {
			                              show_panel(button, L"Add folder", true, [state](const std::filesystem::path& folder) { AddGameFolder(state, folder); });
		                              }}}));
	}
	Paragraphs game_folders_help = {
	    L"KytyPS5 looks for games in its own Games folder and in the folders listed here, two folder levels deep.",
	    L"A game is a folder with eboot.bin, or a .zar archive with eboot.bin at its root.",
	    L"Each folder must allow apps to read it. If one does not, the library shows how to allow it."};
	if (development_files) {
		game_folders_help.emplace_back(L"Development Files is the folder the Device Portal's File explorer copies files into.");
	}
	Explain(add_folder, explanation, game_folders_help);
	Explain(add_folder_menu, explanation, game_folders_help);

	state->user_data_path   = page.FindName(L"UserDataPath").as<xaml::Controls::TextBlock>();
	state->user_data_status = page.FindName(L"UserDataStatus").as<xaml::Controls::TextBlock>();
	ShowUserData(state);
	auto choose_user_data = page.FindName(L"ChooseUserData").as<xaml::Controls::DropDownButton>();
	// From the picker or the panel; empty: the default folder.
	const auto set_user_data = [state](const std::filesystem::path& folder) {
		state->settings.user_data_path = folder;
		SaveSettings(state->settings);
		ShowUserData(state);
	};
	std::vector<std::pair<std::wstring, std::function<void()>>> data_choices = {{picker_name, [set_user_data] { PickFolder(set_user_data); }}};
	if (development_files_writable) {
		const auto button = winrt::make_weak(choose_user_data.as<xaml::Controls::Control>());
		data_choices.emplace_back(L"Development Files", [show_panel, set_user_data, button] { show_panel(button, L"Data folder", false, set_user_data); });
	}
	data_choices.emplace_back(DefaultDataFolderName(), [set_user_data] { set_user_data({}); });
	choose_user_data.Flyout(menu(std::move(data_choices)));
	const Paragraphs data_folder_help = {
	    L"The folder for saves, patches and trophies, for example on a USB drive. KytyPS5 keeps them in the subfolders _SaveData, _Patches and "
	    L"_Trophies.",
	    L"Saves, patches and trophies in the old folder are not moved. To keep them, copy these subfolders to the new folder yourself.",
	    std::wstring(L"If the folder can't be written when a game starts, for example when the drive is not plugged in, that game uses ") +
	        (IsXbox() ? L"internal storage." : L"the default folder.")};
	Explain(choose_user_data, explanation, data_folder_help);

	// The shader cache, written as the user's data: the same choices as the data folder.
	state->shader_cache_path   = page.FindName(L"ShaderCachePath").as<xaml::Controls::TextBlock>();
	state->shader_cache_status = page.FindName(L"ShaderCacheStatus").as<xaml::Controls::TextBlock>();
	ShowShaderCache(state);
	auto choose_shader_cache = page.FindName(L"ChooseShaderCache").as<xaml::Controls::DropDownButton>();
	// From the picker or the panel; empty: the default folder. The compiled shaders of the old folder stay there.
	const auto set_shader_cache = [state](const std::filesystem::path& folder) {
		state->settings.shader_cache_path = folder;
		SaveSettings(state->settings);
		ShowShaderCache(state);
	};
	std::vector<std::pair<std::wstring, std::function<void()>>> cache_choices = {{picker_name, [set_shader_cache] { PickFolder(set_shader_cache); }}};
	if (development_files_writable) {
		const auto button = winrt::make_weak(choose_shader_cache.as<xaml::Controls::Control>());
		cache_choices.emplace_back(L"Development Files", [show_panel, set_shader_cache, button] { show_panel(button, L"Shader cache", false, set_shader_cache); });
	}
	cache_choices.emplace_back(DefaultDataFolderName(), [set_shader_cache] { set_shader_cache({}); });
	choose_shader_cache.Flyout(menu(std::move(cache_choices)));
	Explain(choose_shader_cache, explanation,
	        {L"The folder for the games' compiled shaders and pipelines. KytyPS5 keeps them in its subfolder _PipelineCache.",
	         L"Compiled shaders in the old folder stay there. Games build theirs again in the new folder.",
	         std::wstring(L"If the folder can't be written when a game starts, that game uses ") +
	             (IsXbox() ? L"internal storage." : L"the default folder.")});
	// The games' compiled shaders (CompiledShaderFiles, a file or two per game): each game compiles them afresh on its next start.
	auto remove_shaders_status = page.FindName(L"RemoveShadersStatus").as<xaml::Controls::TextBlock>();
	auto remove_shaders        = page.FindName(L"RemoveShaders").as<xaml::Controls::Button>();
	Explain(remove_shaders, explanation, {L"Deletes the compiled shaders of all games.", L"Each game compiles them again on its next start."});
	remove_shaders.Click([remove_shaders_status, state](auto const&, auto const&) {
		uint64_t files = 0;
		uint64_t bytes = 0;
		for (const auto& file: CompiledShaderFiles(state->settings)) {
			std::error_code error;
			const auto      size = std::filesystem::file_size(file, error);
			if (std::filesystem::remove(file, error)) {
				files++;
				bytes += size == static_cast<uintmax_t>(-1) ? 0 : size;
			}
		}
		remove_shaders_status.Text(files == 0 ? std::wstring(L"No compiled shaders to delete")
		                                      : L"Deleted " + std::to_wstring(files) + (files == 1 ? L" file (" : L" files (") +
		                                            std::to_wstring((bytes + (1u << 20u) - 1) >> 20u) + L" MB)");
		remove_shaders_status.Visibility(xaml::Visibility::Visible);
	});

	// Logs and dumps, written with the C library, which reaches only folders that grant apps access themselves: on a PC, the picker's choice
	// (the row says when it needs that access); on the Xbox, Development Files, as the picker there only reaches USB drives, which it can't.
	const bool logs_in_development_files = development_files && DevelopmentFilesDirectlyWritable();
	if (!IsXbox() || logs_in_development_files || !settings.logs_path.empty()) {
		page.FindName(L"Logs").as<xaml::UIElement>().Visibility(xaml::Visibility::Visible);
		state->logs_path   = page.FindName(L"LogsPath").as<xaml::Controls::TextBlock>();
		state->logs_status = page.FindName(L"LogsStatus").as<xaml::Controls::TextBlock>();
		ShowLogs(state);
		auto choose_logs = page.FindName(L"ChooseLogs").as<xaml::Controls::DropDownButton>();
		// From the picker or the panel; empty: the default folder.
		const auto set_logs = [state](const std::filesystem::path& folder) {
			state->settings.logs_path = folder;
			SaveSettings(state->settings);
			ShowLogs(state);
		};
		std::vector<std::pair<std::wstring, std::function<void()>>> logs_choices;
		if (!IsXbox()) {
			logs_choices.emplace_back(picker_name, [set_logs] { PickFolder(set_logs); });
		}
		if (logs_in_development_files) {
			const auto button = winrt::make_weak(choose_logs.as<xaml::Controls::Control>());
			logs_choices.emplace_back(L"Development Files", [show_panel, set_logs, button] { show_panel(button, L"Logs and dumps", false, set_logs); });
		}
		logs_choices.emplace_back(DefaultDataFolderName(), [set_logs] { set_logs({}); });
		choose_logs.Flyout(menu(std::move(logs_choices)));
		Explain(choose_logs, explanation,
		        {IsXbox() ? L"The folder for logs and frame dumps. In Development Files, a PC can open them." : L"The folder for logs and frame dumps.",
		         std::wstring(L"If the folder can't be written when a game starts, that game uses ") +
		             (IsXbox() ? L"internal storage." : L"the default folder.")});
	}

	// A heading above the focused row comes into view with it: scrolled down, the page left "Game folders" cut in half at the top even with
	// the first game folder's Remove in focus.
	page.FindName(L"Storage").as<xaml::UIElement>().BringIntoViewRequested([](auto const&, xaml::BringIntoViewRequestedEventArgs const& args) {
		auto target = args.TargetRect();
		target.Y -= 48;
		target.Height += 48;
		args.TargetRect(target);
	});

	// Developer: what goes to the log, and what helps testing.
	const auto developer = panel(L"DiagnosticsGroup");
	const auto testing   = panel(L"TestingGroup");
	AddHeading(developer, L"Diagnostics");
	AddHeading(testing, L"Testing");
	AddSwitch(
	    testing, explanation, IsXbox() ? L"Stretch to screen" : L"Stretch to window", settings.stretch,
	    [state, save](bool on) {
		    state->settings.stretch = on;
		    save();
	    },
	    {IsXbox() ? L"Fills the screen even if the game's picture has a different shape. When off, black bars fill the gaps."
	              : L"Fills the window even if the game's picture has a different shape. When off, black bars fill the gaps."});
	AddSwitch(
	    developer, explanation, L"Graphics debug layer", settings.debug_layer,
	    [state, save](bool on) {
		    state->settings.debug_layer = on;
		    save();
	    },
	    {L"Reports graphics errors in the log.", L"Makes games slower.",
	     IsXbox() ? L"Where the console doesn't have it, the log says debug layer off."
	              : L"It needs the Windows feature Graphics Tools. Without it, the log says debug layer off."});
	AddSwitch(
	    developer, explanation, L"Detailed log", settings.game_output,
	    [state, save](bool on) {
		    state->settings.game_output = on;
		    save();
	    },
	    {L"Adds the game's printf output and the emulator's trace to the log. It also shows warnings that are otherwise hidden.",
	     L"Makes games slower. The log can grow by thousands of lines a second."});
	AddSwitch(
	    developer, explanation, L"Detailed memory report", settings.gpu_memory_log,
	    [state, save](bool on) {
		    state->settings.gpu_memory_log = on;
		    save();
	    },
	    {L"Writes the GPU memory to the log every 10 seconds. While the swap file is in use, also the swap file and the game's memory.",
	     L"Each report causes a short pause."});
	AddSwitch(
	    developer, explanation, L"GPU crash diagnostics", settings.gpu_crash_diagnostics,
	    [state, save](bool on) {
		    state->settings.gpu_crash_diagnostics = on;
		    save();
	    },
	    {L"When the GPU hangs or crashes, the log names the shaders it was running and saves them.", L"Makes games slower."});
#ifdef TRACY_ENABLE
	// (A build without Tracy, -DKYTY_PROFILER=OFF, has no switch.)
	AddSwitch(
	    developer, explanation, L"Tracy profiler", settings.profiler,
	    [state, save](bool on) {
		    state->settings.profiler = on;
		    save();
	    },
	    {L"Starts the Tracy profiler with a game. Its viewer on a PC connects to this console's address, port 8086.",
	     L"Profiling may decrease emulator performance."});
#endif
	AddSwitch(
	    testing, explanation, L"Multi-threaded video decoding", settings.video_decode_threads,
	    [state, save](bool on) {
		    state->settings.video_decode_threads = on;
		    save();
	    },
	    {L"Decodes the videos games play through the system video player on all CPU cores.",
	     L"Off decodes them on one thread. Use it to test video problems."});
	AddSwitch(
	    testing, explanation, L"Hardware video decoding", settings.video_hardware_decode,
	    [state, save](bool on) {
		    state->settings.video_hardware_decode = on;
		    save();
	    },
	    {L"Decodes the videos games play through the system video player with the console's video decoder, so the CPU stays free for the game.",
	     L"Videos the decoder can't take are decoded on the CPU. Off decodes all of them on the CPU."});
	AddSwitch(
	    testing, explanation, L"Short videos", settings.short_videos,
	    [state, save](bool on) {
		    state->settings.short_videos = on;
		    save();
	    },
	    {L"Ends the videos games play through the system video player after one second, so intros and logos pass quickly.",
	     L"Videos that loop play normally. Videos a game decodes itself play in full."});
	AddSwitch(
	    testing, explanation, L"Macros", settings.macros,
	    [state, save](bool on) {
		    state->settings.macros = on;
		    save();
	    },
	    {L"Presses buttons in a game from a text file in the data folder: _Macros\\<title ID>.txt, or _Macros\\default.txt for every game. "
	     L"View + Menu + both bumpers records your own presses into such a file.",
	     L"For test runs and replays. Applies when a game starts."});
	AddSwitch(
	    testing, explanation, L"PlayGo fallback", settings.playgo_fallback,
	    [state, save](bool on) {
		    state->settings.playgo_fallback = on;
		    save();
	    },
	    {L"Gives a game a default list of installed parts when its own list can't be read.", L"Only for testing games that need it."});
	AddSwitch(
	    testing, explanation, L"Virtual VR headset", settings.virtual_vr_headset,
	    [state, save](bool on) {
		    state->settings.virtual_vr_headset = on;
		    save();
	    },
	    {L"Tells games that a VR headset is connected and worn.", L"Only for testing games that need one."});
	AddSwitch(
	    testing, explanation, L"Guest clock at PS5 speed", settings.guest_tsc,
	    [state, save](bool on) {
		    state->settings.guest_tsc = on;
		    save();
	    },
	    {L"Runs the games' CPU time stamp counter at the PS5's 1.6 GHz.", L"Experimental. For games that run too fast."});
	AddSwitch(
	    testing, explanation, L"Occlusion queries", settings.occlusion_queries,
	    [state, save](bool on) {
		    state->settings.occlusion_queries = on;
		    save();
	    },
	    {L"Counts on the GPU what games ask to check for visibility, so hidden lights and objects stay hidden.",
	     L"When off, games are told that everything is visible. On costs some performance."});
	AddSwitch(
	    testing, explanation, L"Tessellation", settings.tessellation,
	    [state, save](bool on) {
		    state->settings.tessellation = on;
		    save();
	    },
	    {L"Draws the surfaces games refine on the GPU, such as water and terrain.", L"When off, those surfaces are not drawn."});
	AddSwitch(
	    testing, explanation, L"Relaxed shader float math", settings.relaxed_shader_float,
	    [state, save](bool on) {
		    state->settings.relaxed_shader_float = on;
		    save();
	    },
	    {L"Shaders use the GPU's own float operations.", L"Can be faster when the GPU is the limit, but some effects can look wrong.",
	     L"Games compile their shaders again after a change."});
	AddAction(
	    testing, explanation, L"Draws per GPU submission", L"",
	    [state, save]() -> winrt::fire_and_forget {
		    const auto settings_state = state;
		    const auto save_settings = save;
		    xaml::Controls::TextBox draws;
		    draws.Header(winrt::box_value(L"Number of draws (0 = off)"));
		    draws.MaxLength(5);
		    draws.Text(std::to_wstring(settings_state->settings.flush_draws));
		    xaml::Input::InputScope scope;
		    xaml::Input::InputScopeName number;
		    number.NameValue(xaml::Input::InputScopeNameValue::Number);
		    scope.Names().Append(number);
		    draws.InputScope(scope);
		    draws.BeforeTextChanging([](auto const&, xaml::Controls::TextBoxBeforeTextChangingEventArgs const& args) {
			    args.Cancel(!std::ranges::all_of(args.NewText(), [](wchar_t ch) { return ch >= L'0' && ch <= L'9'; }));
		    });
		    xaml::Controls::ContentDialog dialog;
		    dialog.Title(winrt::box_value(L"Draws per GPU submission"));
		    dialog.Content(draws);
		    dialog.PrimaryButtonText(L"Apply");
		    dialog.CloseButtonText(L"Cancel");
		    if (co_await dialog.ShowAsync() == xaml::Controls::ContentDialogResult::Primary) {
			    uint32_t count = 0;
			    for (const wchar_t digit: draws.Text()) {
				    count = count * 10 + static_cast<uint32_t>(digit - L'0');
			    }
			    settings_state->settings.flush_draws = count;
			    save_settings();
		    }
	    },
	    {L"Submits recorded work after this many draws so the GPU can start before a long command buffer ends.",
	     L"Extra submissions cost CPU time. Use 0 for normal batching. Applies when a game starts."});
	AddSwitch(
	    testing, explanation, L"Remote Controllers", settings.dsu_enabled,
	    [state, save, place_entries](bool on) {
		    state->settings.dsu_enabled = on;
		    save();
		    SetControllerAssignment(state->settings.controller_auto, state->settings.controller_players, DsuServersInUse(state->settings));
		    place_entries(on);
	    },
	    {L"Adds Remote Controllers: controllers that a DSU-compatible app on your PC or phone shares over your network. Still being tested."});
	// The trophies earned in all games, after the player confirms (Cancel has the focus).
	auto reset_trophies_status = page.FindName(L"ResetTrophiesStatus").as<xaml::Controls::TextBlock>();
	auto reset_trophies        = page.FindName(L"ResetTrophies").as<xaml::Controls::Button>();
	Explain(reset_trophies, explanation, {L"Removes the trophies earned in all games.", L"This can't be undone."});
	reset_trophies.Click([reset_trophies_status](auto const&, auto const&) -> winrt::fire_and_forget {
		auto                          status = reset_trophies_status; // the captures don't outlive the first co_await
		xaml::Controls::ContentDialog dialog;
		dialog.Title(winrt::box_value(L"Reset all trophies?"));
		dialog.Content(winrt::box_value(L"This removes the trophies you've earned in all games. This can't be undone."));
		dialog.PrimaryButtonText(L"Reset");
		dialog.CloseButtonText(L"Cancel");
		dialog.DefaultButton(xaml::Controls::ContentDialogButton::Close);
		if (co_await dialog.ShowAsync() != xaml::Controls::ContentDialogResult::Primary) {
			co_return;
		}
		const size_t games = ResetAllTrophies();
		status.Text(games == 0 ? std::wstring(L"No trophies to reset")
		                                      : L"Reset the trophies of " + std::to_wstring(games) + (games == 1 ? L" game" : L" games"));
	});

	// The chosen category's settings, in the categories' order (the markup's panels).
	auto categories = page.FindName(L"Categories").as<xaml::Controls::ListView>();
	auto panels     = page.FindName(L"Panels").as<xaml::Controls::ScrollViewer>();
	std::vector<xaml::UIElement> category_panels;
	for (const auto* name: {L"Display", L"Overlay", L"Controller", L"System", L"Storage", L"Memory", L"Developer"}) {
		category_panels.push_back(page.FindName(name).as<xaml::UIElement>());
	}
	// The explanation while a category is chosen and before a setting of it has the focus.
	const std::vector<Paragraphs> category_explanations = {
	    {},
	    {},
	    {},
	    {L"The console's own settings: the user's name, the language, the intro logos and the home screen music."},
	    {L"Where KytyPS5 looks for games, and where it keeps saves, patches and trophies."},
	    {IsXbox() ? L"Turning a memory option off can crash games that need the memory."
	              : L"On the Xbox, turning a memory option off can crash games that need the memory."},
	    {},
	};
	const auto explain_category = [explanation, category_explanations](int32_t index) {
		if (index >= 0 && static_cast<size_t>(index) < category_explanations.size()) {
			ShowExplanation(explanation, category_explanations[static_cast<size_t>(index)]);
		}
	};
	categories.SelectionChanged([panels, category_panels, explain_category](winrt::Windows::Foundation::IInspectable const& sender, auto const&) {
		const auto index = sender.as<xaml::Controls::ListView>().SelectedIndex();
		if (index < 0) {
			return;
		}
		for (size_t panel_index = 0; panel_index < category_panels.size(); panel_index++) {
			category_panels[panel_index].Visibility(panel_index == static_cast<size_t>(index) ? xaml::Visibility::Visible : xaml::Visibility::Collapsed);
		}
		panels.ChangeView(nullptr, 0.0, nullptr, true);
		explain_category(index);
	});
	categories.SelectedIndex(0);
	// Whether the focus is in the settings (B goes back to the categories) or in the categories (B leaves the page).
	auto in_panel = std::make_shared<bool>(false);
	panels.GotFocus([in_panel](auto const&, auto const&) { *in_panel = true; });
	categories.GotFocus([in_panel, explain_category](winrt::Windows::Foundation::IInspectable const& sender, auto const&) {
		*in_panel = false;
		explain_category(sender.as<xaml::Controls::ListView>().SelectedIndex());
	});

	// Back: B, Escape or the window's back button (shown while the page is open).
	const auto leave = [state, in_panel, categories, close_page] {
		if (state->folder_back) {
			const auto back = state->folder_back; // (a copy: going back may end the panel)
			if (back()) {
				return;
			}
			state->folder_back = nullptr;
		}
		if (!state->pages.empty()) {
			close_page();
			return;
		}
		if (*in_panel) {
			categories.Focus(xaml::FocusState::Keyboard);
			return;
		}
		if (!state->left) {
			state->left = true;
			state->back(state->folders_changed);
		}
	};
	page.KeyDown([leave](auto const&, xaml::Input::KeyRoutedEventArgs const& args) {
		if (args.Key() == winrt::Windows::System::VirtualKey::GamepadB ||
		    args.Key() == winrt::Windows::System::VirtualKey::Escape) {
			args.Handled(true);
			leave();
		}
	});
	// Each time the page shows: it shows again after the controls page (Button layout), with the focus back on that entry.
	page.Loaded([state, categories, leave](auto const&, auto const&) {
		auto navigation = winrt::Windows::UI::Core::SystemNavigationManager::GetForCurrentView();
		navigation.AppViewBackButtonVisibility(winrt::Windows::UI::Core::AppViewBackButtonVisibility::Visible);
		state->back_token = navigation.BackRequested([leave](auto const&, winrt::Windows::UI::Core::BackRequestedEventArgs const& args) {
			args.Handled(true);
			leave();
		});
		if (state->players_only && state->pages.empty() && !state->left) {
			state->open_players();
		} else if (const auto control = state->return_focus.get()) {
			control.Focus(xaml::FocusState::Keyboard);
			state->return_focus = {};
		} else {
			categories.Focus(xaml::FocusState::Keyboard);
		}
	});
	page.Unloaded([state](auto const&, auto const&) {
		auto navigation = winrt::Windows::UI::Core::SystemNavigationManager::GetForCurrentView();
		navigation.BackRequested(state->back_token);
		navigation.AppViewBackButtonVisibility(winrt::Windows::UI::Core::AppViewBackButtonVisibility::Collapsed);
	});
	return page;
}

} // namespace Kyty::Uwp
