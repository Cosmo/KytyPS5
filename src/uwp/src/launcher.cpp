#include "launcher.h"

#include "common/archive.h"
#include "common/pipelinePrewarm.h"
#include "common/trophies.h"
#include "fileAccess.h"
#include "gameImages.h"
#include "gameSource.h"
#include "input.h"
#include "settings.h"
#include "titleMusic.h"
#include "updateCheck.h"
#include "xboxLook.h"

#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Windows.ApplicationModel.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.System.h>
#include <winrt/Windows.UI.h>
#include <winrt/Windows.UI.Core.h>
#include <winrt/Windows.UI.Text.h>
#include <winrt/Windows.UI.Xaml.Controls.Primitives.h>
#include <winrt/Windows.UI.Xaml.Controls.h>
#include <winrt/Windows.UI.Xaml.Documents.h>
#include <winrt/Windows.UI.Xaml.Input.h>
#include <winrt/Windows.UI.Xaml.Markup.h>
#include <winrt/Windows.UI.Xaml.Media.Imaging.h>
#include <winrt/Windows.UI.Xaml.Media.h>
#include <winrt/Windows.UI.Xaml.Shapes.h>

#include <algorithm>
#include <cstdio>
#include <chrono>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace Kyty::Uwp {

namespace {

namespace xaml = winrt::Windows::UI::Xaml;

// Covers are 512x512 and shown at 88 effective pixels (176 pixels on the Xbox): decoded at 256, they stay sharp.
constexpr int COVER_WIDTH = 256;
// Backgrounds are 3840x2160; decoded smaller, they stay sharp enough under the shading.
constexpr int BACKDROP_WIDTH = 1920;

constexpr wchar_t LauncherMarkup[] = LR"xaml(
<Grid xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation"
      xmlns:x="http://schemas.microsoft.com/winfx/2006/xaml"
      xmlns:muxc="using:Microsoft.UI.Xaml.Controls"
      Background="#0B0E14">
  <Grid.Resources>
    <!-- A cover: with focus it grows a little and gets a ring. -->
    <Style x:Key="CoverStyle" TargetType="Button">
      <Setter Property="UseSystemFocusVisuals" Value="False" />
      <Setter Property="Width" Value="88" />
      <Setter Property="Height" Value="88" />
      <Setter Property="Padding" Value="0" />
      <Setter Property="Template">
        <Setter.Value>
          <ControlTemplate TargetType="Button">
            <Grid RenderTransformOrigin="0.5,0.5">
              <Grid.RenderTransform>
                <ScaleTransform x:Name="Scale" />
              </Grid.RenderTransform>
              <VisualStateManager.VisualStateGroups>
                <VisualStateGroup x:Name="FocusStates">
                  <VisualStateGroup.Transitions>
                    <VisualTransition GeneratedDuration="0:0:0.12" />
                  </VisualStateGroup.Transitions>
                  <VisualState x:Name="Focused">
                    <Storyboard>
                      <DoubleAnimation Storyboard.TargetName="Scale" Storyboard.TargetProperty="ScaleX" To="1.08" Duration="0" />
                      <DoubleAnimation Storyboard.TargetName="Scale" Storyboard.TargetProperty="ScaleY" To="1.08" Duration="0" />
                      <DoubleAnimation Storyboard.TargetName="Ring" Storyboard.TargetProperty="Opacity" To="1" Duration="0" />
                      <DoubleAnimation Storyboard.TargetName="Dim" Storyboard.TargetProperty="Opacity" To="0" Duration="0" />
                    </Storyboard>
                  </VisualState>
                  <VisualState x:Name="PointerFocused">
                    <Storyboard>
                      <DoubleAnimation Storyboard.TargetName="Scale" Storyboard.TargetProperty="ScaleX" To="1.08" Duration="0" />
                      <DoubleAnimation Storyboard.TargetName="Scale" Storyboard.TargetProperty="ScaleY" To="1.08" Duration="0" />
                      <DoubleAnimation Storyboard.TargetName="Ring" Storyboard.TargetProperty="Opacity" To="1" Duration="0" />
                      <DoubleAnimation Storyboard.TargetName="Dim" Storyboard.TargetProperty="Opacity" To="0" Duration="0" />
                    </Storyboard>
                  </VisualState>
                  <VisualState x:Name="Unfocused" />
                </VisualStateGroup>
              </VisualStateManager.VisualStateGroups>
              <ContentPresenter Content="{TemplateBinding Content}" />
              <Border x:Name="Dim" Background="#0B0E14" Opacity="0.3" CornerRadius="4" IsHitTestVisible="False" />
              <Border x:Name="Ring" BorderBrush="#F2F5FA" BorderThickness="2.5" CornerRadius="6" Margin="-4"
                      Opacity="0" IsHitTestVisible="False" />
            </Grid>
          </ControlTemplate>
        </Setter.Value>
      </Setter>
    </Style>
    <!-- A note card (AddNote): WinUI 2.8's InfoBar template (its brushes, icon, texts and close button), except that its background fills the
         card's height and the action sits in a row at the bottom, so that cards side by side have their actions in line. -->
    <Style x:Key="NoteCardStyle" TargetType="muxc:InfoBar">
      <Setter Property="IsTabStop" Value="False" />
      <Setter Property="CloseButtonStyle" Value="{StaticResource InfoBarCloseButtonStyle}" />
      <Setter Property="Background" Value="Transparent" />
      <Setter Property="BorderBrush" Value="{ThemeResource InfoBarBorderBrush}" />
      <Setter Property="BorderThickness" Value="{ThemeResource InfoBarBorderThickness}" />
      <Setter Property="AutomationProperties.LandmarkType" Value="Custom" />
      <Setter Property="Template">
        <Setter.Value>
          <ControlTemplate TargetType="muxc:InfoBar">
            <!-- Rounded as the library's covers and badges (4). -->
            <Border x:Name="ContentRoot" Background="{ThemeResource InfoBarInformationalSeverityBackgroundBrush}" CornerRadius="4"
                    BorderBrush="{TemplateBinding BorderBrush}" BorderThickness="{TemplateBinding BorderThickness}">
              <VisualStateManager.VisualStateGroups>
                <VisualStateGroup x:Name="SeverityLevels">
                  <VisualState x:Name="Informational" />
                  <VisualState x:Name="Error">
                    <VisualState.Setters>
                      <Setter Target="ContentRoot.Background" Value="{ThemeResource InfoBarErrorSeverityBackgroundBrush}" />
                      <Setter Target="IconBackground.Foreground" Value="{ThemeResource InfoBarErrorSeverityIconBackground}" />
                      <Setter Target="StandardIcon.Text" Value="{StaticResource InfoBarErrorIconGlyph}" />
                      <Setter Target="StandardIcon.Foreground" Value="{ThemeResource InfoBarErrorSeverityIconForeground}" />
                    </VisualState.Setters>
                  </VisualState>
                  <VisualState x:Name="Warning">
                    <VisualState.Setters>
                      <Setter Target="ContentRoot.Background" Value="{ThemeResource InfoBarWarningSeverityBackgroundBrush}" />
                      <Setter Target="IconBackground.Foreground" Value="{ThemeResource InfoBarWarningSeverityIconBackground}" />
                      <Setter Target="StandardIcon.Text" Value="{StaticResource InfoBarWarningIconGlyph}" />
                      <Setter Target="StandardIcon.Foreground" Value="{ThemeResource InfoBarWarningSeverityIconForeground}" />
                    </VisualState.Setters>
                  </VisualState>
                  <VisualState x:Name="Success">
                    <VisualState.Setters>
                      <Setter Target="ContentRoot.Background" Value="{ThemeResource InfoBarSuccessSeverityBackgroundBrush}" />
                      <Setter Target="IconBackground.Foreground" Value="{ThemeResource InfoBarSuccessSeverityIconBackground}" />
                      <Setter Target="StandardIcon.Text" Value="{StaticResource InfoBarSuccessIconGlyph}" />
                      <Setter Target="StandardIcon.Foreground" Value="{ThemeResource InfoBarSuccessSeverityIconForeground}" />
                    </VisualState.Setters>
                  </VisualState>
                </VisualStateGroup>
                <VisualStateGroup x:Name="IconStates">
                  <VisualState x:Name="StandardIconVisible">
                    <VisualState.Setters>
                      <Setter Target="StandardIconArea.Visibility" Value="Visible" />
                    </VisualState.Setters>
                  </VisualState>
                  <VisualState x:Name="UserIconVisible" />
                  <VisualState x:Name="NoIconVisible" />
                </VisualStateGroup>
                <VisualStateGroup>
                  <VisualState x:Name="CloseButtonVisible" />
                  <VisualState x:Name="CloseButtonCollapsed">
                    <VisualState.Setters>
                      <Setter Target="CloseButton.Visibility" Value="Collapsed" />
                    </VisualState.Setters>
                  </VisualState>
                </VisualStateGroup>
                <VisualStateGroup x:Name="InfoBarVisibility">
                  <VisualState x:Name="InfoBarVisible" />
                  <VisualState x:Name="InfoBarCollapsed">
                    <VisualState.Setters>
                      <Setter Target="ContentRoot.Visibility" Value="Collapsed" />
                    </VisualState.Setters>
                  </VisualState>
                </VisualStateGroup>
              </VisualStateManager.VisualStateGroups>
              <Grid Background="{TemplateBinding Background}" Padding="{StaticResource InfoBarContentRootPadding}">
                <Grid.ColumnDefinitions>
                  <ColumnDefinition Width="Auto" />
                  <ColumnDefinition Width="*" />
                  <ColumnDefinition Width="Auto" />
                </Grid.ColumnDefinitions>
                <Grid.RowDefinitions>
                  <RowDefinition Height="Auto" />
                  <RowDefinition Height="*" />
                  <RowDefinition Height="Auto" />
                </Grid.RowDefinitions>
                <Grid x:Name="StandardIconArea" Grid.RowSpan="3" Visibility="Collapsed">
                  <TextBlock x:Name="IconBackground" VerticalAlignment="Top" Margin="{StaticResource InfoBarIconMargin}"
                             FontSize="{StaticResource InfoBarIconFontSize}" Text="{StaticResource InfoBarIconBackgroundGlyph}"
                             Foreground="{ThemeResource InfoBarInformationalSeverityIconBackground}" FontFamily="{ThemeResource SymbolThemeFontFamily}"
                             AutomationProperties.AccessibilityView="Raw" />
                  <TextBlock x:Name="StandardIcon" VerticalAlignment="Top" Margin="{StaticResource InfoBarIconMargin}"
                             FontSize="{StaticResource InfoBarIconFontSize}" Text="{StaticResource InfoBarInformationalIconGlyph}"
                             Foreground="{ThemeResource InfoBarInformationalSeverityIconForeground}" FontFamily="{ThemeResource SymbolThemeFontFamily}" />
                </Grid>
                <TextBlock x:Name="Title" Grid.Column="1" Margin="0,14,16,0" Text="{TemplateBinding Title}" Foreground="{ThemeResource InfoBarTitleForeground}"
                           TextWrapping="WrapWholeWords" FontWeight="{StaticResource InfoBarTitleFontWeight}" FontSize="{StaticResource InfoBarTitleFontSize}" />
                <TextBlock x:Name="Message" Grid.Column="1" Grid.Row="1" Margin="0,4,16,0" Text="{TemplateBinding Message}"
                           Foreground="{ThemeResource InfoBarMessageForeground}" TextWrapping="WrapWholeWords"
                           FontWeight="{StaticResource InfoBarMessageFontWeight}" FontSize="{StaticResource InfoBarMessageFontSize}" />
                <ContentPresenter Grid.Column="1" Grid.Row="2" Margin="0,12,16,18" HorizontalAlignment="Left" Content="{TemplateBinding ActionButton}">
                  <ContentPresenter.Resources>
                    <Style TargetType="HyperlinkButton" BasedOn="{StaticResource DefaultHyperlinkButtonStyle}">
                      <Setter Property="Margin" Value="{StaticResource InfoBarHyperlinkButtonMargin}" />
                      <Setter Property="Foreground" Value="{ThemeResource InfoBarHyperlinkButtonForeground}" />
                    </Style>
                  </ContentPresenter.Resources>
                </ContentPresenter>
                <!-- Over all three rows, so that its height doesn't push the message down from the title. -->
                <Button Name="CloseButton" Grid.Column="2" Grid.RowSpan="3" Command="{TemplateBinding CloseButtonCommand}"
                        CommandParameter="{TemplateBinding CloseButtonCommandParameter}" Style="{TemplateBinding CloseButtonStyle}">
                  <Button.Resources>
                    <ResourceDictionary>
                      <ResourceDictionary.ThemeDictionaries>
                        <ResourceDictionary x:Key="Default">
                          <StaticResource x:Key="ButtonBackground" ResourceKey="AppBarButtonBackground" />
                          <StaticResource x:Key="ButtonBackgroundPointerOver" ResourceKey="AppBarButtonBackgroundPointerOver" />
                          <StaticResource x:Key="ButtonBackgroundPressed" ResourceKey="AppBarButtonBackgroundPressed" />
                          <StaticResource x:Key="ButtonBackgroundDisabled" ResourceKey="AppBarButtonBackgroundDisabled" />
                          <StaticResource x:Key="ButtonForeground" ResourceKey="AppBarButtonForeground" />
                          <StaticResource x:Key="ButtonForegroundPointerOver" ResourceKey="AppBarButtonForegroundPointerOver" />
                          <StaticResource x:Key="ButtonForegroundPressed" ResourceKey="AppBarButtonForegroundPressed" />
                          <StaticResource x:Key="ButtonForegroundDisabled" ResourceKey="AppBarButtonForegroundDisabled" />
                          <StaticResource x:Key="ButtonBorderBrush" ResourceKey="AppBarButtonBorderBrush" />
                          <StaticResource x:Key="ButtonBorderBrushPointerOver" ResourceKey="AppBarButtonBorderBrushPointerOver" />
                          <StaticResource x:Key="ButtonBorderBrushPressed" ResourceKey="AppBarButtonBorderBrushPressed" />
                          <StaticResource x:Key="ButtonBorderBrushDisabled" ResourceKey="AppBarButtonBorderBrushDisabled" />
                        </ResourceDictionary>
                      </ResourceDictionary.ThemeDictionaries>
                    </ResourceDictionary>
                  </Button.Resources>
                  <Viewbox Width="{StaticResource InfoBarCloseButtonGlyphSize}" Height="{StaticResource InfoBarCloseButtonGlyphSize}"
                           HorizontalAlignment="Center" VerticalAlignment="Center">
                    <SymbolIcon Symbol="{StaticResource InfoBarCloseButtonSymbol}" />
                  </Viewbox>
                </Button>
              </Grid>
            </Border>
          </ControlTemplate>
        </Setter.Value>
      </Setter>
    </Style>
  </Grid.Resources>

  <!-- The selected game's background, cross-faded, shaded toward the text. -->
  <Image x:Name="BackdropA" Stretch="UniformToFill" HorizontalAlignment="Center" VerticalAlignment="Center" Opacity="0">
    <Image.OpacityTransition><ScalarTransition Duration="0:0:0.4" /></Image.OpacityTransition>
  </Image>
  <Image x:Name="BackdropB" Stretch="UniformToFill" HorizontalAlignment="Center" VerticalAlignment="Center" Opacity="0">
    <Image.OpacityTransition><ScalarTransition Duration="0:0:0.4" /></Image.OpacityTransition>
  </Image>
  <Rectangle IsHitTestVisible="False">
    <Rectangle.Fill>
      <LinearGradientBrush StartPoint="0,0" EndPoint="0,1">
        <GradientStop Color="#800B0E14" Offset="0" />
        <GradientStop Color="#990B0E14" Offset="0.45" />
        <GradientStop Color="#F00B0E14" Offset="1" />
      </LinearGradientBrush>
    </Rectangle.Fill>
  </Rectangle>
  <Rectangle IsHitTestVisible="False">
    <Rectangle.Fill>
      <LinearGradientBrush StartPoint="0,0" EndPoint="1,0">
        <GradientStop Color="#A60B0E14" Offset="0" />
        <GradientStop Color="#000B0E14" Offset="0.65" />
      </LinearGradientBrush>
    </Rectangle.Fill>
  </Rectangle>

  <!-- In effective pixels, which the system scales per device (a TV gets the "10-foot" size); a
       larger window gives more room, not larger text. -->
    <!-- As the other pages: the content, then the hint bar in a row of its own, always at the bottom of the screen; content that doesn't fit
         is cut at the bar, never pushes it off the screen. -->
    <Grid x:Name="Layout" Padding="0,40,0,32" XYFocusKeyboardNavigation="Enabled">
      <Grid.RowDefinitions>
        <RowDefinition Height="*" />
        <RowDefinition Height="Auto" />
      </Grid.RowDefinitions>
      <Grid x:Name="Content">
      <Grid.RowDefinitions>
        <RowDefinition Height="Auto" />
        <RowDefinition Height="Auto" />
        <RowDefinition Height="*" />
        <RowDefinition Height="Auto" />
        <RowDefinition Height="Auto" />
      </Grid.RowDefinitions>

      <Grid Margin="48,0">
        <StackPanel Spacing="2">
          <TextBlock Text="Library" Style="{StaticResource PageTitleTextBlockStyle}" />
          <TextBlock x:Name="Count" Style="{StaticResource BodyTextBlockStyle}"
                     Foreground="{ThemeResource SystemControlForegroundBaseMediumBrush}" />
        </StackPanel>
        <StackPanel Orientation="Horizontal" HorizontalAlignment="Right" VerticalAlignment="Top" Spacing="4">
          <!-- A controller, drawn like the trophy cup, and how many are connected: opens Controllers (the controllers, and how they play a PS5
               game). -->
          <Button x:Name="ControlsButton" Background="Transparent" BorderThickness="0" Padding="8"
                  ToolTipService.ToolTip="Controllers">
            <StackPanel Orientation="Horizontal" Spacing="8">
              <Viewbox Width="20" Height="20" VerticalAlignment="Center">
                <Canvas Width="24" Height="24">
                  <Path Stroke="{ThemeResource SystemControlForegroundBaseHighBrush}" StrokeThickness="1.5"
                        StrokeLineJoin="Round" StrokeStartLineCap="Round" StrokeEndLineCap="Round"
                        Data="M7.5,6.5 H16.5 C19.6,6.5 21.4,9.1 21.9,12.7 L22.4,16.3 C22.7,18.5 20.6,20 18.8,18.8 L15.8,16 H8.2 L5.2,18.8 C3.4,20 1.3,18.5 1.6,16.3 L2.1,12.7 C2.6,9.1 4.4,6.5 7.5,6.5 Z M7.5,9.7 V13.3 M5.7,11.5 H9.3 M15.4,10.6 A0.8,0.8 0 1 0 17,10.6 A0.8,0.8 0 1 0 15.4,10.6 Z M17.4,12.6 A0.8,0.8 0 1 0 19,12.6 A0.8,0.8 0 1 0 17.4,12.6 Z" />
                </Canvas>
              </Viewbox>
              <TextBlock x:Name="ControllerCount" VerticalAlignment="Center" />
            </StackPanel>
          </Button>
          <!-- A trophy cup, drawn in the gear's outline style (the icon fonts differ between a PC and the Xbox). -->
          <Button x:Name="TrophiesButton" Background="Transparent" BorderThickness="0" Padding="8"
                  ToolTipService.ToolTip="Trophies" AutomationProperties.Name="Trophies">
            <Viewbox Width="20" Height="20">
              <Canvas Width="24" Height="24">
                <Path Stroke="{ThemeResource SystemControlForegroundBaseHighBrush}" StrokeThickness="1.5"
                      StrokeLineJoin="Round" StrokeStartLineCap="Round" StrokeEndLineCap="Round"
                      Data="M7,3.5 H17 V9 A5,5 0 0 1 7,9 Z M7,5 H4.5 V6.5 A3,3 0 0 0 7.6,9.6 M17,5 H19.5 V6.5 A3,3 0 0 1 16.4,9.6 M12,14 V17.5 M9,17.5 H15 V20.5 H9 Z" />
              </Canvas>
            </Viewbox>
          </Button>
          <Button x:Name="SettingsButton" Background="Transparent" BorderThickness="0" Padding="8"
                  ToolTipService.ToolTip="Settings" AutomationProperties.Name="Settings">
            <SymbolIcon Symbol="Setting" />
          </Button>
        </StackPanel>
      </Grid>

      <!-- Notes above the games, as cards in a row that scrolls sideways, most severe first: game folders the app can't read, the compiled
           shaders after an update, a newer version. The cards have one size (AddNote); a longer text opens from a card's link. -->
      <ScrollViewer x:Name="NotesRow" Grid.Row="1" Visibility="Collapsed" HorizontalScrollMode="Enabled" HorizontalScrollBarVisibility="Hidden"
                    VerticalScrollMode="Disabled" VerticalScrollBarVisibility="Disabled" IsTabStop="False">
        <StackPanel x:Name="Notes" Orientation="Horizontal" Spacing="24" Padding="48,16,48,0" />
      </ScrollViewer>

      <StackPanel x:Name="Empty" Grid.Row="2" Margin="48,0" VerticalAlignment="Center" MaxWidth="640"
                  HorizontalAlignment="Left" Spacing="8" Visibility="Collapsed">
        <TextBlock x:Name="EmptyTitle" Text="No games yet" Style="{StaticResource TitleTextBlockStyle}" />
        <TextBlock x:Name="EmptyText" Style="{StaticResource BodyTextBlockStyle}" TextWrapping="Wrap"
                   Foreground="{ThemeResource SystemControlForegroundBaseMediumBrush}" />
      </StackPanel>

      <!-- The selected game's name, and its badges after it (PRO, VR). -->
      <StackPanel Grid.Row="3" Margin="48,0" Orientation="Horizontal" Spacing="12">
        <TextBlock x:Name="Title" Style="{StaticResource TitleTextBlockStyle}" MaxWidth="880" VerticalAlignment="Center"
                   TextTrimming="CharacterEllipsis" TextWrapping="NoWrap" />
        <StackPanel x:Name="TitleBadges" Orientation="Horizontal" Spacing="8" VerticalAlignment="Center" />
      </StackPanel>

      <ScrollViewer Grid.Row="4" HorizontalScrollMode="Enabled" HorizontalScrollBarVisibility="Hidden"
                    VerticalScrollMode="Disabled" VerticalScrollBarVisibility="Disabled" IsTabStop="False">
        <StackPanel x:Name="Covers" Orientation="Horizontal" Spacing="8" Padding="48,16,48,16"
                    XYFocusKeyboardNavigation="Enabled" />
      </ScrollViewer>

      </Grid>

      <Border x:Name="Hints" Grid.Row="1" Style="{StaticResource HintBarStyle}" Margin="48,16,48,0" />
    </Grid>

  <!-- A game's options (Menu button, right click), in the system's look: its details, the pipeline mode, play, an activity, cheats, hide. -->
  <Grid x:Name="Options" Visibility="Collapsed">
    <Rectangle Fill="{ThemeResource SystemControlPageBackgroundMediumAltMediumBrush}" />
    <Grid x:Name="OptionsPanel" Width="360" HorizontalAlignment="Right" Padding="24,32,24,32"
          Background="{ThemeResource SystemControlBackgroundChromeMediumLowBrush}">
      <Grid x:Name="OptionsMain">
        <Grid.RowDefinitions>
          <RowDefinition Height="Auto" />
          <RowDefinition Height="Auto" />
          <RowDefinition Height="Auto" />
          <RowDefinition Height="*" />
          <RowDefinition Height="Auto" />
        </Grid.RowDefinitions>
        <TextBlock Text="Game options" Style="{StaticResource CaptionTextBlockStyle}"
                   Foreground="{ThemeResource SystemControlForegroundBaseMediumBrush}" />
        <TextBlock x:Name="OptionsTitle" Grid.Row="1" Style="{StaticResource SubtitleTextBlockStyle}"
                   MaxLines="3" TextTrimming="CharacterEllipsis" Margin="0,4,0,20" />
        <StackPanel Grid.Row="2" Spacing="12" Margin="0,0,0,24">
          <Grid ColumnSpacing="16">
            <Grid.ColumnDefinitions>
              <ColumnDefinition Width="*" />
              <ColumnDefinition Width="*" />
            </Grid.ColumnDefinitions>
            <StackPanel>
              <TextBlock Text="Title ID" Style="{StaticResource CaptionTextBlockStyle}"
                         Foreground="{ThemeResource SystemControlForegroundBaseMediumBrush}" />
              <TextBlock x:Name="OptionsTitleId" Style="{StaticResource BodyTextBlockStyle}" />
            </StackPanel>
            <StackPanel Grid.Column="1">
              <TextBlock Text="Version" Style="{StaticResource CaptionTextBlockStyle}"
                         Foreground="{ThemeResource SystemControlForegroundBaseMediumBrush}" />
              <TextBlock x:Name="OptionsVersion" Style="{StaticResource BodyTextBlockStyle}" />
            </StackPanel>
          </Grid>
          <StackPanel>
            <TextBlock Text="Folder" Style="{StaticResource CaptionTextBlockStyle}"
                       Foreground="{ThemeResource SystemControlForegroundBaseMediumBrush}" />
            <TextBlock x:Name="OptionsFolder" Style="{StaticResource BodyTextBlockStyle}" TextWrapping="Wrap" />
          </StackPanel>
        </StackPanel>
        <ListView x:Name="OptionsItems" Grid.Row="3" SelectionMode="None" IsItemClickEnabled="True"
                  Margin="-12,0" VerticalAlignment="Top">
          <ListView.ItemContainerStyle>
            <Style TargetType="ListViewItem">
              <Setter Property="CornerRadius" Value="0" />
              <Setter Property="HorizontalContentAlignment" Value="Stretch" />
            </Style>
          </ListView.ItemContainerStyle>
        </ListView>
        <Border x:Name="OptionsHints" Grid.Row="4" Style="{StaticResource HintBarStyle}" />
      </Grid>
      <!-- A level below the options (Pipelines, Launch activity): its title and its list, without the game's details. -->
      <Grid x:Name="OptionsLevel" Visibility="Collapsed">
        <Grid.RowDefinitions>
          <RowDefinition Height="Auto" />
          <RowDefinition Height="*" />
          <RowDefinition Height="Auto" />
        </Grid.RowDefinitions>
        <TextBlock x:Name="OptionsLevelTitle" Style="{StaticResource SubtitleTextBlockStyle}" Margin="0,0,0,20" />
        <ListView x:Name="OptionsLevelItems" Grid.Row="1" SelectionMode="None" IsItemClickEnabled="True"
                  Margin="-12,0" VerticalAlignment="Top">
          <ListView.ItemContainerStyle>
            <Style TargetType="ListViewItem">
              <Setter Property="CornerRadius" Value="0" />
              <Setter Property="HorizontalContentAlignment" Value="Stretch" />
            </Style>
          </ListView.ItemContainerStyle>
        </ListView>
        <Border x:Name="OptionsLevelHints" Grid.Row="2" Style="{StaticResource HintBarStyle}" />
      </Grid>
      <!-- A note's full text (a card's link): its title, the text, and B to go back. -->
      <Grid x:Name="NoteText" Visibility="Collapsed">
        <Grid.RowDefinitions>
          <RowDefinition Height="Auto" />
          <RowDefinition Height="*" />
          <RowDefinition Height="Auto" />
        </Grid.RowDefinitions>
        <TextBlock x:Name="NoteTextTitle" Style="{StaticResource SubtitleTextBlockStyle}" TextWrapping="Wrap" Margin="0,0,0,16" />
        <ScrollViewer x:Name="NoteTextScroll" Grid.Row="1" IsTabStop="True" UseSystemFocusVisuals="False"
                      VerticalScrollMode="Enabled" VerticalScrollBarVisibility="Auto"
                      HorizontalScrollMode="Disabled" HorizontalScrollBarVisibility="Disabled">
          <StackPanel x:Name="NoteTextRows" Spacing="8" Padding="0,0,12,16" />
        </ScrollViewer>
        <Border x:Name="NoteTextHints" Grid.Row="2" Margin="0,16,0,0" Style="{StaticResource HintBarStyle}" />
      </Grid>
    </Grid>
    <Grid x:Name="Details" Visibility="Collapsed" Padding="48,40,48,32"
          Background="{ThemeResource SystemControlBackgroundChromeMediumLowBrush}">
      <Grid.RowDefinitions>
        <RowDefinition Height="Auto" />
        <RowDefinition Height="*" />
        <RowDefinition Height="Auto" />
      </Grid.RowDefinitions>
      <StackPanel Spacing="4" Margin="0,0,0,16">
        <TextBlock Text="Details" Style="{StaticResource PageTitleTextBlockStyle}" />
        <TextBlock x:Name="DetailsGame" Style="{StaticResource BodyTextBlockStyle}"
                   Foreground="{ThemeResource SystemControlForegroundBaseMediumBrush}" TextWrapping="Wrap" />
      </StackPanel>
      <ScrollViewer x:Name="DetailsScroll" Grid.Row="1" IsTabStop="True" UseSystemFocusVisuals="False"
                    VerticalScrollMode="Enabled" VerticalScrollBarVisibility="Auto"
                    HorizontalScrollMode="Disabled" HorizontalScrollBarVisibility="Disabled">
        <StackPanel x:Name="DetailsRows" Spacing="8" Padding="12,8,20,16" />
      </ScrollViewer>
      <Border x:Name="DetailsHints" Grid.Row="2" Margin="0,16,0,0" Style="{StaticResource HintBarStyle}" />
    </Grid>
  </Grid>
</Grid>)xaml";

struct Launcher {
	LauncherActions                          actions;
	std::vector<GameEntry>                   games;
	winrt::Windows::UI::Core::CoreDispatcher dispatcher {nullptr};
	xaml::Controls::Image                    backdrops[2] {nullptr, nullptr};
	int                                      front = 0;
	uint32_t                                 selection = 0;
	size_t                                   selected  = 0;
	xaml::Controls::TextBlock                title {nullptr};
	xaml::Controls::StackPanel               title_badges {nullptr};
	xaml::Controls::StackPanel               covers {nullptr};
	xaml::Controls::Grid                     page {nullptr};
	xaml::Controls::Button                   settings_button {nullptr};
	xaml::Controls::TextBlock                controller_count {nullptr}; // the controller button's text (CountControllers)
	// The notes above the games (AddNote): their row, the cards, and the cards' controls in D-pad order (LinkNotes).
	xaml::Controls::ScrollViewer             notes_row {nullptr};
	xaml::Controls::StackPanel               notes {nullptr};
	std::vector<xaml::Controls::Control>     note_controls;
	// While the folders' card shows: its timer and whether a check runs (RecheckFolders).
	xaml::DispatcherTimer                    folders_timer {nullptr};
	bool                                     folders_checking  = false;
	bool                                     gone              = false; // another page replaced this one
	bool                                     home_screen_music = true;  // the settings page's Home screen music, when the page was made
	// The options of the game at options_index, while open.
	xaml::FrameworkElement       options {nullptr};
	xaml::FrameworkElement       options_panel {nullptr};
	xaml::FrameworkElement       options_main {nullptr};
	xaml::Controls::ListView     options_items {nullptr};
	xaml::Controls::TextBlock    pipelines_value {nullptr};
	xaml::Controls::TextBlock    shaders_value {nullptr}; // the game's compiled shaders: their size, or None
	// The activities of the game whose options are open (Launch activity...), once read: nothing when the game doesn't take the intent.
	std::optional<std::vector<std::string>> activities;
	bool                                    activities_read = false;
	// A level below the options (Pipelines, Launch activity) and the entry that opened it.
	xaml::FrameworkElement       level {nullptr};
	xaml::Controls::TextBlock    level_title {nullptr};
	xaml::Controls::ListView     level_items {nullptr};
	xaml::Controls::Border       level_hints {nullptr};
	const wchar_t*               level_from = nullptr;
	// A note's full text in the options' panel (a card's link), and that link, for B.
	xaml::FrameworkElement                   note_text {nullptr};
	xaml::Controls::TextBlock                note_text_title {nullptr};
	xaml::Controls::ScrollViewer             note_text_scroll {nullptr};
	xaml::Controls::StackPanel               note_text_rows {nullptr};
	winrt::weak_ref<xaml::Controls::Control> note_return;
	xaml::FrameworkElement       details {nullptr};
	xaml::Controls::ScrollViewer details_scroll {nullptr};
	xaml::Controls::StackPanel   details_rows {nullptr};
	xaml::Controls::TextBlock    details_game {nullptr};
	size_t                       options_index = 0;
	uint32_t                     options_request = 0;
	uint32_t                     details_request = 0;
};

// The options' entries, by their text (an entry's Tag).
constexpr wchar_t OPTION_PIPELINES[] = L"Pipelines";
constexpr wchar_t OPTION_PLAY[]      = L"Play";
constexpr wchar_t OPTION_ACTIVITY[]  = L"Launch activity...";
constexpr wchar_t OPTION_DETAILS[]   = L"Details";
constexpr wchar_t OPTION_CHEATS[]    = L"Cheats";
constexpr wchar_t OPTION_HIDE[]      = L"Hide game";
constexpr wchar_t OPTION_SHADERS[]   = L"Delete compiled shaders";

// A game's compiled shaders and pipelines: the compiled shader files named after its title ID.
std::vector<std::filesystem::path> GameShaderFiles(const GameEntry& game) {
	std::vector<std::filesystem::path> files;
	if (game.title_id.empty()) {
		return files;
	}
	const auto prefix = winrt::to_hstring(game.title_id + ".");
	for (auto& file: CompiledShaderFiles(LoadSettings())) {
		if (file.filename().wstring().starts_with(prefix.c_str())) {
			files.push_back(std::move(file));
		}
	}
	return files;
}

// Their size for the options' entry, to a tenth of a MB ("1.2 MB", at least 0.1 MB), or None.
winrt::hstring GameShadersText(const GameEntry& game) {
	uint64_t bytes = 0;
	for (const auto& file: GameShaderFiles(game)) {
		std::error_code error;
		const auto      size = std::filesystem::file_size(file, error);
		bytes += error ? 0 : size;
	}
	if (bytes == 0) {
		return L"None";
	}
	wchar_t text[32] {};
	std::swprintf(text, std::size(text), L"%.1f MB", std::max(0.1, static_cast<double>(bytes) / (1024.0 * 1024.0)));
	return text;
}

// Deletes the game's compiled shaders once the player confirms (Cancel has the focus); the game builds them again on its next start.
winrt::fire_and_forget DeleteGameShaders(std::shared_ptr<Launcher> launcher, GameEntry game) {
	if (GameShaderFiles(game).empty()) {
		co_return;
	}
	xaml::Controls::ContentDialog dialog;
	dialog.Title(winrt::box_value(L"Delete compiled shaders?"));
	dialog.Content(winrt::box_value(winrt::hstring(std::wstring(L"This deletes the compiled shaders of ") + std::wstring(winrt::to_hstring(game.name)) +
	                                               L". The game builds them again on its next start.")));
	dialog.PrimaryButtonText(L"Delete");
	dialog.CloseButtonText(L"Cancel");
	dialog.DefaultButton(xaml::Controls::ContentDialogButton::Close);
	if (co_await dialog.ShowAsync() != xaml::Controls::ContentDialogResult::Primary) {
		co_return;
	}
	for (const auto& file: GameShaderFiles(game)) {
		std::error_code error;
		std::filesystem::remove(file, error);
	}
	launcher->shaders_value.Text(GameShadersText(game));
}

struct PipelineChoice {
	PipelineMode   mode;
	const wchar_t* name;
	const wchar_t* text;
};
constexpr PipelineChoice PIPELINE_CHOICES[] = {
    {PipelineMode::WhenNeeded, L"Build when needed", L"The game starts at once."},
    {PipelineMode::Alongside, L"Build known ones alongside", L"Starts at once, builds the pipelines of earlier runs meanwhile."},
    {PipelineMode::First, L"Build known ones first", L"Builds the pipelines of earlier runs, then starts the game."},
};

const wchar_t* PipelineModeName(PipelineMode mode) {
	for (const auto& choice: PIPELINE_CHOICES) {
		if (choice.mode == mode) {
			return choice.name;
		}
	}
	return PIPELINE_CHOICES[0].name;
}

// Starts `game` in the pipeline mode of the game options (A on a cover, Play, an activity).
void Play(const Launcher& launcher, const GameEntry& game, const std::string& activity = {}) {
	RequestLibraryPipelines();
	launcher.actions.play(game, activity);
}

bool OptionsOpen(const Launcher& launcher) {
	return launcher.options.Visibility() == xaml::Visibility::Visible;
}

struct DetailRow {
	std::wstring label;
	std::wstring value;
};

using GameManifest = nlohmann::ordered_json;

std::wstring FirmwareVersion(std::wstring encoded) {
	// Same decimal digits as the desktop launcher's firmware column.
	if (encoded.size() != 18 || (encoded[1] != L'x' && encoded[1] != L'X') || encoded[0] != L'0' ||
	    encoded.find_first_not_of(L"0123456789", 2) < 8 ||
	    encoded.find_first_not_of(L"0123456789abcdefABCDEF", 8) != std::wstring::npos) {
		return encoded;
	}
	const auto major = encoded.substr(encoded[2] == L'0' ? 3 : 2, encoded[2] == L'0' ? 1 : 2);
	auto version = major + L"." + encoded.substr(4, 2);
	if (encoded.compare(6, 2, L"00") != 0) {
		version += L"." + encoded.substr(6, 2);
	}
	return version;
}

// Keep each value on its own row, including members of nested objects and arrays.
void AppendMetadataRows(std::vector<DetailRow>& rows, std::wstring label, const GameManifest& value, size_t depth = 0) {
	if (value.is_structured()) {
		if (value.empty() || depth == 32) {
			rows.push_back({std::move(label), value.empty() ? L"Empty" : L"Additional nested fields"});
			return;
		}
		for (auto item = value.begin(); item != value.end(); ++item) {
			const auto key = value.is_object() ? std::wstring(winrt::to_hstring(item.key()).c_str())
			                                   : std::to_wstring(item - value.begin() + 1);
			AppendMetadataRows(rows, label + L" / " + key, *item, depth + 1);
		}
		return;
	}
	std::wstring text;
	if (value.is_string()) {
		text = winrt::to_hstring(value.get_ref<const std::string&>()).c_str();
		if (text.empty()) {
			text = L"Empty";
		}
	} else if (value.is_boolean()) {
		text = value.get<bool>() ? L"Yes" : L"No";
	} else if (value.is_null()) {
		text = L"None";
	} else {
		text = winrt::to_hstring(value.dump()).c_str();
	}
	rows.push_back({std::move(label), std::move(text)});
}

std::vector<DetailRow> ReadDetails(const GameEntry& game) {
	std::vector<DetailRow> rows;
	const auto text = ReadGameText(game.folder / L"sce_sys" / L"param.json");
	const auto manifest = text ? GameManifest::parse(*text, nullptr, false) : GameManifest {};
	const auto field = [&](const char* key) -> std::wstring {
		const auto value = manifest.find(key);
		return value != manifest.end() && value->is_string() ? winrt::to_hstring(value->get_ref<const std::string&>()).c_str() : L"";
	};

	if (manifest.is_object()) {
		const auto flags = [&](const char* key) -> std::optional<uint32_t> {
			const auto value = manifest.find(key);
			if (value == manifest.end() || !value->is_number_integer()) {
				return std::nullopt;
			}
			return value->get<uint32_t>();
		};
		// The known feature bits of attribute, attribute3 and attribute4 (psdevwiki's param.json page and comparisons of games' files; the
		// PS5 Pro bit is also the desktop launcher's), shown whether or not KytyPS5 uses the feature. Their raw values are among the metadata
		// below.
		const auto attribute  = flags("attribute");
		const auto attribute3 = flags("attribute3");
		const auto attribute4 = flags("attribute4");
		const auto has        = [](const std::optional<uint32_t>& value, uint32_t bit) { return value && (*value & (1u << bit)) != 0; };
		const auto supported  = [&](const std::optional<uint32_t>& value, uint32_t bit) -> std::wstring {
			return !value ? L"Unknown" : has(value, bit) ? L"Supported" : L"Not supported";
		};
		rows.push_back({L"Features", {}});
		rows.push_back({L"HDR", supported(attribute, 29)});
		rows.push_back({L"120 Hz", supported(attribute3, 6)});
		rows.push_back({L"VRR", !attribute3                                                         ? L"Unknown"
		                        : has(attribute3, 18) && has(attribute3, 19) && has(attribute3, 20) ? L"Turned off by the game"
		                        : has(attribute3, 19)                                               ? L"Supported, needed for its 120 Hz mode"
		                        : has(attribute3, 18)                                               ? L"Supported"
		                                                                                            : L"Not supported"});
		rows.push_back({L"PS5 Pro mode", supported(attribute3, 22)});
		rows.push_back({L"PS5 Pro 8K", supported(attribute3, 23)});
		if (const auto psml = manifest.find("psml"); psml != manifest.end() && psml->is_object()) {
			const auto version = psml->find("mfsrVersion");
			if (version != psml->end() && version->is_string() && !version->get_ref<const std::string&>().empty()) {
				rows.push_back({L"PSML version", winrt::to_hstring(version->get_ref<const std::string&>()).c_str()});
			}
		}
		rows.push_back({L"PS VR2", !attribute3 ? L"Unknown" : has(attribute3, 11) ? L"Required" : has(attribute3, 10) ? L"Supported" : L"Not supported"});
		rows.push_back({L"Power Saver", supported(attribute4, 0)});
		rows.push_back({L"Suspends when its user signs out", !attribute ? L"Unknown" : has(attribute, 0) ? L"Yes" : L"No"});
	}

	rows.push_back({L"Game information", {}});
	const auto title_id = field("titleId");
	auto version = field("appVersion");
	if (version.empty()) {
		version = field("contentVersion");
	}
	const auto saved = [](const std::string& value) -> std::wstring {
		return value.empty() ? L"Unknown" : winrt::to_hstring(value).c_str();
	};
	rows.push_back({L"Title ID", title_id.empty() ? saved(game.title_id) : title_id});
	rows.push_back({L"Version", version.empty() ? saved(game.version) : version});
	if (const auto firmware = field("requiredSystemSoftwareVersion"); !firmware.empty()) {
		rows.push_back({L"Required PS5 system software", FirmwareVersion(firmware)});
	}
	if (auto content = field("contentId"); !content.empty()) {
		rows.push_back({L"Content ID", std::move(content)});
	}
	rows.push_back({L"Folder or archive", std::filesystem::path(game.folder).make_preferred().wstring()});
	if (!manifest.is_object()) {
		rows.push_back({L"Game metadata", text ? L"sce_sys/param.json is invalid." : L"Could not read sce_sys/param.json."});
		return rows;
	}

	rows.push_back({L"Additional metadata", {}});
	for (const auto& [key, value]: manifest.items()) {
		if (key == "titleId" || key == "appVersion" || key == "contentId" ||
		    (key == "contentVersion" && value.is_string() && version == winrt::to_hstring(value.get_ref<const std::string&>()).c_str())) {
			continue;
		}
		AppendMetadataRows(rows, winrt::to_hstring(key).c_str(), value);
	}
	return rows;
}

void AddDetailRow(const xaml::Controls::StackPanel& rows, const DetailRow& detail) {
	const auto resources = xaml::Application::Current().Resources();
	const auto style = [&](const wchar_t* key) { return resources.Lookup(winrt::box_value(key)).as<xaml::Style>(); };
	xaml::Controls::TextBlock label;
	label.Text(detail.label);
	label.TextWrapping(xaml::TextWrapping::Wrap);
	if (detail.value.empty()) {
		label.Style(style(L"SubtitleTextBlockStyle"));
		label.Margin(xaml::ThicknessHelper::FromLengths(0, 10, 0, 2));
		rows.Children().Append(label);
		return;
	}

	label.Style(style(L"BodyTextBlockStyle"));
	label.Foreground(resources.Lookup(winrt::box_value(L"SystemControlForegroundBaseMediumBrush")).as<xaml::Media::Brush>());
	xaml::Controls::TextBlock value;
	value.Text(detail.value);
	value.TextWrapping(xaml::TextWrapping::Wrap);
	value.Style(style(L"BodyTextBlockStyle"));

	xaml::Controls::Grid row;
	row.ColumnSpacing(16);
	for (double width: {1.0, 2.0}) {
		xaml::Controls::ColumnDefinition column;
		column.Width(xaml::GridLengthHelper::FromValueAndType(width, xaml::GridUnitType::Star));
		row.ColumnDefinitions().Append(column);
	}
	xaml::Controls::Grid::SetColumn(value, 1);
	row.Children().Append(label);
	row.Children().Append(value);
	rows.Children().Append(row);
}

winrt::fire_and_forget LoadDetails(std::shared_ptr<Launcher> launcher, GameEntry game, uint32_t request) {
	co_await winrt::resume_background();
	const auto rows = ReadDetails(game);
	co_await winrt::resume_foreground(launcher->dispatcher);
	if (request != launcher->details_request) {
		co_return;
	}
	launcher->details_rows.Children().Clear();
	for (const auto& row: rows) {
		AddDetailRow(launcher->details_rows, row);
	}
}

void OpenDetails(const std::shared_ptr<Launcher>& launcher, const GameEntry& game) {
	launcher->details_game.Text(winrt::to_hstring(game.name));
	launcher->details_rows.Children().Clear();
	AddDetailRow(launcher->details_rows, {L"Reading game metadata…", {}});
	launcher->details.Visibility(xaml::Visibility::Visible);
	launcher->options_panel.Visibility(xaml::Visibility::Collapsed);
	launcher->details.UpdateLayout();
	launcher->details_scroll.ChangeView(nullptr, 0.0, nullptr, true);
	launcher->details_scroll.Focus(xaml::FocusState::Keyboard);
	LoadDetails(launcher, game, ++launcher->details_request);
}

// An entry's Tag: the option it is (its text), the pipeline mode (as a number) or the activity.
winrt::Windows::Foundation::IInspectable EntryTag(winrt::Windows::Foundation::IInspectable const& entry) {
	const auto element = entry.try_as<xaml::FrameworkElement>();
	return element != nullptr ? element.Tag() : nullptr;
}

// Focuses the entry of `list` whose Tag is `tag`.
void FocusEntry(const xaml::Controls::ListView& list, winrt::hstring const& tag) {
	for (const auto& entry: list.Items()) {
		if (winrt::unbox_value_or<winrt::hstring>(EntryTag(entry), L"") == tag) {
			if (auto item = list.ContainerFromItem(entry).try_as<xaml::Controls::Control>()) {
				item.Focus(xaml::FocusState::Keyboard);
			}
			return;
		}
	}
}

// An entry of the options: its text, and on the right what it is set to (`value`, for Pipelines).
xaml::Controls::Grid OptionEntry(const wchar_t* option, xaml::Controls::TextBlock* value = nullptr) {
	xaml::Controls::Grid entry;
	entry.Tag(winrt::box_value(winrt::hstring(option)));
	entry.ColumnSpacing(12);
	for (const auto width: {xaml::GridLengthHelper::FromValueAndType(1.0, xaml::GridUnitType::Star), xaml::GridLengthHelper::Auto()}) {
		xaml::Controls::ColumnDefinition column;
		column.Width(width);
		entry.ColumnDefinitions().Append(column);
	}
	xaml::Controls::TextBlock text;
	text.Text(option);
	text.TextTrimming(xaml::TextTrimming::CharacterEllipsis);
	entry.Children().Append(text);
	if (value != nullptr) {
		xaml::Controls::TextBlock shown;
		shown.Foreground(xaml::Application::Current().Resources().Lookup(winrt::box_value(L"SystemControlForegroundBaseMediumBrush")).as<xaml::Media::Brush>());
		xaml::Controls::Grid::SetColumn(shown, 1);
		entry.Children().Append(shown);
		*value = shown;
	}
	return entry;
}

// The line between Play's entries and the others: not an entry, focus passes over it.
xaml::Controls::ListViewItem OptionsLine() {
	xaml::Controls::ListViewItem item;
	item.IsEnabled(false);
	item.IsTabStop(false);
	item.MinHeight(0);
	item.Height(13);
	item.HorizontalContentAlignment(xaml::HorizontalAlignment::Stretch);
	xaml::Shapes::Rectangle line;
	line.Height(1);
	line.Fill(xaml::Application::Current().Resources().Lookup(winrt::box_value(L"SystemControlForegroundBaseLowBrush")).as<xaml::Media::Brush>());
	line.VerticalAlignment(xaml::VerticalAlignment::Center);
	item.Content(line);
	return item;
}

// The activities a game can start in, as upstream's launcher finds them: its param.json permits the launchActivity game intent, and the IDs
// come from the activity enums of its UDS package. Nothing when the game doesn't take that intent.
std::optional<std::vector<std::string>> ReadActivities(const GameEntry& game) {
	const auto text     = ReadGameText(game.folder / L"sce_sys" / L"param.json");
	const auto manifest = text ? GameManifest::parse(*text, nullptr, false) : GameManifest {};
	const auto intent   = manifest.is_object() ? manifest.find("gameIntent") : manifest.end();
	if (intent == manifest.end() || !intent->is_object()) {
		return std::nullopt;
	}
	const auto permitted = intent->find("permittedIntents");
	if (permitted == intent->end() || !permitted->is_array() ||
	    !std::any_of(permitted->begin(), permitted->end(), [](const GameManifest& entry) {
		    const auto type = entry.is_object() ? entry.find("intentType") : entry.end();
		    return type != entry.end() && type->is_string() && type->get_ref<const std::string&>() == "launchActivity";
	    })) {
		return std::nullopt;
	}
	const auto inner = Common::Trophies::UdsPackagePath(0);
	const auto ids   = Common::Trophies::LoadActivityIds(IsArchivePath(game.folder) ? Common::MakeArchivePath(game.folder, inner) : game.folder / inner);
	return std::vector<std::string>(ids.begin(), ids.end());
}

// Launch activity...'s level: the game's activities, or a line saying why there are none (not an activity: no Tag, selecting it does
// nothing).
void FillActivities(const std::shared_ptr<Launcher>& launcher) {
	auto items = launcher->level_items.Items();
	items.Clear();
	const auto line = [&](const wchar_t* text) {
		xaml::Controls::TextBlock entry;
		entry.Text(text);
		entry.TextWrapping(xaml::TextWrapping::Wrap);
		items.Append(entry);
	};
	if (!launcher->activities_read) {
		line(L"Reading the game's activities…");
	} else if (!launcher->activities) {
		line(L"The game can't be started in an activity.");
	} else if (launcher->activities->empty()) {
		line(L"The game lists no activities.");
	} else {
		for (const auto& id: *launcher->activities) {
			xaml::Controls::TextBlock entry;
			entry.Text(winrt::to_hstring(id));
			entry.Tag(winrt::box_value(winrt::to_hstring(id)));
			items.Append(entry);
		}
		SetHints(launcher->level_hints, {{XboxButton::A, L"Play"}, {XboxButton::B, L"Back"}});
		return;
	}
	SetHints(launcher->level_hints, {{XboxButton::B, L"Back"}});
}

// Reads the game's activities for Launch activity...; shows them at once when its level is open.
winrt::fire_and_forget LoadActivities(std::shared_ptr<Launcher> launcher, GameEntry game, uint32_t request) {
	co_await winrt::resume_background();
	auto activities = ReadActivities(game);
	co_await winrt::resume_foreground(launcher->dispatcher);
	if (request != launcher->options_request) {
		co_return;
	}
	launcher->activities      = std::move(activities);
	launcher->activities_read = true;
	if (launcher->level.Visibility() == xaml::Visibility::Visible && launcher->level_from == OPTION_ACTIVITY) {
		FillActivities(launcher);
		launcher->level.UpdateLayout();
		if (auto item = launcher->level_items.ContainerFromIndex(0).try_as<xaml::Controls::Control>()) {
			item.Focus(xaml::FocusState::Keyboard);
		}
	}
}

void CloseDetails(const std::shared_ptr<Launcher>& launcher) {
	++launcher->details_request;
	launcher->details.Visibility(xaml::Visibility::Collapsed);
	launcher->options_panel.Visibility(xaml::Visibility::Visible);
	launcher->options_panel.UpdateLayout();
	FocusEntry(launcher->options_items, OPTION_DETAILS);
}

// Shows the level below the options with `title` and the entries and hints already set; focuses the entry at `focus`.
void OpenLevel(const std::shared_ptr<Launcher>& launcher, const wchar_t* from, const wchar_t* title, uint32_t focus) {
	launcher->level_from = from;
	launcher->level_title.Text(title);
	launcher->options_main.Visibility(xaml::Visibility::Collapsed);
	launcher->level.Visibility(xaml::Visibility::Visible);
	launcher->level.UpdateLayout();
	if (auto item = launcher->level_items.ContainerFromIndex(focus).try_as<xaml::Controls::Control>()) {
		item.Focus(xaml::FocusState::Keyboard);
	}
}

// Back to the options, at the entry with `focus`.
void CloseLevel(const std::shared_ptr<Launcher>& launcher, const wchar_t* focus) {
	launcher->level.Visibility(xaml::Visibility::Collapsed);
	launcher->options_main.Visibility(xaml::Visibility::Visible);
	launcher->options_main.UpdateLayout();
	FocusEntry(launcher->options_items, focus);
}

// The pipeline modes, each with what it does; a tick at the current one.
void OpenPipelines(const std::shared_ptr<Launcher>& launcher) {
	const auto resources = xaml::Application::Current().Resources();
	const auto current   = LibraryPipelineMode();
	auto       items     = launcher->level_items.Items();
	items.Clear();
	uint32_t focus = 0;
	for (const auto& choice: PIPELINE_CHOICES) {
		xaml::Controls::Grid entry;
		entry.Tag(winrt::box_value(static_cast<int32_t>(choice.mode)));
		entry.ColumnSpacing(12);
		entry.Padding({0, 6, 0, 6});
		for (const auto width: {xaml::GridLengthHelper::FromValueAndType(1.0, xaml::GridUnitType::Star), xaml::GridLengthHelper::Auto()}) {
			xaml::Controls::ColumnDefinition column;
			column.Width(width);
			entry.ColumnDefinitions().Append(column);
		}
		xaml::Controls::StackPanel texts;
		xaml::Controls::TextBlock  name;
		name.Text(choice.name);
		xaml::Controls::TextBlock text;
		text.Text(choice.text);
		text.Style(resources.Lookup(winrt::box_value(L"CaptionTextBlockStyle")).as<xaml::Style>());
		text.Foreground(resources.Lookup(winrt::box_value(L"SystemControlForegroundBaseMediumBrush")).as<xaml::Media::Brush>());
		text.TextWrapping(xaml::TextWrapping::Wrap);
		texts.Children().Append(name);
		texts.Children().Append(text);
		entry.Children().Append(texts);
		if (choice.mode == current) {
			xaml::Controls::SymbolIcon tick(xaml::Controls::Symbol::Accept);
			tick.VerticalAlignment(xaml::VerticalAlignment::Center);
			xaml::Controls::Grid::SetColumn(tick, 1);
			entry.Children().Append(tick);
			focus = items.Size();
		}
		items.Append(entry);
	}
	SetHints(launcher->level_hints, {{XboxButton::A, L"Select"}, {XboxButton::B, L"Back"}});
	OpenLevel(launcher, OPTION_PIPELINES, OPTION_PIPELINES, focus);
}

// The game's activities; selecting one starts the game in it.
void OpenActivities(const std::shared_ptr<Launcher>& launcher) {
	FillActivities(launcher);
	OpenLevel(launcher, OPTION_ACTIVITY, L"Launch activity", 0);
}

void CloseOptions(const std::shared_ptr<Launcher>& launcher) {
	++launcher->options_request;
	launcher->options.Visibility(xaml::Visibility::Collapsed);
	launcher->covers.Children()
	    .GetAt(static_cast<uint32_t>(launcher->options_index))
	    .as<xaml::Controls::Control>()
	    .Focus(xaml::FocusState::Keyboard);
}

void OpenOptions(const std::shared_ptr<Launcher>& launcher, size_t index) {
	const auto& game        = launcher->games[index];
	const auto  find        = [&](const wchar_t* name) {
        return launcher->options.FindName(name).as<xaml::Controls::TextBlock>();
	};
	const auto  or_unknown  = [](const std::string& text) {
        return text.empty() ? winrt::hstring(L"Unknown") : winrt::to_hstring(text);
	};
	launcher->options_index = index;
	find(L"OptionsTitle").Text(winrt::to_hstring(game.name));
	find(L"OptionsTitleId").Text(or_unknown(game.title_id));
	find(L"OptionsVersion").Text(or_unknown(game.version));
	auto folder = game.folder;
	find(L"OptionsFolder").Text(folder.make_preferred().wstring());
	launcher->pipelines_value.Text(PipelineModeName(LibraryPipelineMode()));
	launcher->shaders_value.Text(GameShadersText(game));
	launcher->activities.reset();
	launcher->activities_read = false;
	LoadActivities(launcher, game, ++launcher->options_request);
	launcher->level.Visibility(xaml::Visibility::Collapsed);
	launcher->note_text.Visibility(xaml::Visibility::Collapsed);
	launcher->options_main.Visibility(xaml::Visibility::Visible);
	launcher->options.Visibility(xaml::Visibility::Visible);
	launcher->options.UpdateLayout();
	FocusEntry(launcher->options_items, OPTION_PLAY);
}

xaml::UIElement CreatePage(LauncherActions actions, bool scan, std::optional<size_t> select, const std::filesystem::path& select_game = {});

// Fades to the background of the game selected now; waits a moment first, so moving quickly
// along the row doesn't load every background on the way.
winrt::fire_and_forget ShowBackdrop(std::shared_ptr<Launcher> launcher, uint32_t selection,
                                    std::filesystem::path path) {
	co_await winrt::resume_after(std::chrono::milliseconds(120));
	co_await winrt::resume_foreground(launcher->dispatcher);
	if (selection != launcher->selection) {
		co_return;
	}
	auto bitmap = co_await LoadImageAsync(launcher->dispatcher, path, BACKDROP_WIDTH);
	if (selection != launcher->selection) {
		co_return;
	}
	auto& shown  = launcher->backdrops[launcher->front];
	auto& hidden = launcher->backdrops[1 - launcher->front];
	hidden.Source(bitmap);
	hidden.Opacity(bitmap != nullptr ? 1.0 : 0.0);
	shown.Opacity(0.0);
	launcher->front = 1 - launcher->front;
}

// A badge after the selected game's name: its text in the outline's color, or dark on a filled one.
xaml::Controls::Border Badge(const wchar_t* text, winrt::Windows::UI::Color outline, winrt::Windows::UI::Color color, bool filled) {
	xaml::Controls::TextBlock label;
	label.Text(text);
	label.FontSize(14);
	label.FontWeight(winrt::Windows::UI::Text::FontWeights::SemiBold());
	label.Foreground(xaml::Media::SolidColorBrush(filled ? winrt::Windows::UI::Color {255, 0x0B, 0x0E, 0x14} : color));
	xaml::Controls::Border badge;
	badge.Child(label);
	badge.Padding({8, 3, 8, 3});
	badge.CornerRadius({4, 4, 4, 4});
	badge.BorderThickness({1, 1, 1, 1});
	badge.BorderBrush(xaml::Media::SolidColorBrush(outline));
	if (filled) {
		badge.Background(xaml::Media::SolidColorBrush(outline));
	}
	return badge;
}

// The badges of `game`: PRO (PS5 Pro), and VR (PS VR2; VR ONLY when the game needs the headset).
void ShowBadges(const std::shared_ptr<Launcher>& launcher, const GameEntry& game) {
	auto badges = launcher->title_badges.Children();
	badges.Clear();
	const winrt::Windows::UI::Color gold {255, 0xD9, 0xB4, 0x5A};
	const winrt::Windows::UI::Color gold_text {255, 0xF0, 0xD4, 0x8A};
	const winrt::Windows::UI::Color blue {255, 0x8F, 0xA3, 0xC7};
	const winrt::Windows::UI::Color blue_text {255, 0xC9, 0xD6, 0xF0};
	if ((game.attribute3 & GameFeature::Ps5Pro) != 0) {
		badges.Append(Badge(L"PRO", gold, gold_text, false));
	}
	if ((game.attribute3 & GameFeature::PsVr2Needed) != 0) {
		badges.Append(Badge(L"VR ONLY", blue, blue_text, true));
	} else if ((game.attribute3 & GameFeature::PsVr2) != 0) {
		badges.Append(Badge(L"VR", blue, blue_text, false));
	}
}

// D-pad down from the settings button and from the notes' controls: the notes' first control, the selected cover.
void LinkDown(const std::shared_ptr<Launcher>& launcher) {
	const auto covers = launcher->covers.Children();
	const auto cover  = launcher->selected < covers.Size() ? covers.GetAt(static_cast<uint32_t>(launcher->selected)) : nullptr;
	if (launcher->note_controls.empty()) {
		launcher->settings_button.XYFocusDown(cover);
		return;
	}
	launcher->settings_button.XYFocusDown(launcher->note_controls.front());
	for (const auto& control: launcher->note_controls) {
		control.XYFocusDown(cover);
	}
}

void Select(const std::shared_ptr<Launcher>& launcher, size_t index) {
	launcher->selected = index;
	LinkDown(launcher);
	const auto& game   = launcher->games[index];
	launcher->title.Text(winrt::to_hstring(game.name));
	ShowBadges(launcher, game);
	ShowBackdrop(launcher, ++launcher->selection, BackdropImage(game.folder));
	if (launcher->home_screen_music) {
		TitleMusic::Play(game);
	}
}

winrt::fire_and_forget ShowCover(xaml::Controls::Border cover, std::filesystem::path path) {
	auto bitmap = co_await LoadImageAsync(cover.Dispatcher(), path, COVER_WIDTH);
	if (bitmap != nullptr) {
		xaml::Media::ImageBrush brush;
		brush.ImageSource(bitmap);
		brush.Stretch(xaml::Media::Stretch::UniformToFill);
		cover.Background(brush);
		cover.Child(nullptr);
	}
}

// A cover tile: the game's icon0, or its name until (or unless) that loads.
xaml::Controls::Button CreateCover(const std::shared_ptr<Launcher>& launcher, size_t index,
                                   xaml::Style const& style) {
	const auto& game = launcher->games[index];

	xaml::Controls::TextBlock name;
	name.Text(winrt::to_hstring(game.name));
	name.TextWrapping(xaml::TextWrapping::WrapWholeWords);
	name.TextAlignment(xaml::TextAlignment::Center);
	name.VerticalAlignment(xaml::VerticalAlignment::Center);
	name.Margin({6, 6, 6, 6});
	name.FontSize(12);
	name.MaxLines(4);
	name.TextTrimming(xaml::TextTrimming::CharacterEllipsis);

	xaml::Controls::Border cover;
	cover.CornerRadius({4, 4, 4, 4});
	cover.Background(xaml::Media::SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(0xFF, 0x1C, 0x23, 0x30)));
	cover.Child(name);
	ShowCover(cover, CoverImage(game.folder));

	xaml::Controls::Button button;
	button.Style(style);
	button.Content(cover);
	button.GotFocus([launcher, index](auto const&, auto const&) { Select(launcher, index); });
	button.XYFocusUp(launcher->settings_button);
	// The mouse selects what it moves over; not when the row scrolls under a resting cursor.
	button.PointerMoved([](auto const& sender, auto const&) {
		auto tile = sender.template as<xaml::Controls::Button>();
		if (tile.FocusState() == xaml::FocusState::Unfocused) {
			tile.Focus(xaml::FocusState::Pointer);
		}
	});
	button.Click([launcher, index](auto const&, auto const&) {
		Play(*launcher, launcher->games[index]);
	});

	// The game's options, from the Menu button, a right click or the context menu key.
	button.ContextRequested([launcher, index](auto const&, xaml::Input::ContextRequestedEventArgs const& args) {
		args.Handled(true);
		OpenOptions(launcher, index);
	});
	return button;
}

// Controller and keyboard navigation starts from the focused cover. When none has focus (the
// mouse took it, or the window was inactive), gives it back to the selected one.
bool EnsureCoverFocus(const std::shared_ptr<Launcher>& launcher) {
	// A game's open options have the focus for their own navigation.
	if (launcher->games.empty() || OptionsOpen(*launcher)) {
		return false;
	}
	for (auto element = xaml::Input::FocusManager::GetFocusedElement().try_as<xaml::DependencyObject>();
	     element != nullptr; element = xaml::Media::VisualTreeHelper::GetParent(element)) {
		if (element == launcher->page) {
			return false;
		}
	}
	launcher->covers.Children()
	    .GetAt(static_cast<uint32_t>(launcher->selected))
	    .as<xaml::Controls::Control>()
	    .Focus(xaml::FocusState::Keyboard);
	return true;
}

// The controller button's text: how many controllers are connected.
void CountControllers(const std::shared_ptr<Launcher>& launcher) {
	const auto count = ConnectedControllers().size();
	const auto text  = count == 0   ? winrt::hstring(L"No controller")
	                   : count == 1 ? winrt::hstring(L"1 controller")
	                                : winrt::to_hstring(static_cast<uint64_t>(count)) + L" controllers";
	if (launcher->controller_count.Text() != text) {
		launcher->controller_count.Text(text);
	}
}

// The app's version, "1.1.26338.1546"; empty without a package.
std::string AppVersion() {
	try {
		const auto number = winrt::Windows::ApplicationModel::Package::Current().Id().Version();
		return std::to_string(number.Major) + "." + std::to_string(number.Minor) + "." + std::to_string(number.Build) + "." +
		       std::to_string(number.Revision);
	} catch (winrt::hresult_error const&) {
		return {};
	}
}

// The control named `name` in `root`'s visual tree (a part of a control's template), or nullptr.
xaml::Controls::Control FindTemplatePart(const xaml::DependencyObject& root, std::wstring_view name) {
	const auto count = xaml::Media::VisualTreeHelper::GetChildrenCount(root);
	for (int32_t index = 0; index < count; index++) {
		const auto child = xaml::Media::VisualTreeHelper::GetChild(root, index);
		if (const auto control = child.try_as<xaml::Controls::Control>(); control != nullptr && control.Name() == name) {
			return control;
		}
		if (auto found = FindTemplatePart(child, name); found != nullptr) {
			return found;
		}
	}
	return nullptr;
}

void FocusSelectedCover(const std::shared_ptr<Launcher>& launcher) {
	if (launcher->selected < launcher->covers.Children().Size()) {
		launcher->covers.Children().GetAt(static_cast<uint32_t>(launcher->selected)).as<xaml::Controls::Control>().Focus(xaml::FocusState::Programmatic);
	}
}

namespace muxc = winrt::Microsoft::UI::Xaml::Controls;

// A note card's size: two fit on the screen beside each other and the next shows at its edge, as the Controllers' cards; one height for all, for
// a title, three lines of message and the action (NoteCardStyle). Their texts are short (Fluent's message bar: up to two lines of about 100
// characters); a longer one opens from the card's link.
constexpr double NOTE_WIDTH  = 400;
constexpr double NOTE_HEIGHT = 172;

// A card's controls, in D-pad order: its action (a button or a link), then its close button.
std::vector<xaml::Controls::Control> NoteControls(const muxc::InfoBar& card) {
	std::vector<xaml::Controls::Control> controls;
	if (const auto action = card.ActionButton(); action != nullptr) {
		controls.push_back(action);
	}
	if (card.IsClosable()) {
		if (const auto close = FindTemplatePart(card, L"CloseButton"); close != nullptr) {
			controls.push_back(close);
		}
	}
	return controls;
}

// The notes' D-pad links: up from the covers to the first card's first control, left and right through the cards' controls in turn (at the
// row's ends the focus stays), up from them to the settings button and down to the selected cover. Without cards, up from the covers goes to
// the settings button.
void LinkNotes(const std::shared_ptr<Launcher>& launcher) {
	auto& controls = launcher->note_controls;
	controls.clear();
	for (const auto& card: launcher->notes.Children()) {
		for (auto& control: NoteControls(card.as<muxc::InfoBar>())) {
			controls.push_back(std::move(control));
		}
	}
	xaml::Controls::Control up = launcher->settings_button;
	if (!controls.empty()) {
		up = controls.front();
	}
	for (const auto& cover: launcher->covers.Children()) {
		cover.as<xaml::Controls::Control>().XYFocusUp(up);
	}
	for (size_t index = 0; index < controls.size(); index++) {
		controls[index].XYFocusLeft(controls[index == 0 ? 0 : index - 1]);
		controls[index].XYFocusRight(controls[std::min(index + 1, controls.size() - 1)]);
		controls[index].XYFocusUp(launcher->settings_button);
	}
	LinkDown(launcher);
}

// Whether the focus is on `element` or in it.
bool HasFocusIn(const xaml::DependencyObject& element) {
	for (auto focused = xaml::Input::FocusManager::GetFocusedElement().try_as<xaml::DependencyObject>(); focused != nullptr;
	     focused       = xaml::Media::VisualTreeHelper::GetParent(focused)) {
		if (focused == element) {
			return true;
		}
	}
	return false;
}

// Takes a closed card out of the row. When the focus was in it, the focus goes to the card now in its place (or the one before it), else to the
// selected cover.
void RemoveNote(const std::shared_ptr<Launcher>& launcher, const muxc::InfoBar& card) {
	auto     cards = launcher->notes.Children();
	uint32_t index = 0;
	if (!cards.IndexOf(card, index)) {
		return;
	}
	const bool focused = HasFocusIn(card);
	cards.RemoveAt(index);
	LinkNotes(launcher);
	if (cards.Size() == 0) {
		launcher->notes_row.Visibility(xaml::Visibility::Collapsed);
	}
	if (!focused) {
		return;
	}
	if (cards.Size() == 0) {
		FocusSelectedCover(launcher);
		return;
	}
	const auto next = NoteControls(cards.GetAt(std::min(index, cards.Size() - 1)).as<muxc::InfoBar>());
	if (next.empty()) {
		FocusSelectedCover(launcher);
	} else {
		next.front().Focus(xaml::FocusState::Keyboard);
	}
}

// A card at the end of the notes row (the callers add them most severe first): an InfoBar of the row's size whose `action`, a button or a link,
// does what the note offers. Closing it takes it out of the row.
muxc::InfoBar AddNote(const std::shared_ptr<Launcher>& launcher, muxc::InfoBarSeverity severity, winrt::hstring const& title,
                      winrt::hstring const& message, xaml::Controls::Primitives::ButtonBase const& action) {
	muxc::InfoBar card;
	card.Style(launcher->page.Resources().Lookup(winrt::box_value(L"NoteCardStyle")).as<xaml::Style>());
	card.Width(NOTE_WIDTH);
	card.Height(NOTE_HEIGHT);
	card.Severity(severity);
	card.Title(title);
	card.Message(message);
	card.ActionButton(action);
	card.IsOpen(true);
	// Its close button is there once its template is.
	card.Loaded([launcher](auto const&, auto const&) { LinkNotes(launcher); });
	card.Closed([launcher](muxc::InfoBar const& sender, auto const&) { RemoveNote(launcher, sender); });
	launcher->notes.Children().Append(card);
	launcher->notes_row.Visibility(xaml::Visibility::Visible);
	return card;
}

// A paragraph of a note's full text; **bold** marks the names of things on screen (and the release notes' bold).
xaml::Controls::TextBlock NoteParagraph(std::wstring_view text) {
	xaml::Controls::TextBlock paragraph;
	paragraph.Style(xaml::Application::Current().Resources().Lookup(winrt::box_value(L"BodyTextBlockStyle")).as<xaml::Style>());
	paragraph.TextWrapping(xaml::TextWrapping::Wrap);
	bool bold = false;
	for (size_t start = 0;;) {
		const auto mark = text.find(L"**", start);
		const auto end  = mark == std::wstring_view::npos ? text.size() : mark;
		if (end > start) {
			xaml::Documents::Run run;
			run.Text(winrt::hstring(text.substr(start, end - start)));
			if (bold) {
				run.FontWeight(winrt::Windows::UI::Text::FontWeights::SemiBold());
			}
			paragraph.Inlines().Append(run);
		}
		if (mark == std::wstring_view::npos) {
			return paragraph;
		}
		bold  = !bold;
		start = mark + 2;
	}
}

// A note's full text in the options' panel, from a card's link (`from`, where B goes back to).
void OpenNoteText(const std::shared_ptr<Launcher>& launcher, const xaml::Controls::Control& from, winrt::hstring const& title,
                  const std::vector<xaml::UIElement>& rows) {
	launcher->note_return = winrt::make_weak(from);
	launcher->note_text_title.Text(title);
	auto children = launcher->note_text_rows.Children();
	children.Clear();
	for (const auto& row: rows) {
		children.Append(row);
	}
	launcher->details.Visibility(xaml::Visibility::Collapsed);
	launcher->options_panel.Visibility(xaml::Visibility::Visible);
	launcher->options_main.Visibility(xaml::Visibility::Collapsed);
	launcher->level.Visibility(xaml::Visibility::Collapsed);
	launcher->note_text.Visibility(xaml::Visibility::Visible);
	launcher->options.Visibility(xaml::Visibility::Visible);
	launcher->options.UpdateLayout();
	launcher->note_text_scroll.ChangeView(nullptr, 0.0, nullptr, true);
	launcher->note_text_scroll.Focus(xaml::FocusState::Keyboard);
}

void CloseNoteText(const std::shared_ptr<Launcher>& launcher) {
	launcher->options.Visibility(xaml::Visibility::Collapsed);
	launcher->note_text.Visibility(xaml::Visibility::Collapsed);
	launcher->options_main.Visibility(xaml::Visibility::Visible);
	if (const auto from = launcher->note_return.get(); from != nullptr) {
		from.Focus(xaml::FocusState::Keyboard);
	} else {
		FocusSelectedCover(launcher);
	}
}

// The folders' full text: the folders, the steps that give apps access to them (on the Xbox, on a PC the drive is connected to), and the
// commands that do the same.
std::vector<xaml::UIElement> FolderSteps(const std::vector<std::filesystem::path>& folders) {
	const bool   xbox = IsXbox();
	std::wstring list;
	std::wstring commands;
	for (auto folder: folders) {
		commands += (commands.empty() ? L"" : L"\r\n") + GrantCommand(folder);
		list += (list.empty() ? L"" : L"\n") + folder.make_preferred().wstring();
	}
	std::vector<std::wstring> steps;
	if (xbox) {
		steps.emplace_back(L"Connect the drive to a Windows PC. This works only with NTFS drives.");
	}
	steps.emplace_back(L"In File Explorer, select and hold (or right-click) one of these folders, and then select **Properties**.");
	steps.emplace_back(L"On the **Security** tab, select **Edit**, and then select **Add**.");
	steps.emplace_back(L"Enter **ALL APPLICATION PACKAGES**, and then select **OK**.");
	steps.emplace_back(L"Make sure **Read & execute** is allowed, and then select **OK** in each window.");
	if (folders.size() > 1) {
		steps.emplace_back(xbox ? L"Repeat steps 2 to 5 for the other folders." : L"Repeat steps 1 to 4 for the other folders.");
	}
	steps.emplace_back(xbox ? L"Reconnect the drive to your Xbox, and then press Y to scan again." : L"Press Y (or F5) to scan again.");

	std::vector<xaml::UIElement> rows;
	rows.push_back(NoteParagraph(L"These folders can't be read:"));
	rows.push_back(NoteParagraph(list));
	for (size_t index = 0; index < steps.size(); index++) {
		rows.push_back(NoteParagraph(std::to_wstring(index + 1) + L". " + steps[index]));
	}
	auto heading = NoteParagraph(L"**Or use Command Prompt**");
	heading.Margin(xaml::ThicknessHelper::FromLengths(0, 8, 0, 0));
	rows.push_back(heading);
	rows.push_back(NoteParagraph(xbox ? L"On the PC, open Command Prompt as an administrator and run these commands instead. Replace X with the drive "
	                                    L"letter."
	                                  : L"Open Command Prompt as an administrator and run these commands instead."));
	xaml::Controls::TextBox command_box;
	command_box.IsReadOnly(true);
	command_box.IsTabStop(false);
	command_box.FontFamily(xaml::Media::FontFamily(L"Consolas"));
	command_box.FontSize(12);
	command_box.TextWrapping(xaml::TextWrapping::Wrap);
	command_box.AcceptsReturn(true);
	command_box.Text(commands);
	rows.push_back(command_box);
	return rows;
}

// Closed, the folders' card stays away until the next check that can find other folders: the next app start or scan (CreatePage).
bool& FoldersNoteClosed() {
	static bool closed = false;
	return closed;
}

// While the folders' card shows: the folders checked again in the background (CheckGameFolders); the card goes once all can be read.
winrt::fire_and_forget RecheckFolders(std::shared_ptr<Launcher> launcher, winrt::weak_ref<muxc::InfoBar> weak) {
	launcher->folders_checking = true;
	co_await winrt::resume_background();
	const bool readable = CheckGameFolders().empty();
	co_await winrt::resume_foreground(launcher->dispatcher);
	launcher->folders_checking = false;
	if (!readable || launcher->gone) {
		co_return;
	}
	launcher->folders_timer.Stop();
	if (const auto card = weak.get(); card != nullptr) {
		RemoveNote(launcher, card);
	}
}

// Game folders the app can't read (UnreadableGameFolders): a card until they can be read, checked again every few seconds while it shows; its
// link opens the steps that fix it.
void AddFoldersNote(const std::shared_ptr<Launcher>& launcher, const std::vector<std::filesystem::path>& folders) {
	if (folders.empty() || FoldersNoteClosed()) {
		return;
	}
	xaml::Controls::HyperlinkButton learn;
	learn.Content(winrt::box_value(L"Learn how to give access"));
	learn.Click([launcher, folders](winrt::Windows::Foundation::IInspectable const& sender, auto const&) {
		OpenNoteText(launcher, sender.as<xaml::Controls::Control>(), L"Give apps access to your game folders", FolderSteps(folders));
	});
	const auto card = AddNote(launcher, muxc::InfoBarSeverity::Warning, L"Can't read some game folders",
	                          IsXbox() ? L"Use a Windows PC to give apps access to them." : L"Give apps access to them in File Explorer.", learn);
	launcher->folders_timer = xaml::DispatcherTimer();
	launcher->folders_timer.Interval(std::chrono::seconds(3));
	launcher->folders_timer.Tick([launcher, weak = winrt::make_weak(card)](auto const&, auto const&) {
		if (!launcher->folders_checking) {
			RecheckFolders(launcher, weak);
		}
	});
	launcher->folders_timer.Start();
	card.Closed([launcher](auto const&, auto const&) {
		FoldersNoteClosed() = true;
		launcher->folders_timer.Stop();
	});
}

// After an update, while compiled shaders are there (UpdateNoteOpen): a card that offers to delete them, until it is closed. Once they are
// deleted, it says for how many games, and the focus is on its close button.
void AddShadersNote(const std::shared_ptr<Launcher>& launcher, const std::string& version) {
	if (version.empty() || !UpdateNoteOpen(version, !CompiledShaderFiles(LoadSettings()).empty())) {
		return;
	}
	xaml::Controls::Button delete_shaders;
	delete_shaders.Content(winrt::box_value(L"Delete compiled shaders"));
	const auto card = AddNote(launcher, muxc::InfoBarSeverity::Informational, L"Updated to version " + winrt::to_hstring(version),
	                          L"If a game stopped working, deleting compiled shaders might fix it. Each game then takes longer to start the next time.",
	                          delete_shaders);
	delete_shaders.Click([launcher, weak = winrt::make_weak(card)](auto const&, auto const&) {
		// The games are told by their title IDs, which name their files ("PPSA01234.d3d12.bin").
		std::vector<std::wstring> games;
		for (const auto& file: CompiledShaderFiles(LoadSettings())) {
			std::error_code error;
			if (std::filesystem::remove(file, error)) {
				const auto name     = file.filename().wstring();
				auto       title_id = name.substr(0, name.find(L'.'));
				if (std::find(games.begin(), games.end(), title_id) == games.end()) {
					games.push_back(std::move(title_id));
				}
			}
		}
		CloseUpdateNote();
		const auto shown = weak.get();
		if (shown == nullptr) {
			return;
		}
		if (games.empty()) {
			shown.Title(L"No compiled shaders to delete");
			shown.Message(L"");
		} else {
			shown.Title(L"Compiled shaders deleted");
			shown.Message(games.size() == 1 ? winrt::hstring(L"1 game rebuilds them the next time it starts.")
			                               : winrt::to_hstring(static_cast<uint64_t>(games.size())) + L" games rebuild them the next time they start.");
		}
		// The focus moves to the close button before the button that had it goes.
		if (const auto close = FindTemplatePart(shown, L"CloseButton"); close != nullptr) {
			close.Focus(xaml::FocusState::Keyboard);
		} else {
			FocusSelectedCover(launcher);
		}
		shown.ActionButton(nullptr);
		LinkNotes(launcher);
	});
	card.Closed([](auto const&, auto const&) { CloseUpdateNote(); });
}

// A newer release: a card until it is closed (for that version; a later one shows again); its link opens the release notes.
void AddNewVersionNote(const std::shared_ptr<Launcher>& launcher, const NewerRelease& release) {
	if (NewVersionNoteClosed(release.version)) {
		return;
	}
	const auto                      version = winrt::to_hstring(release.version);
	xaml::Controls::HyperlinkButton learn;
	learn.Content(winrt::box_value(L"Learn what's new"));
	learn.Click([launcher, release, version](winrt::Windows::Foundation::IInspectable const& sender, auto const&) {
		std::vector<xaml::UIElement> rows;
		if (!release.title.empty()) {
			rows.push_back(NoteParagraph(L"**" + release.title + L"**"));
		}
		std::wistringstream lines(release.notes);
		for (std::wstring line; std::getline(lines, line);) {
			if (!line.empty()) {
				rows.push_back(NoteParagraph(line));
			}
		}
		rows.push_back(NoteParagraph(std::wstring(L"To download it, go to ") + RELEASES_PAGE + L"."));
		OpenNoteText(launcher, sender.as<xaml::Controls::Control>(), L"What's new in version " + version, rows);
	});
	// "Update available" (Microsoft's InfoBar example for it), so that it doesn't read like the compiled shaders' "Updated to version ..." beside
	// it. The message is the app's own, whatever the release's title says (it may be only a version or a tag).
	const auto card = AddNote(launcher, muxc::InfoBarSeverity::Informational, L"Update available",
	                          L"Version " + version + L" is out. Use a computer to update the app.", learn);
	card.Closed([version = release.version](auto const&, auto const&) { CloseNewVersionNote(version); });
}

// The check for a newer release, once per app start (Settings › System › Check for updates): the library shown when it answers gets the card,
// and the libraries after it too.
struct ReleaseCheck {
	bool                        started = false;
	bool                        done    = false;
	std::optional<NewerRelease> newer;
	std::weak_ptr<Launcher>     shown;
};

ReleaseCheck& Releases() {
	static ReleaseCheck check;
	return check;
}

winrt::fire_and_forget CheckForNewerRelease(winrt::Windows::UI::Core::CoreDispatcher dispatcher, std::string version) {
	co_await winrt::resume_background();
	auto newer = FindNewerRelease(version);
	co_await winrt::resume_foreground(dispatcher);
	auto& check = Releases();
	check.done  = true;
	check.newer = std::move(newer);
	if (const auto launcher = check.shown.lock(); launcher != nullptr && !launcher->gone && check.newer) {
		AddNewVersionNote(launcher, *check.newer);
	}
}

void ShowNewerRelease(const std::shared_ptr<Launcher>& launcher, const std::string& version) {
	auto& check = Releases();
	check.shown = launcher;
	if (!LoadSettings().check_for_updates) {
		return;
	}
	if (check.done) {
		if (check.newer) {
			AddNewVersionNote(launcher, *check.newer);
		}
	} else if (!check.started && !version.empty()) {
		check.started = true;
		CheckForNewerRelease(launcher->dispatcher, version);
	}
}

bool IsNavigationKey(winrt::Windows::System::VirtualKey key) {
	using winrt::Windows::System::VirtualKey;
	switch (key) {
		case VirtualKey::Left:
		case VirtualKey::Right:
		case VirtualKey::Up:
		case VirtualKey::Down:
		case VirtualKey::Enter:
		case VirtualKey::Space:
		case VirtualKey::GamepadA:
		case VirtualKey::GamepadDPadLeft:
		case VirtualKey::GamepadDPadRight:
		case VirtualKey::GamepadDPadUp:
		case VirtualKey::GamepadDPadDown:
		case VirtualKey::GamepadLeftThumbstickLeft:
		case VirtualKey::GamepadLeftThumbstickRight:
		case VirtualKey::GamepadLeftThumbstickUp:
		case VirtualKey::GamepadLeftThumbstickDown: return true;
		default: return false;
	}
}

} // namespace

namespace {

// The launcher page. `scan`: scan the game folders (showing hidden games again) instead of
// using the last scan. `select`: the game to start on (by position), else the one played last.
xaml::UIElement CreatePage(LauncherActions actions, bool scan, std::optional<size_t> select, const std::filesystem::path& select_game) {
	auto page = xaml::Markup::XamlReader::Load(LauncherMarkup).as<xaml::Controls::Grid>();
	const auto find = [&page](const wchar_t* name) { return page.FindName(name); };

	auto launcher     = std::make_shared<Launcher>();
	launcher->actions = std::move(actions);
	launcher->page               = page;
	launcher->controller_count   = find(L"ControllerCount").as<xaml::Controls::TextBlock>();
	launcher->notes_row          = find(L"NotesRow").as<xaml::Controls::ScrollViewer>();
	launcher->notes              = find(L"Notes").as<xaml::Controls::StackPanel>();
	launcher->home_screen_music  = LoadSettings().home_screen_music;
	launcher->settings_button = find(L"SettingsButton").as<xaml::Controls::Button>();
	launcher->settings_button.Click(
	    [launcher](auto const&, auto const&) { launcher->actions.open_settings(); });
	find(L"TrophiesButton").as<xaml::Controls::Button>().Click(
	    [launcher](auto const&, auto const&) { launcher->actions.open_trophies(); });
	find(L"ControlsButton").as<xaml::Controls::Button>().Click(
	    [launcher](auto const&, auto const&) { launcher->actions.open_controls(); });
	if (scan) {
		ShowAllGames();
	}
	auto games = scan ? ScanGames() : LoadGameLibrary();
	if (games.empty() && !scan) {
		games = ScanGames();
	}
	const auto hidden_folders = HiddenGames();
	size_t     hidden         = 0;
	for (auto& game: games) {
		if (std::find(hidden_folders.begin(), hidden_folders.end(), game.folder) != hidden_folders.end()) {
			hidden++;
		} else {
			launcher->games.push_back(std::move(game));
		}
	}
	launcher->dispatcher   = page.Dispatcher();
	launcher->backdrops[0] = find(L"BackdropA").as<xaml::Controls::Image>();
	launcher->backdrops[1] = find(L"BackdropB").as<xaml::Controls::Image>();
	launcher->title        = find(L"Title").as<xaml::Controls::TextBlock>();
	launcher->title_badges = find(L"TitleBadges").as<xaml::Controls::StackPanel>();
	launcher->options      = find(L"Options").as<xaml::FrameworkElement>();
	launcher->options_panel = find(L"OptionsPanel").as<xaml::FrameworkElement>();
	launcher->options_main  = find(L"OptionsMain").as<xaml::FrameworkElement>();
	launcher->options_items = find(L"OptionsItems").as<xaml::Controls::ListView>();
	launcher->level         = find(L"OptionsLevel").as<xaml::FrameworkElement>();
	launcher->level_title   = find(L"OptionsLevelTitle").as<xaml::Controls::TextBlock>();
	launcher->level_items   = find(L"OptionsLevelItems").as<xaml::Controls::ListView>();
	launcher->level_hints   = find(L"OptionsLevelHints").as<xaml::Controls::Border>();
	launcher->details       = find(L"Details").as<xaml::FrameworkElement>();
	launcher->details_scroll = find(L"DetailsScroll").as<xaml::Controls::ScrollViewer>();
	launcher->details_rows   = find(L"DetailsRows").as<xaml::Controls::StackPanel>();
	launcher->details_game   = find(L"DetailsGame").as<xaml::Controls::TextBlock>();
	launcher->note_text        = find(L"NoteText").as<xaml::FrameworkElement>();
	launcher->note_text_title  = find(L"NoteTextTitle").as<xaml::Controls::TextBlock>();
	launcher->note_text_scroll = find(L"NoteTextScroll").as<xaml::Controls::ScrollViewer>();
	launcher->note_text_rows   = find(L"NoteTextRows").as<xaml::Controls::StackPanel>();
	SetHints(find(L"Hints").as<xaml::Controls::Border>(),
	         {{XboxButton::A, L"Play"}, {XboxButton::Y, L"Scan again"}, {XboxButton::Menu, L"Options"}});
	SetHints(find(L"OptionsHints").as<xaml::Controls::Border>(), {{XboxButton::A, L"Select"}, {XboxButton::B, L"Back"}});
	SetHints(find(L"DetailsHints").as<xaml::Controls::Border>(), {{XboxButton::B, L"Back"}});
	SetHints(find(L"NoteTextHints").as<xaml::Controls::Border>(), {{XboxButton::B, L"Back"}});
	auto options = launcher->options_items.Items();
	options.Append(OptionEntry(OPTION_PIPELINES, &launcher->pipelines_value));
	options.Append(OptionEntry(OPTION_PLAY));
	options.Append(OptionEntry(OPTION_ACTIVITY));
	options.Append(OptionsLine());
	options.Append(OptionEntry(OPTION_DETAILS));
	options.Append(OptionEntry(OPTION_CHEATS));
	options.Append(OptionEntry(OPTION_SHADERS, &launcher->shaders_value));
	options.Append(OptionEntry(OPTION_HIDE));
	launcher->options_items.ItemClick([launcher](auto const&, xaml::Controls::ItemClickEventArgs const& args) {
		const auto  option = winrt::unbox_value_or<winrt::hstring>(EntryTag(args.ClickedItem()), L"");
		const auto& game   = launcher->games[launcher->options_index];
		if (option == OPTION_PIPELINES) {
			OpenPipelines(launcher);
		} else if (option == OPTION_PLAY) {
			Play(*launcher, game);
		} else if (option == OPTION_ACTIVITY) {
			OpenActivities(launcher);
		} else if (option == OPTION_DETAILS) {
			OpenDetails(launcher, game);
		} else if (option == OPTION_CHEATS) {
			launcher->actions.open_cheats(game);
		} else if (option == OPTION_SHADERS) {
			DeleteGameShaders(launcher, game);
		} else if (option == OPTION_HIDE) {
			HideGame(game.folder);
			xaml::Window::Current().Content(CreatePage(launcher->actions, false, launcher->options_index));
		}
	});
	// A pipeline mode is kept for every game (then on to Play); an activity starts the game in it.
	launcher->level_items.ItemClick([launcher](auto const&, xaml::Controls::ItemClickEventArgs const& args) {
		const auto tag = EntryTag(args.ClickedItem());
		if (launcher->level_from == OPTION_PIPELINES) {
			const auto mode = static_cast<PipelineMode>(winrt::unbox_value_or<int32_t>(tag, 0));
			SetLibraryPipelineMode(mode);
			launcher->pipelines_value.Text(PipelineModeName(mode));
			CloseLevel(launcher, OPTION_PLAY);
		} else if (const auto activity = winrt::unbox_value_or<winrt::hstring>(tag, L""); !activity.empty()) {
			Play(*launcher, launcher->games[launcher->options_index], winrt::to_string(activity));
		}
	});
	// B (or Escape) goes back a level, or closes the options or a note's text.
	launcher->options.KeyDown([launcher](auto const&, xaml::Input::KeyRoutedEventArgs const& args) {
		if (args.Key() == winrt::Windows::System::VirtualKey::GamepadB ||
		    args.Key() == winrt::Windows::System::VirtualKey::Escape) {
			args.Handled(true);
			if (launcher->note_text.Visibility() == xaml::Visibility::Visible) {
				CloseNoteText(launcher);
			} else if (launcher->level.Visibility() == xaml::Visibility::Visible) {
				CloseLevel(launcher, launcher->level_from);
			} else if (launcher->details.Visibility() == xaml::Visibility::Visible) {
				CloseDetails(launcher);
			} else {
				CloseOptions(launcher);
			}
		}
	});
	launcher->covers       = find(L"Covers").as<xaml::Controls::StackPanel>();

	// Folders the app can't read, for a note: checked again when the folders were just scanned, else as the last check found them (at app start,
	// with its wait for the drives): coming back to the library, the Xbox may refuse its drives for a moment.
	if (scan) {
		FoldersNoteClosed() = false;
	}
	const auto   unreadable = scan ? CheckGameFolders() : UnreadableGameFolders();
	std::wstring searched;
	for (const auto& folder: GameFolders()) {
		searched += L"\n" + folder.wstring();
	}

	const auto count = launcher->games.size();
	find(L"Count").as<xaml::Controls::TextBlock>().Text(
	    (count == 1 ? winrt::hstring(L"1 game")
	                : winrt::to_hstring(static_cast<uint64_t>(count)) + L" games") +
	    (hidden != 0 ? L"  \u00B7  " + winrt::to_hstring(static_cast<uint64_t>(hidden)) + L" hidden"
	                 : winrt::hstring()));
	if (count == 0 && hidden != 0) {
		find(L"EmptyTitle").as<xaml::Controls::TextBlock>().Text(L"All games are hidden");
		find(L"EmptyText").as<xaml::Controls::TextBlock>().Text(
		    IsXbox() ? L"Press Y to scan the game folders again and show them."
		             : L"Press Y (or F5) to scan the game folders again and show them.");
	} else if (count == 0) {
		find(L"EmptyText").as<xaml::Controls::TextBlock>().Text(
		    L"KytyPS5 looks for games (folders with eboot.bin, and .zar archives) in:" + searched +
		    L"\n\nCopy a game there, or add a game folder in Settings " + wchar_t {0x203A} + L" Storage.");
	}
	if (count == 0) {
		find(L"Empty").as<xaml::UIElement>().Visibility(xaml::Visibility::Visible);
		find(L"Hints").as<xaml::UIElement>().Visibility(xaml::Visibility::Collapsed);
	}

	// The row of covers, starting at the game asked for or the one played last.
	auto       covers   = launcher->covers;
	const auto style    = page.Resources().Lookup(winrt::box_value(L"CoverStyle")).as<xaml::Style>();
	const auto last     = LastPlayed();
	size_t     selected = 0;
	bool       found    = false;
	for (size_t index = 0; index < count; index++) {
		covers.Children().Append(CreateCover(launcher, index, style));
		if (!select_game.empty() && launcher->games[index].folder == select_game) {
			selected = index;
			found    = true;
		} else if (!found && !last.empty() && launcher->games[index].title_id == last) {
			selected = index;
		}
	}
	launcher->selected = select && count != 0 ? std::min(*select, count - 1) : selected;
	const auto version = AppVersion();
	AddFoldersNote(launcher, unreadable);
	AddShadersNote(launcher, version);
	ShowNewerRelease(launcher, version);

	// Keys for the whole window, so they work whatever has focus: Y on a controller (F5 on a
	// keyboard) scans the game folders again; navigation first brings the focus back to the covers.
	auto window    = xaml::Window::Current();
	auto key_token = window.CoreWindow().KeyDown(
	    [launcher](auto const&, winrt::Windows::UI::Core::KeyEventArgs const& args) {
		    const auto key = args.VirtualKey();
		    if (OptionsOpen(*launcher)) {
			    return;
		    }
		    if (key == winrt::Windows::System::VirtualKey::GamepadY ||
		        key == winrt::Windows::System::VirtualKey::F5) {
			    args.Handled(true);
			    xaml::Window::Current().Content(CreatePage(launcher->actions, true, std::nullopt));
		    } else if (IsNavigationKey(key) && EnsureCoverFocus(launcher)) {
			    args.Handled(true);
		    }
	    });
	auto activated_token = window.Activated(
	    [launcher](auto const&, winrt::Windows::UI::Core::WindowActivatedEventArgs const& args) {
		    if (args.WindowActivationState() != winrt::Windows::UI::Core::CoreWindowActivationState::Deactivated) {
			    EnsureCoverFocus(launcher);
		    }
	    });
	page.Loaded([launcher](auto const&, auto const&) { EnsureCoverFocus(launcher); });
	// How many controllers are connected, refreshed while the launcher shows.
	CountControllers(launcher);
	xaml::DispatcherTimer controller_timer;
	controller_timer.Interval(std::chrono::milliseconds(250));
	controller_timer.Tick([launcher](auto const&, auto const&) { CountControllers(launcher); });
	controller_timer.Start();
	page.Unloaded([launcher, window, key_token, activated_token, controller_timer](auto const&, auto const&) {
		launcher->gone = true;
		TitleMusic::Stop(); // a game starts, or another page opens
		controller_timer.Stop();
		if (launcher->folders_timer != nullptr) {
			launcher->folders_timer.Stop();
		}
		window.CoreWindow().KeyDown(key_token);
		window.Activated(activated_token);
	});
	return page;
}

} // namespace

xaml::UIElement CreateLauncherPage(LauncherActions actions, bool scan, const std::filesystem::path& select) {
	return CreatePage(std::move(actions), scan, std::nullopt, select);
}

} // namespace Kyty::Uwp
