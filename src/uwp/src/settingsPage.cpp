#include "settingsPage.h"

#include "fileAccess.h"
#include "folderPanel.h"
#include "input.h"
#include "settings.h"
#include "trophiesPage.h"
#include "xboxLook.h"

#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.h>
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
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace Kyty::Uwp {

namespace {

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
  <!-- As the Xbox's Settings: the categories on the left (the chosen one in its green), the settings of the chosen one in columns of tiles
       (SettingTile, 219 wide, 36 between columns), and next to them the explanation of the one with the focus. -->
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
        <x:String>Controller</x:String>
        <x:String>Memory and quality</x:String>
        <x:String>Developer</x:String>
      </ListView>
      <TextBlock Grid.Row="1" Margin="48,12,12,0" Style="{StaticResource CaptionTextBlockStyle}" TextWrapping="Wrap"
                 Foreground="{ThemeResource SystemControlForegroundBaseMediumBrush}"
                 Text="Game settings apply to the next game you start." />
    </Grid>

      <Grid.ColumnDefinitions>
        <ColumnDefinition Width="Auto" />
        <ColumnDefinition Width="*" />
      </Grid.ColumnDefinitions>
      <ScrollViewer x:Name="Panels" VerticalScrollBarVisibility="Hidden" Padding="0,0,0,16">
        <Grid>



          </StackPanel>

            <!-- A menu where there is more than one way to choose (the Xbox's Development Files), else the picker at once. -->
            <DropDownButton x:Name="AddFolderMenu" Content="Add folder" Visibility="Collapsed" />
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
            <DropDownButton x:Name="ChooseShaderCache" Content="Choose folder" />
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
            <StackPanel Width="219" Spacing="8">
              <TextBlock x:Name="RemoveShadersStatus" Style="{StaticResource CaptionTextBlockStyle}" TextWrapping="Wrap" />
              <Button x:Name="ResetTrophies" Content="Reset all trophies" HorizontalAlignment="Stretch" Margin="0,8,0,0" />
              <TextBlock x:Name="ResetTrophiesStatus" Style="{StaticResource CaptionTextBlockStyle}" TextWrapping="Wrap" />
            </StackPanel>
          </StackPanel>
        </Grid>
      </ScrollViewer>
      <!-- The explanation of the setting with the focus, or of the category: a paragraph each for what it does, its effect and a warning. -->
                  Spacing="12" />
    </Grid>
  </Grid>
  <Border x:Name="Hints" Grid.Row="2" Style="{StaticResource HintBarStyle}" Margin="48,16,48,0" />
</Grid>)xaml";

enum class ControllerPage { Players, Servers, Feedback, Motion };
struct SettingsState {
	// Back for the Development Files panel while it shows (ShowDevelopmentFilesPanel); false once it went.
	std::function<bool()> folder_back;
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
		return;
	}
	// Windows' "file not found", "path not found" and "device not ready": the folder or its drive is not there, which no access helps.
	constexpr std::array<uint32_t, 3> MISSING = {2, 3, 21};
	const auto                        error   = write_error(path);
	if (error == 0) {
	} else if (std::find(MISSING.begin(), MISSING.end(), error) != MISSING.end()) {
	} else {
		// Only a PC can give apps access to a folder: on the Xbox, the drive goes to a PC for it, where its letter differs (GrantCommand writes X:).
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
	if (state->settings.game_folders.empty()) {
		xaml::Controls::TextBlock none;
		none.Text(L"No folders added.");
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
	}
}

} // namespace

xaml::UIElement CreateSettingsPage(std::function<void(bool folders_changed)> back) {
	auto page       = xaml::Markup::XamlReader::Load(SettingsMarkup).as<xaml::Controls::Grid>();
	auto state      = std::make_shared<SettingsState>();
	state->back     = std::move(back);
	auto& settings  = state->settings;
	const auto save = [state] { SaveSettings(state->settings); };

	SetHints(page.FindName(L"Hints").as<xaml::Controls::Border>(), {{XboxButton::A, L"Select"}, {XboxButton::B, L"Back"}});
	const auto panel       = [&page](const wchar_t* name) { return page.FindName(name).as<xaml::Controls::Panel>(); };
	const auto explanation = page.FindName(L"Explanation").as<xaml::Controls::StackPanel>();

	{
		std::vector<std::wstring> names;
		for (const auto& resolution: RESOLUTIONS) {
			names.emplace_back(resolution.name);
		}
		const size_t selected = settings.screen_width >= 3840 && settings.screen_height >= 2160 ? 1 : 0;
		AddChoice(
		    [state, save](size_t index) {
			    state->settings.screen_width  = RESOLUTIONS[index].width;
			    state->settings.screen_height = RESOLUTIONS[index].height;
			    save();
		    },
	}
		    IsXbox() ? Paragraphs {L"The refresh rate the console reports to games. Most games are made for 60 Hz.",
		                           L"At 120 Hz, games with a 120 Hz mode switch to it, but the Xbox in Dev Mode shows at most 60 pictures a second, whatever your "
		                           L"TV is set to."}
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

	constexpr wchar_t ROTATE_SYMBOL[] = {0xE7AD, 0};
	const auto        motion_entry    = MakeEntry(ROTATE_SYMBOL, L"Motion sensors", [open_page] { open_page(ControllerPage::Motion); });
	for (const auto& entry: {players_entry, servers_entry, feedback_entry, motion_entry, layout_entry}) {
	const auto place_entries = [players_entry, servers_entry, feedback_entry, motion_entry, layout_entry](bool dsu) {
		shown.push_back(motion_entry);
		             which == ControllerPage::Players   ? L"Players"
		             : which == ControllerPage::Servers ? L"Remote Controllers"
		             : which == ControllerPage::Motion  ? L"Motion sensors"
		                                                : L"Feedback and audio");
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
	const auto close_page = [state, show_page, main_view, page_title, detail, columns, detail_text, players_entry, servers_entry, feedback_entry,
	                         motion_entry] {
		(closed == ControllerPage::Players   ? players_entry
		 : closed == ControllerPage::Servers ? servers_entry
		 : closed == ControllerPage::Motion  ? motion_entry
		                                     : feedback_entry)

	auto user_name = page.FindName(L"UserName").as<xaml::Controls::TextBox>();
	user_name.Text(winrt::to_hstring(settings.user_name));
	// The games take up to 16 bytes of UTF-8 (a longer or empty name keeps the default, Kyty): the box takes no more, so that letters outside
	// ASCII, which take 2 to 4 bytes, can't make the name silently fall back.
	user_name.BeforeTextChanging([](auto const&, xaml::Controls::TextBoxBeforeTextChangingEventArgs const& args) {
		if (winrt::to_string(args.NewText()).size() > 16) {
			args.Cancel(true);
		}
	});
		save();
	});
	Explain(user_name, explanation,
	        {L"The name the games show for player 1.", L"Players 2 to 4 are called Player 2, Player 3 and Player 4.",
	         L"It fits 16 letters. Accented and non-Latin letters take more room. An empty name shows as Kyty."});

	{
		std::vector<std::wstring> languages(CONSOLE_LANGUAGES.begin(), CONSOLE_LANGUAGES.end());
		AddChoice(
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
	    panel(L"System"), explanation, L"Home screen music", settings.home_screen_music,
	    [state, save](bool on) {
		    state->settings.home_screen_music = on;
		    save();
	    },
	    {L"Plays a game's music in the library while its cover has the focus, in games that have it."});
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
	if (development_files) {
		game_folders_help.emplace_back(L"Development Files is the folder the Device Portal's File explorer copies files into.");
	}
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
	    std::wstring(L"If the folder can't be written when a game starts, for example when the drive is not plugged in, that game uses ") +
	        (IsXbox() ? L"internal storage." : L"the default folder.")};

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
	AddSwitch(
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
	// The games' compiled shaders (ShaderCacheFolder, a file or two per game): each game compiles them afresh on its next start.
	auto remove_shaders_status = page.FindName(L"RemoveShadersStatus").as<xaml::Controls::TextBlock>();
	auto remove_shaders        = page.FindName(L"RemoveShaders").as<xaml::Controls::Button>();
	Explain(remove_shaders, explanation, {L"Deletes the compiled shaders of all games.", L"Each game compiles them again on its next start."});
	remove_shaders.Click([remove_shaders_status, state](auto const&, auto const&) {
		std::error_code error;
		uint64_t        files = 0;
		uint64_t        bytes = 0;
		for (const auto& entry: std::filesystem::directory_iterator(ShaderCacheFolder(state->settings), error)) {
			const auto size = entry.is_regular_file(error) ? entry.file_size(error) : 0;
			if (std::filesystem::remove(entry.path(), error)) {
				files++;
				bytes += size;
			}
		}
		remove_shaders_status.Text(files == 0 ? std::wstring(L"No compiled shaders to remove")
		                                      : L"Removed " + std::to_wstring(files) + (files == 1 ? L" file (" : L" files (") +
		                                            std::to_wstring((bytes + (1u << 20u) - 1) >> 20u) + L" MB)");
	});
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
		category_panels.push_back(page.FindName(name).as<xaml::UIElement>());
	}
	// The explanation while a category is chosen and before a setting of it has the focus.
	const std::vector<Paragraphs> category_explanations = {
	    {},
	    {},
	    {L"The console's own settings: the user's name, the language, the intro logos and the home screen music."},
	    {},
	};
			ShowExplanation(explanation, category_explanations[static_cast<size_t>(index)]);
		}
	};
		if (index < 0) {
			return;
		}
		for (size_t panel_index = 0; panel_index < category_panels.size(); panel_index++) {
			category_panels[panel_index].Visibility(panel_index == static_cast<size_t>(index) ? xaml::Visibility::Visible : xaml::Visibility::Collapsed);
		}
		panels.ChangeView(nullptr, 0.0, nullptr, true);
	});
	categories.SelectedIndex(0);
	// Whether the focus is in the settings (B goes back to the categories) or in the categories (B leaves the page).
	auto in_panel = std::make_shared<bool>(false);
	panels.GotFocus([in_panel](auto const&, auto const&) { *in_panel = true; });
		*in_panel = false;
	});

	// Back: B, Escape or the window's back button (shown while the page is open).
		if (state->folder_back) {
			const auto back = state->folder_back; // (a copy: going back may end the panel)
			if (back()) {
				return;
			}
			state->folder_back = nullptr;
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
	});
	return page;
}

} // namespace Kyty::Uwp
