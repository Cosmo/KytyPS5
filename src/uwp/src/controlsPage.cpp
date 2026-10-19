#include "controlsPage.h"

#include "input.h"
#include "settings.h"

#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.System.h>
#include <winrt/Windows.UI.Core.h>
#include <winrt/Windows.UI.Text.h>
#include <winrt/Windows.UI.Xaml.Controls.h>
#include <winrt/Windows.UI.Xaml.Input.h>
#include <winrt/Windows.UI.Xaml.Markup.h>
#include <winrt/Windows.UI.Xaml.Media.h>
#include <winrt/Windows.UI.h>

#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace Kyty::Uwp {

namespace {

namespace xaml = winrt::Windows::UI::Xaml;

constexpr wchar_t PageMarkup[] = LR"xaml(
<Grid xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation"
      xmlns:x="http://schemas.microsoft.com/winfx/2006/xaml"
      Background="{ThemeResource ApplicationPageBackgroundThemeBrush}">
    <Grid.RowDefinitions>
      <RowDefinition Height="Auto" />
      <RowDefinition Height="*" />
      <RowDefinition Height="Auto" />
    </Grid.RowDefinitions>


    </ScrollViewer>

  </Grid>
</Grid>)xaml";

struct Part {
	Kind         kind   = Kind::Name;
	XboxButton   button = XboxButton::A;
	std::wstring text;
};

Part Button(XboxButton button) {
	return {Part::Kind::Button, button, {}};
}
}
Part Word(const wchar_t* text) {
	return {Part::Kind::Word, XboxButton::A, text};
}

struct Mapping {
	std::vector<Part> xbox;
	std::wstring      ps5;
};


xaml::Style AppStyle(const wchar_t* key) {
	return xaml::Application::Current().Resources().Lookup(winrt::box_value(key)).as<xaml::Style>();
}

	const auto body   = AppStyle(L"BodyTextBlockStyle");
	const auto medium = xaml::Application::Current().Resources().Lookup(winrt::box_value(L"SystemControlForegroundBaseMediumBrush")).as<xaml::Media::Brush>();

	heading.Style(body);
	heading.FontWeight(winrt::Windows::UI::Text::FontWeights::SemiBold());
	for (const auto& row: rows) {
		xaml::Controls::TextBlock ps5;
		ps5.Style(body);
		ps5.TextWrapping(xaml::TextWrapping::Wrap);
		xaml::Controls::Grid::SetColumn(ps5, 1);
	}

}

struct Page {
	std::function<void()> back;
	bool                  left = false;
	xaml::Controls::Grid  root {nullptr};
	winrt::event_token    unloaded;

	void Back() {
		if (!left) {
			left = true;
			back();
		}
	}
};

} // namespace

	auto page  = std::make_shared<Page>();
	page->back = std::move(back);
	page->root = xaml::Markup::XamlReader::Load(PageMarkup).as<xaml::Controls::Grid>();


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
		}
	});
	// The page's state lives while the page is shown: this handler holds it and removes itself when the page goes.
	page->unloaded = root.Unloaded([page, navigation, back_token](auto const&, auto const&) {
		navigation.BackRequested(back_token);
		navigation.AppViewBackButtonVisibility(winrt::Windows::UI::Core::AppViewBackButtonVisibility::Collapsed);
		page->left = true;
		page->root.Unloaded(page->unloaded);
	});
	return root;
}

} // namespace Kyty::Uwp
