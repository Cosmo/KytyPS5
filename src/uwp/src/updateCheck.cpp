#include "updateCheck.h"

#include "log.h"

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Web.Http.Headers.h>
#include <winrt/Windows.Web.Http.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <regex>
#include <sstream>

namespace Kyty::Uwp {

namespace {

constexpr wchar_t LATEST_RELEASE[] = L"https://api.github.com/repos/Cosmo/KytyPS5/releases/latest";
// A release's tag is "xbox-" and the app's version.
constexpr char TAG_PREFIX[] = "xbox-";

// "1.1.26338.1546" as its four numbers; nothing when the text isn't such a version.
std::optional<std::array<uint32_t, 4>> ParseVersion(const std::string& text) {
	std::array<uint32_t, 4> parts {};
	size_t                  start = 0;
	for (size_t index = 0; index < parts.size(); index++) {
		const auto end = index + 1 < parts.size() ? text.find('.', start) : text.size();
		if (end == std::string::npos || end == start || end - start > 9 ||
		    text.find_first_not_of("0123456789", start) < end) {
			return std::nullopt;
		}
		parts[index] = static_cast<uint32_t>(std::stoul(text.substr(start, end - start)));
		start        = end + 1;
	}
	return parts;
}

// The release notes (GitHub's Markdown) as plain text: links as their text, no code marks, no heading marks or rules, "- " items as "• ".
// Bold (**) stays: the note's text shows it.
std::wstring PlainNotes(const std::string& markdown) {
	const std::wregex  link(LR"(\[([^\]]+)\]\([^)]*\))");
	std::wistringstream lines {std::wstring(winrt::to_hstring(markdown))};
	std::wstring        line;
	std::wstring        plain;
	while (std::getline(lines, line)) {
		if (!line.empty() && line.back() == L'\r') {
			line.pop_back();
		}
		if (line == L"---") {
			line.clear();
		}
		if (const auto text = line.find_first_not_of(L'#'); text != 0 && text != std::wstring::npos && line[text] == L' ') {
			line.erase(0, text + 1);
		}
		if (line.starts_with(L"- ") || line.starts_with(L"* ")) {
			line = L"• " + line.substr(2);
		}
		line = std::regex_replace(line, link, L"$1");
		std::erase(line, L'`');
		plain += line + L"\n";
	}
	return plain;
}

} // namespace

std::optional<NewerRelease> FindNewerRelease(const std::string& current) {
	namespace http      = winrt::Windows::Web::Http;
	const auto running = ParseVersion(current);
	if (!running) {
		return std::nullopt;
	}
	try {
		http::HttpClient client;
		client.DefaultRequestHeaders().UserAgent().TryParseAdd(L"Kyty-Launcher");
		client.DefaultRequestHeaders().Accept().TryParseAdd(L"application/vnd.github+json");
		auto get = client.GetStringAsync(winrt::Windows::Foundation::Uri(LATEST_RELEASE));
		if (get.wait_for(std::chrono::seconds(15)) != winrt::Windows::Foundation::AsyncStatus::Completed) {
			get.Cancel();
			Log("update check: no answer\n");
			return std::nullopt;
		}
		const auto release = nlohmann::json::parse(winrt::to_string(get.GetResults()), nullptr, false);
		const auto text    = [&release](const char* key) {
			const auto value = release.is_object() ? release.find(key) : release.end();
			return value != release.end() && value->is_string() ? value->get<std::string>() : std::string();
		};
		const auto tag = text("tag_name");
		if (!tag.starts_with(TAG_PREFIX)) {
			Log("update check: latest release tag %s\n", tag.c_str());
			return std::nullopt;
		}
		const auto version = tag.substr(sizeof(TAG_PREFIX) - 1);
		const auto latest  = ParseVersion(version);
		Log("update check: latest %s, running %s\n", version.c_str(), current.c_str());
		if (!latest || *latest <= *running) {
			return std::nullopt;
		}
		// A title that is only the tag or the version ("KytyPS5-2026-12-04-d3e3251", "8.1.4.1") says nothing the version doesn't.
		auto title = text("name");
		if (title == tag || title.find(version) != std::string::npos) {
			title.clear();
		}
		return NewerRelease {version, std::wstring(winrt::to_hstring(title)), PlainNotes(text("body"))};
	} catch (winrt::hresult_error const& error) {
		Log("update check: %ls\n", error.message().c_str());
		return std::nullopt;
	}
}

} // namespace Kyty::Uwp
