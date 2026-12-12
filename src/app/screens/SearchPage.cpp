// Search: the query field, suggestions and past searches while typing, filters over the results.

#include "app/App.hpp"
#include "app/DataFiles.hpp"
#include "app/ui/Strings.hpp"
#include "app/ui/Theme.hpp"
#include "app/util/Files.hpp"

#include <imgui.h>
#include <cctype>
#include <imgui_internal.h>

namespace sloptube::app {
namespace {

// The search bar, as measured on the official app (dp).
constexpr float kBackX = 28;         // Centre of the back arrow.
constexpr float kFieldX = 56;        // Left edge of the field.
constexpr float kFieldRight = 96.5f; // Right edge of the field, from the screen's.
constexpr float kFieldHeight = 32;
constexpr float kFieldTextX = 13;      // From the field's edge to the text.
constexpr float kClearRight = 17.5f;   // Centre of the clear button, from the field's right edge.
constexpr float kClearIcon = 17;       // The clear button's ×.
constexpr float kFieldTextRise = 0.7f; // The text sits this much above the field's centre.
constexpr float kMicRight = 64.5f;     // Centre of the microphone, from the screen's right edge.
constexpr float kMoreRight = 22;       // Centre of "more".

constexpr std::size_t kHistorySize = 30;
constexpr std::size_t kHistoryShown = 15;     // Past searches listed under an empty field.
constexpr float kSuggestionHeight = 48;       // dp
constexpr float kFilterGroupTitleHeight = 28; // dp

// The filter menu's groups: a title and chips, each chip setting one choice.
struct FilterChip {
    Text label;
    bool (*selected)(const innertube::SearchFilters&);
    void (*toggle)(innertube::SearchFilters&);
};

struct FilterGroup {
    Text title;
    std::span<const FilterChip> chips;
};

using innertube::Duration;
using innertube::ResultType;
using innertube::SearchFilters;
using innertube::UploadDate;

template <auto Member, auto Value>
constexpr FilterChip choice(Text label) {
    return {label, [](const SearchFilters& f) { return f.*Member == Value; },
            [](SearchFilters& f) { f.*Member = f.*Member == Value ? decltype(Value){} : Value; }};
}

template <auto Member>
constexpr FilterChip flag(Text label) {
    return {label, [](const SearchFilters& f) { return f.*Member; },
            [](SearchFilters& f) { f.*Member = !(f.*Member); }};
}

constexpr std::array kSortChips{
    flag<&SearchFilters::popular>(Text::FilterPopularity),
};
constexpr std::array kDateChips{
    choice<&SearchFilters::date, UploadDate::LastHour>(Text::FilterLastHour),
    choice<&SearchFilters::date, UploadDate::Today>(Text::FilterToday),
    choice<&SearchFilters::date, UploadDate::ThisWeek>(Text::FilterThisWeek),
    choice<&SearchFilters::date, UploadDate::ThisMonth>(Text::FilterThisMonth),
    choice<&SearchFilters::date, UploadDate::ThisYear>(Text::FilterThisYear),
};
constexpr std::array kTypeChips{
    choice<&SearchFilters::type, ResultType::Video>(Text::FilterVideos),
    choice<&SearchFilters::type, ResultType::Short>(Text::Shorts),
    choice<&SearchFilters::type, ResultType::Channel>(Text::FilterChannels),
    choice<&SearchFilters::type, ResultType::Playlist>(Text::Playlists),
    choice<&SearchFilters::type, ResultType::Movie>(Text::FilterMovies),
};
constexpr std::array kDurationChips{
    choice<&SearchFilters::duration, Duration::UnderThreeMinutes>(Text::FilterUnderThree),
    choice<&SearchFilters::duration, Duration::ThreeToTwentyMinutes>(Text::FilterThreeToTwenty),
    choice<&SearchFilters::duration, Duration::OverTwentyMinutes>(Text::FilterOverTwenty),
};
constexpr std::array kFeatureChips{
    flag<&SearchFilters::live>(Text::LiveTab),
    flag<&SearchFilters::fourK>(Text::Filter4K),
    flag<&SearchFilters::hd>(Text::FilterHd),
    flag<&SearchFilters::subtitles>(Text::Subtitles),
};
constexpr std::array<FilterGroup, 5> kFilterGroups{{
    {Text::FilterSort, kSortChips},
    {Text::FilterUploadDate, kDateChips},
    {Text::FilterType, kTypeChips},
    {Text::FilterDuration, kDurationChips},
    {Text::FilterFeatures, kFeatureChips},
}};

} // namespace

namespace {

bool startsWithCaseInsensitive(std::string_view text, std::string_view prefix) {
    if (prefix.size() > text.size()) {
        return false;
    }
    for (std::size_t i = 0; i < prefix.size(); ++i) {
        const auto a = static_cast<unsigned char>(text[i]);
        const auto b = static_cast<unsigned char>(prefix[i]);
        if (std::tolower(a) != std::tolower(b)) {
            return false;
        }
    }
    return true;
}

void saveSearchHistoryFile(const Platform& platform, const std::vector<std::string>& history) {
    std::string text;
    for (const auto& entry : history) {
        text += entry;
        text += '\n';
    }
    writeText(platform.dataDirectory() / kSearchHistoryFile, text);
}

} // namespace

void App::rememberSearch(const std::string& query) {
    std::erase(m_removedSearches, query);
    std::erase(m_searchHistory, query);
    m_searchHistory.insert(m_searchHistory.begin(), query);
    if (m_searchHistory.size() > kHistorySize) {
        m_searchHistory.resize(kHistorySize);
    }
    saveSearchHistoryFile(m_platform, m_searchHistory);
}

void App::removeSearchHistoryEntry(const std::string& query) {
    std::erase(m_searchHistory, query);
    if (std::ranges::find(m_removedSearches, query) == m_removedSearches.end()) {
        m_removedSearches.push_back(query);
    }
    saveSearchHistoryFile(m_platform, m_searchHistory);
    if (const auto it = m_searchDeleteUrls.find(query);
        it != m_searchDeleteUrls.end() && !m_youtubeCookies.empty()) {
        std::string deleteUrl = it->second;
        m_searchDeleteUrls.erase(it);
        m_tasks.run([this, deleteUrl = std::move(deleteUrl), cookies = m_youtubeCookies] {
            m_api.deleteAccountSearch(deleteUrl, cookies);
        });
    }
}

void App::mergeSyncedSearchHistory(std::vector<std::string> remote) {
    if (remote.empty() || remote == m_lastSyncedSearches) {
        return;
    }
    std::vector<std::string> merged;
    merged.reserve(kHistorySize);
    auto isRemoved = [this](const std::string& item) {
        return std::ranges::find(m_removedSearches, item) != m_removedSearches.end();
    };
    for (const auto& item : remote) {
        if (!isRemoved(item) &&
            std::ranges::find(m_lastSyncedSearches, item) == m_lastSyncedSearches.end() &&
            std::ranges::find(merged, item) == merged.end()) {
            merged.push_back(item);
        }
    }
    for (const auto& local : m_searchHistory) {
        if (merged.size() >= kHistorySize) {
            break;
        }
        if (std::ranges::find(merged, local) == merged.end()) {
            merged.push_back(local);
        }
    }
    for (const auto& item : remote) {
        if (merged.size() >= kHistorySize) {
            break;
        }
        if (!isRemoved(item) && std::ranges::find(merged, item) == merged.end()) {
            merged.push_back(item);
        }
    }
    m_lastSyncedSearches = std::move(remote);
    m_searchHistory = std::move(merged);
    saveSearchHistoryFile(m_platform, m_searchHistory);
}

void App::syncSearchHistory(bool force) {
    if (m_youtubeCookies.empty() && !m_session.signedIn()) {
        return;
    }
    if (m_searchHistorySyncing) {
        if (force) {
            m_searchHistoryResync = true;
        }
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    if (!force && m_searchHistorySyncedAt.time_since_epoch().count() != 0 &&
        (now - m_searchHistorySyncedAt) < std::chrono::seconds(5)) {
        return;
    }
    m_searchHistorySyncing = true;
    m_searchHistoryResync = false;
    m_tasks.run([this, cookies = m_youtubeCookies] {
        auto remote = m_api.accountSearchHistory(cookies);
        m_tasks.post([this, remote = std::move(remote)]() mutable {
            m_searchHistorySyncing = false;
            m_searchHistorySyncedAt = std::chrono::steady_clock::now();
            if (remote) {
                for (const auto& [query, du] : remote->deleteUrls) {
                    m_searchDeleteUrls[query] = du;
                }
                mergeSyncedSearchHistory(std::move(remote->queries));
            }
            if (m_searchHistoryResync) {
                m_searchHistoryResync = false;
                syncSearchHistory(true);
            }
        });
    });
}

void App::searchFor(const std::string& query) {
    // Run later, the search screen may have been left meanwhile.
    if (!m_stack.empty() && m_stack.back().route == Route::Search) {
        submitSearch(m_stack.back(), query);
    }
}

void App::submitSearch(Screen& screen, std::string query) {
    ImGui::ClearActiveID(); // Dismisses the keyboard.
    m_searchTyping = false;
    m_searchUnwatched = false;
    if (m_filters == innertube::SearchFilters{}) {
        m_searchChipIndex = 0;
    }
    if (query.empty()) {
        return;
    }
    std::ranges::fill(m_query, '\0');
    std::ranges::copy(query.substr(0, m_query.size() - 1), m_query.begin());
    rememberSearch(query);
    screen.argument = query;
    screen.feed = std::make_shared<Feed>();
    load(screen.feed, [this, query, filters = m_filters] { return m_api.search(query, filters); });
}

void App::requestSuggestions(Frame& frame, const std::string& query) {
    if (query.empty()) {
        if (m_suggestCancel) {
            m_suggestCancel->store(true);
            m_suggestCancel.reset();
        }
        ++m_suggestSeq;
        m_suggestions.clear();
        m_suggestedFor.clear();
        m_suggestPending.clear();
        m_suggestTyped.clear();
        return;
    }
    if (query != m_suggestTyped) {
        m_suggestTyped = query;
        const auto now = std::chrono::steady_clock::now();
        m_suggestNextAt = (query.size() > 1) ? (now + std::chrono::milliseconds(60)) : now;
        if (!m_suggestPending.empty() && m_suggestPending != query) {
            if (m_suggestCancel) {
                m_suggestCancel->store(true);
                m_suggestCancel.reset();
            }
            m_suggestPending.clear();
        }
    }
    if (query == m_suggestedFor || query == m_suggestPending) {
        return;
    }
    if (std::chrono::steady_clock::now() < m_suggestNextAt) {
        frame.animating = true;
        return;
    }
    if (m_suggestCancel) {
        m_suggestCancel->store(true);
    }
    auto cancel = std::make_shared<std::atomic<bool>>(false);
    m_suggestCancel = cancel;
    const std::uint64_t seq = ++m_suggestSeq;
    m_suggestPending = query;
    m_tasks.run([this, query, seq, cancel] {
        auto suggestions = m_api.searchSuggestions(query, cancel.get());
        m_tasks.post([this, query, seq, cancel, suggestions = std::move(suggestions)]() mutable {
            if (seq != m_suggestSeq || cancel->load()) {
                return;
            }
            m_suggestPending.clear();
            if (suggestions) {
                m_suggestedFor = query;
                m_suggestions = std::move(*suggestions);
            } else {
                m_suggestNextAt = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
            }
        });
    });
}

void App::drawSearch(Frame& frame, Screen& screen, ImVec2 min, ImVec2 max) {
    const Canvas& c = frame.canvas;
    const float bar = c.dp(theme::kTopBarHeight);
    const float centerY = min.y + bar * 0.5f;
    const ImVec2 contentMin{min.x, min.y + bar};

    // The field keeps focus while typing: suggestions replace the results until it is left.
    const bool typing = m_searchTyping || screen.argument.empty();
    if (typing) {
        if (m_query[0] == '\0') {
            syncSearchHistory(false);
        }
        drawSearchSuggestions(frame, contentMin, max);
    } else if (screen.feed->loaded || screen.feed->loading) {
        if (m_searchUnwatched && !screen.feed->page.items.empty() && !m_watchHistory.empty()) {
            std::erase_if(screen.feed->page.items, [this](const innertube::Item& item) {
                return std::ranges::any_of(m_watchHistory, [&item](const auto& watched) {
                    return watched.first.id == item.id;
                });
            });
        }
        const float chipsH = c.dp(theme::kChipHeight + theme::kGutter);
        ListHeader filters{
            .height = chipsH,
            .draw =
                [this, &screen](Frame& f, ImVec2 origin, float w) {
                    (void)drawSearchChips(f, screen, origin, w);
                },
        };
        drawFeed(frame, screen.feed, ItemStyle::Card, contentMin, max, filters);
    }

    // The bar, as measured on the official app: back, the rounded field with its clear button,
    // the microphone in a circle, then more.
    c.rect({min.x, 0}, {max.x, contentMin.y}, theme::kBackground);
    if (iconButton(frame, Icon::Back, {min.x + c.dp(kBackX), centerY}, theme::kTextPrimary)) {
        later([this] { goBack(); });
    }
    // Filters apply to the results, so "more" opens them only then; it is lit while any filter
    // is on.
    if (iconButton(frame, Icon::MoreVertical, {max.x - c.dp(kMoreRight), centerY},
                   theme::kTextPrimary) &&
        !typing) {
        m_filtersPending = m_filters;
        m_searchFilterDropdown = -1;
        m_searchFiltersModalOpen = true;
    }
    const ImVec2 mic{max.x - c.dp(kMicRight), centerY};
    c.list()->AddCircleFilled(mic, c.dp(kFieldHeight) * 0.5f, theme::kSurface);
    c.icon(Icon::Mic, mic, theme::kIconSize, theme::kTextPrimary);
    if (frame.touch.tapped({mic.x - c.dp(kFieldHeight) * 0.5f, min.y},
                           {mic.x + c.dp(kFieldHeight) * 0.5f, contentMin.y})) {
        m_platform.startVoiceSearch();
    }

    const float fieldX = min.x + c.dp(kFieldX);
    const float fieldRight = max.x - c.dp(kFieldRight);
    const float fieldHeight = c.dp(kFieldHeight);
    c.rect({fieldX, centerY - fieldHeight * 0.5f}, {fieldRight, centerY + fieldHeight * 0.5f},
           theme::kSurface, kFieldHeight * 0.5f);
    const bool hasQuery = m_query[0] != '\0';
    if (hasQuery) {
        const ImVec2 clear{fieldRight - c.dp(kClearRight), centerY};
        c.icon(Icon::Close, clear, kClearIcon, theme::kTextPrimary);
        if (frame.touch.tapped({clear.x - c.dp(kClearRight), clear.y - fieldHeight * 0.5f},
                               {fieldRight, clear.y + fieldHeight * 0.5f})) {
            std::ranges::fill(m_query, '\0');
            m_focusSearch = true;
            m_searchTyping = true;
        }
    }

    ImGui::PushFont(nullptr, c.dp(theme::kTitleSize));
    const ImVec2 padding = ImGui::GetStyle().FramePadding;
    const float textX = fieldX + c.dp(kFieldTextX);
    ImGui::SetCursorScreenPos(
        {textX - padding.x, centerY - ImGui::GetFrameHeight() * 0.5f - c.dp(kFieldTextRise)});
    ImGui::SetNextItemWidth(fieldRight - c.dp(kClearRight) * 2 - textX + padding.x);
    // The field draws only its text: the rounded background is ours.
    ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, IM_COL32(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, IM_COL32(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_Text, theme::kTextPrimary);
    ImGui::PushStyleColor(ImGuiCol_TextDisabled, theme::kTextSecondary);
    const bool modalOpen = m_searchFiltersModalOpen || m_locationDialogOpen ||
                           m_appearanceDialogOpen || m_appearanceConfirmOpen ||
                           m_languageDialogOpen || m_languageConfirmOpen ||
                           !m_searchDeleteTarget.empty();
    bool submitted = false;
    if (modalOpen) {
        const std::string_view shown =
            (m_query[0] != '\0') ? std::string_view(m_query.data()) : tr(Text::SearchHint);
        const ImU32 col = (m_query[0] != '\0') ? theme::kTextPrimary : theme::kTextSecondary;
        c.line({textX, centerY - c.lineHeight(theme::kTitleSize) * 0.5f - c.dp(kFieldTextRise)},
               fieldRight - c.dp(kClearRight) * 2 - textX, theme::kTitleSize, col, shown);
    } else {
        if (m_focusSearch) {
            ImGui::SetKeyboardFocusHere();
            m_focusSearch = false;
        }
        submitted = ImGui::InputTextWithHint(
            "##query", tr(Text::SearchHint).data(), m_query.data(), m_query.size(),
            ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
        if (ImGui::IsItemActivated() || ImGui::IsItemActive()) {
            m_searchTyping = true;
        }
    }
    ImGui::PopStyleColor(5);
    ImGui::PopFont();

    const std::string query(m_query.data());
    if (submitted) {
        later([this, query] { searchFor(query); });
    } else if (typing) {
        requestSuggestions(frame, query);
    }
}

void App::drawSearchSuggestions(Frame& frame, ImVec2 min, ImVec2 max) {
    const Canvas& c = frame.canvas;
    const float row = c.dp(kSuggestionHeight);
    const float gutter = c.dp(theme::kGutter);
    const std::string query(m_query.data());

    // Past searches matching what is typed come first, marked with a clock, then suggestions.
    struct Entry {
        std::string_view text;
        bool past;
    };

    std::vector<Entry> entries;
    for (const auto& past : m_searchHistory) {
        if (entries.size() < kHistoryShown && startsWithCaseInsensitive(past, query)) {
            entries.push_back({past, true});
        }
    }
    if (!query.empty()) {
        for (const auto& suggestion : m_suggestions) {
            if (std::ranges::find(m_searchHistory, suggestion) == m_searchHistory.end()) {
                entries.push_back({suggestion, false});
            }
        }
    }

    const float content = row * static_cast<float>(entries.size()) + gutter;
    m_suggestionsScroller.update(frame.touch, min, max, content, frame.seconds, c.dp(1.0f));
    frame.animating |= m_suggestionsScroller.moving();

    c.list()->PushClipRect(min, max, true);
    float y = min.y - m_suggestionsScroller.offset();
    for (const Entry& entry : entries) {
        if (y + row < min.y) {
            y += row;
            continue;
        }
        if (y > max.y) {
            break;
        }
        const ImVec2 rowMax{max.x, y + row};
        const float centerY = y + row * 0.5f;
        const float iconX = min.x + gutter + c.dp(theme::kIconSize) * 0.5f;
        c.icon(entry.past ? Icon::History : Icon::Search, {iconX, centerY}, theme::kIconSize,
               theme::kTextSecondary);
        const float textX = iconX + c.dp(theme::kIconSize) * 0.5f + gutter;
        const float insert = c.dp(theme::kIconSize) + gutter * 2;
        c.line({textX, centerY - c.lineHeight(theme::kBodySize) * 0.5f}, max.x - insert - textX,
               theme::kBodySize, theme::kTextPrimary, entry.text);
        // The arrow puts the suggestion in the field to go on typing; the row searches it.
        const ImVec2 arrow{max.x - gutter - c.dp(theme::kIconSize) * 0.5f, centerY};
        if (iconButton(frame, Icon::InsertUp, arrow, theme::kTextSecondary)) {
            ImGui::ClearActiveID(); // The field reloads the text when it takes focus again.
            std::ranges::fill(m_query, '\0');
            std::ranges::copy(entry.text.substr(0, m_query.size() - 2), m_query.begin());
            m_query[std::min(entry.text.size(), m_query.size() - 2)] = ' ';
            m_focusSearch = true;
            m_searchTyping = true;
        } else {
            const ImVec2 hitMin{min.x, std::max(y, min.y)};
            const ImVec2 hitMax{max.x - insert, std::min(rowMax.y, max.y)};
            if (entry.past && m_searchDeleteTarget.empty() && !m_suggestionsScroller.moving() &&
                !frame.touch.dragging() && frame.touch.pressed(hitMin, hitMax)) {
                frame.animating = true;
                if (frame.touch.pressDuration() >= 0.45f) {
                    m_searchDeleteTarget = std::string(entry.text);
                    m_searchDeleteWaitRelease = true;
                    ImGui::ClearActiveID();
                }
            }
            if (m_searchDeleteTarget.empty() && !m_suggestionsScroller.moving() &&
                frame.touch.tapped(hitMin, hitMax)) {
                later([this, text = std::string(entry.text)] { searchFor(text); });
            }
        }
        y += row;
    }
    c.list()->PopClipRect();
}

float App::drawSearchChips(Frame& frame, Screen& screen, ImVec2 origin, float width) {
    const Canvas& c = frame.canvas;
    const Canvas medium = c.with(theme::kLabelWeight);
    const float gutter = c.dp(theme::kGutter);
    const float chipH = c.dp(theme::kChipHeight);
    const float topPad = c.dp(4.0f);
    const float gap = c.dp(8.0f);

    struct SearchChip {
        std::string_view label;
    };
    std::array<SearchChip, 6> chips{{
        {"Todo"},
        {"Shorts"},
        {"Sin mirar"},
        {"Videos"},
        {"Subidos recientemente"},
        {"En vivo"},
    }};
    if (m_settings.language == 1) {
        chips = {{
            {"All"},
            {"Shorts"},
            {"Unwatched"},
            {"Videos"},
            {"Recently uploaded"},
            {"Live"},
        }};
    } else if (m_settings.language == 2) {
        chips = {{
            {"Tout"},
            {"Shorts"},
            {"Non regardées"},
            {"Vidéos"},
            {"Mises en ligne récemment"},
            {"En direct"},
        }};
    }

    float chipsWidth = gutter * 2.0f;
    for (std::size_t i = 0; i < chips.size(); ++i) {
        chipsWidth += medium.measure(theme::kBodySize, chips[i].label).x + gutter * 2.0f;
        if (i + 1 < chips.size()) {
            chipsWidth += gap;
        }
    }

    const ImVec2 barMin{origin.x, origin.y};
    const ImVec2 barMax{origin.x + width, origin.y + chipH + gutter};
    m_searchChipsScroller.update(frame.touch, barMin, barMax, chipsWidth, frame.seconds, c.dp(1.0f));
    frame.animating |= m_searchChipsScroller.moving();

    c.list()->PushClipRect(barMin, barMax, true);
    float x = origin.x + gutter - m_searchChipsScroller.offset();
    for (std::size_t i = 0; i < chips.size(); ++i) {
        const int idx = static_cast<int>(i);
        const bool selected = (m_searchChipIndex == idx);
        if (chipButton(frame, chips[i].label, {x, origin.y + topPad}, selected, x) &&
            !m_searchChipsScroller.moving() && !selected) {
            m_searchChipIndex = idx;
            const std::string query = screen.argument;
            innertube::SearchFilters nextFilters{};
            bool nextUnwatched = false;
            switch (idx) {
            case 1:
                nextFilters.type = innertube::ResultType::Short;
                break;
            case 2:
                nextUnwatched = true;
                break;
            case 3:
                nextFilters.type = innertube::ResultType::Video;
                break;
            case 4:
                nextFilters.date = innertube::UploadDate::ThisWeek;
                break;
            case 5:
                nextFilters.live = true;
                break;
            default:
                break;
            }
            later([this, nextFilters, nextUnwatched, idx, query] {
                m_filters = nextFilters;
                if (!m_stack.empty() && m_stack.back().route == Route::Search) {
                    submitSearch(m_stack.back(), query);
                }
                m_searchChipIndex = idx;
                m_searchUnwatched = nextUnwatched;
            });
        }
    }
    c.list()->PopClipRect();
    return chipH + gutter;
}

float App::drawSearchFilters(Frame& frame, Screen& screen, ImVec2 origin, float width) {
    const Canvas& c = frame.canvas;
    const Canvas medium = c.with(Weight::Medium);
    const float gutter = c.dp(theme::kGutter);
    const float chip = c.dp(theme::kChipHeight);
    float y = origin.y + gutter * 0.5f;
    std::optional<innertube::SearchFilters> changed;
    for (const FilterGroup& group : kFilterGroups) {
        medium.text({origin.x + gutter,
                     y + (c.dp(kFilterGroupTitleHeight) - c.lineHeight(theme::kCaptionSize))},
                    theme::kCaptionSize, theme::kTextSecondary, tr(group.title));
        y += c.dp(kFilterGroupTitleHeight) + gutter * 0.5f;
        float x = origin.x + gutter;
        for (const FilterChip& filter : group.chips) {
            // Chips wrap to a new line at the edge.
            const float chipWidth =
                medium.measure(theme::kBodySize, tr(filter.label)).x + gutter * 2;
            if (x > origin.x + gutter && x + chipWidth > origin.x + width - gutter) {
                x = origin.x + gutter;
                y += chip + gutter * 0.5f;
            }
            if (chipButton(frame, tr(filter.label), {x, y}, filter.selected(m_filters), x)) {
                changed = m_filters;
                filter.toggle(*changed);
            }
        }
        y += chip + gutter * 0.5f;
    }
    if (m_filters != innertube::SearchFilters{}) {
        float x = origin.x + gutter;
        if (chipButton(frame, tr(Text::ClearFilters), {x, y}, false, x)) {
            changed = innertube::SearchFilters{};
        }
        y += chip + gutter * 0.5f;
    }
    y += gutter;
    if (changed) {
        later([this, filters = *changed, query = screen.argument] {
            m_filters = filters;
            searchFor(query);
        });
    }
    return y - origin.y;
}

void App::drawSearchDeleteDialog(Frame& frame, ImVec2 min, ImVec2 max) {
    if (m_searchDeleteTarget.empty()) {
        return;
    }
    const Canvas& c = frame.canvas;
    c.rect(min, max, IM_COL32(0, 0, 0, 145));

    const float cardW = std::min((max.x - min.x) - c.dp(80), c.dp(280));
    const float padX = c.dp(24);
    const float padTop = c.dp(22);
    const float padBot = c.dp(12);
    const float innerW = cardW - padX * 2.0f;
    const float titleSize = theme::kTitleSize + 2;
    const float titleH = c.lineHeight(titleSize);
    const float bodySize = theme::kTitleSize - 1;
    const float bodyLineH = c.lineHeight(bodySize);
    const std::string_view prompt = tr(Text::RemoveSearchHistoryPrompt);
    const int promptLines = std::max(1, c.lineCount(innerW, bodySize, prompt, 3));
    const float promptH = bodyLineH * static_cast<float>(promptLines);
    const float btnSize = theme::kBodySize;
    const float btnLineH = c.lineHeight(btnSize);
    const float btnH = c.dp(36);
    const float cardH = padTop + titleH + c.dp(14) + promptH + c.dp(22) + btnH + padBot;

    const ImVec2 cardMin{
        min.x + ((max.x - min.x) - cardW) * 0.5f,
        min.y + ((max.y - min.y) - cardH) * 0.5f,
    };
    const ImVec2 cardMax{cardMin.x + cardW, cardMin.y + cardH};
    c.rect(cardMin, cardMax, IM_COL32(33, 33, 33, 255), c.dp(2));

    float y = cardMin.y + padTop;
    c.line({cardMin.x + padX, y}, innerW, titleSize, theme::kTextPrimary,
           m_searchDeleteTarget);
    y += titleH + c.dp(14);
    c.paragraph({cardMin.x + padX, y}, innerW, bodySize, IM_COL32(235, 235, 235, 255),
                prompt, 3);
    y += promptH + c.dp(22);

    const std::string_view cancelLabel = tr(Text::Cancel);
    const std::string_view removeLabel = tr(Text::RemoveButton);
    const float btnPad = c.dp(12);
    const float removeW = c.measure(btnSize, removeLabel).x + btnPad * 2.0f;
    const float cancelW = c.measure(btnSize, cancelLabel).x + btnPad * 2.0f;
    const ImVec2 removeMax{cardMax.x - c.dp(12), y + btnH};
    const ImVec2 removeMin{removeMax.x - removeW, y};
    const ImVec2 cancelMax{removeMin.x - c.dp(6), y + btnH};
    const ImVec2 cancelMin{cancelMax.x - cancelW, y};

    drawPressed(frame, cancelMin, cancelMax);
    c.line({cancelMin.x + btnPad, y + (btnH - btnLineH) * 0.5f}, cancelW, btnSize,
           theme::kTextPrimary, cancelLabel);
    drawPressed(frame, removeMin, removeMax);
    c.line({removeMin.x + btnPad, y + (btnH - btnLineH) * 0.5f}, removeW, btnSize,
           theme::kTextPrimary, removeLabel);

    if (m_searchDeleteWaitRelease) {
        if (!frame.touch.down()) {
            m_searchDeleteWaitRelease = false;
        }
        return;
    }

    if (frame.touch.tapped(removeMin, removeMax)) {
        const std::string target = m_searchDeleteTarget;
        m_searchDeleteTarget.clear();
        removeSearchHistoryEntry(target);
    } else if (frame.touch.tapped(cancelMin, cancelMax) ||
               (frame.touch.tapped(min, max) && !frame.touch.startedIn(cardMin, cardMax))) {
        m_searchDeleteTarget.clear();
    }
}

void App::drawSearchFiltersModal(Frame& frame, ImVec2 min, ImVec2 max) {
    constexpr float kWidth = 312.0f;
    constexpr float kPadding = 22.0f;

    const Canvas& c = frame.canvas;
    const Canvas medium = c.with(Weight::Medium);
    ImDrawList* list = c.list();

    list->AddRectFilled(min, max, IM_COL32(0x00, 0x00, 0x00, 0x88));

    const float gutter = c.dp(theme::kGutter);
    const float dp = c.dp(1.0f);
    const float width = std::min(c.dp(kWidth), max.x - min.x - gutter * 3.0f);
    const float pad = c.dp(kPadding);

    const bool en = (m_settings.language == 1);
    const bool fr = (m_settings.language == 2);

    const std::string_view titleText =
        en ? "Search filters" : (fr ? "Filtres de recherche" : "Filtros de búsqueda");
    const std::string_view featHeader =
        en ? "Features" : (fr ? "Caractéristiques" : "Características");
    const std::string_view cancelLabel =
        en ? "Cancel" : (fr ? "Annuler" : "Cancelar");
    const std::string_view applyLabel =
        en ? "Apply" : (fr ? "Appliquer" : "Aplicar");

    const std::array<std::string_view, 4> rowLabels{{
        en ? "Type" : (fr ? "Type" : "Tipo"),
        en ? "Duration" : (fr ? "Durée" : "Duración"),
        en ? "Upload date" : (fr ? "Date d'ajout" : "Fecha de carga"),
        en ? "Sort by" : (fr ? "Trier par" : "Prioridad"),
    }};

    const auto typeName = [&](ResultType t) -> std::string_view {
        switch (t) {
        case ResultType::Video: return en ? "Videos" : (fr ? "Vidéos" : "Videos");
        case ResultType::Short: return "Shorts";
        case ResultType::Channel: return en ? "Channels" : (fr ? "Chaînes" : "Canales");
        case ResultType::Playlist: return "Playlists";
        case ResultType::Movie: return en ? "Movies" : (fr ? "Films" : "Películas");
        default: return en ? "All" : (fr ? "Tout" : "Todos");
        }
    };
    const auto durationName = [&](Duration d) -> std::string_view {
        switch (d) {
        case Duration::UnderThreeMinutes:
            return en ? "Under 3 minutes"
                      : (fr ? "Moins de 3 minutes" : "Inferior a 3 minutos");
        case Duration::ThreeToTwentyMinutes:
            return en ? "3 - 20 minutes" : (fr ? "3 à 20 minutes" : "De 3 a 20 minutos");
        case Duration::OverTwentyMinutes:
            return en ? "Over 20 minutes" : (fr ? "Plus de 20 minutes" : "Más de 20 minutos");
        default: return en ? "Any" : (fr ? "Toutes" : "Todas");
        }
    };
    const auto dateName = [&](UploadDate u) -> std::string_view {
        switch (u) {
        case UploadDate::LastHour:
            return en ? "Last hour" : (fr ? "Dernière heure" : "Última hora");
        case UploadDate::Today: return en ? "Today" : (fr ? "Aujourd'hui" : "Hoy");
        case UploadDate::ThisWeek:
            return en ? "This week" : (fr ? "Cette semaine" : "Esta semana");
        case UploadDate::ThisMonth:
            return en ? "This month" : (fr ? "Ce mois-ci" : "Este mes");
        case UploadDate::ThisYear:
            return en ? "This year" : (fr ? "Cette année" : "Este año");
        default:
            return en ? "Anytime" : (fr ? "Indifférente" : "En cualquier momento");
        }
    };
    const auto sortName = [&](bool pop) -> std::string_view {
        if (pop) {
            return en ? "View count" : (fr ? "Nombre de vues" : "Popularidad");
        }
        return en ? "Relevance" : (fr ? "Pertinence" : "Relevancia");
    };

    const std::array<std::string_view, 4> currentValues{{
        typeName(m_filtersPending.type),
        durationName(m_filtersPending.duration),
        dateName(m_filtersPending.date),
        sortName(m_filtersPending.popular),
    }};

    struct FeaturePill {
        std::string_view label;
        bool SearchFilters::* field;
    };
    const std::array<FeaturePill, 11> pills{{
        {en ? "Live" : (fr ? "En direct" : "En vivo"), &SearchFilters::live},
        {"4K", &SearchFilters::fourK},
        {"HD", &SearchFilters::hd},
        {en ? "Subtitles/CC" : (fr ? "Sous-titres" : "Subtítulos"), &SearchFilters::subtitles},
        {"Creative Commons", &SearchFilters::creativeCommons},
        {"360°", &SearchFilters::threeSixty},
        {"VR180", &SearchFilters::vr180},
        {"3D", &SearchFilters::threeD},
        {"HDR", &SearchFilters::hdr},
        {en ? "Location" : (fr ? "Lieu" : "Ubicación"), &SearchFilters::location},
        {en ? "Purchased" : (fr ? "Acheté" : "Compras"), &SearchFilters::purchased},
    }};

    const float titleH = c.lineHeight(theme::kSheetTitleSize);
    const std::array<float, 4> rowHeights{{
        c.dp(42.0f),
        c.dp(42.0f),
        c.dp(54.0f), // Extra height so "Fecha de carga" and "En cualquier momento" wrap cleanly.
        c.dp(42.0f),
    }};
    float rowsTotalH = 0.0f;
    for (float rh : rowHeights) {
        rowsTotalH += rh;
    }

    const float chipH = c.dp(32.0f);
    const float chipGapX = c.dp(8.0f);
    const float chipGapY = c.dp(8.0f);
    const float chipPad = c.dp(13.0f);
    const float maxChipRight = width - pad;

    // Precompute wrapped feature pill rows so modal height fits tightly.
    int pillRows = 1;
    float simX = pad;
    for (const auto& pill : pills) {
        const float pw = medium.measure(theme::kBodySize, pill.label).x + chipPad * 2.0f;
        if (simX > pad && simX + pw > maxChipRight) {
            ++pillRows;
            simX = pad;
        }
        simX += pw + chipGapX;
    }
    const float pillsTotalH =
        static_cast<float>(pillRows) * chipH + static_cast<float>(pillRows - 1) * chipGapY;

    const float footerH = c.dp(50.0f);
    const float featTitleH = c.lineHeight(theme::kBodySize);
    const float height = pad + titleH + c.dp(12.0f) + rowsTotalH + c.dp(12.0f) +
                         featTitleH + c.dp(10.0f) + pillsTotalH + c.dp(16.0f) + footerH;

    const ImVec2 panelMin{(min.x + max.x - width) * 0.5f,
                          (min.y + max.y - height) * 0.5f};
    const ImVec2 panelMax{panelMin.x + width, panelMin.y + height};

    c.rect(panelMin, panelMax, theme::kSurfaceRaised, c.dp(4.0f));

    float y = panelMin.y + pad;
    medium.text({panelMin.x + pad, y}, theme::kSheetTitleSize, theme::kTextPrimary, titleText);
    y += titleH + c.dp(12.0f);

    const float labelW = c.dp(84.0f);
    const float valueX = panelMin.x + pad + labelW + c.dp(10.0f);
    const float chevronX = panelMax.x - pad - c.dp(6.0f);
    const float bodyLineH = c.lineHeight(theme::kBodySize);
    const float valLineH = c.lineHeight(theme::kTitleSize);

    std::array<float, 4> rowTops{};
    for (int i = 0; i < 4; ++i) {
        const float rh = rowHeights[static_cast<std::size_t>(i)];
        rowTops[static_cast<std::size_t>(i)] = y;
        const ImVec2 rowMin{panelMin.x, y};
        const ImVec2 rowMax{panelMax.x, y + rh};
        if (m_searchFilterDropdown < 0) {
            drawPressed(frame, rowMin, rowMax);
        }

        const std::string_view lbl = rowLabels[static_cast<std::size_t>(i)];
        const std::string_view val = currentValues[static_cast<std::size_t>(i)];
        const float valMaxW = chevronX - c.dp(12.0f) - valueX;

        if (i == 2) {
            // Wrap "Fecha de carga" and "En cualquier momento" into at most 2 clean lines.
            const bool lblTwoLines = c.measure(theme::kBodySize, lbl).x > labelW;
            const float lblTop = y + (rh - bodyLineH * (lblTwoLines ? 2.0f : 1.0f)) * 0.5f;
            c.paragraph({panelMin.x + pad, lblTop}, labelW, theme::kBodySize,
                        theme::kTextSecondary, lbl, 2);

            const bool valTwoLines = c.measure(theme::kTitleSize, val).x > valMaxW;
            const float valTop = y + (rh - valLineH * (valTwoLines ? 2.0f : 1.0f)) * 0.5f;
            c.paragraph({valueX, valTop}, valMaxW, theme::kTitleSize, theme::kTextPrimary, val, 2);
        } else {
            c.text({panelMin.x + pad, y + (rh - bodyLineH) * 0.5f}, theme::kBodySize,
                   theme::kTextSecondary, lbl);
            c.line({valueX, y + (rh - valLineH) * 0.5f}, valMaxW, theme::kTitleSize,
                   theme::kTextPrimary, val);
        }

        const float cy = y + rh * 0.5f;
        const float cw = c.dp(4.5f);
        const float ch = c.dp(2.5f);
        list->AddLine({chevronX - cw, cy - ch}, {chevronX, cy + ch}, theme::kTextSecondary,
                      std::max(1.2f, 1.5f * dp));
        list->AddLine({chevronX, cy + ch}, {chevronX + cw, cy - ch}, theme::kTextSecondary,
                      std::max(1.2f, 1.5f * dp));

        if (m_searchFilterDropdown < 0 && m_touch.tapped(rowMin, rowMax)) {
            m_searchFilterDropdown = i;
        }
        y += rh;
    }

    // Features section ("Características") with wrapped YouTube-style blue-outlined pill chips.
    y += c.dp(12.0f);
    c.text({panelMin.x + pad, y}, theme::kBodySize, theme::kTextSecondary, featHeader);
    y += featTitleH + c.dp(10.0f);

    float px = panelMin.x + pad;
    const float absRight = panelMax.x - pad;
    for (const auto& pill : pills) {
        const float tw = medium.measure(theme::kBodySize, pill.label).x;
        const float pw = tw + chipPad * 2.0f;
        if (px > panelMin.x + pad + 1.0f && px + pw > absRight) {
            px = panelMin.x + pad;
            y += chipH + chipGapY;
        }
        const ImVec2 pMin{px, y};
        const ImVec2 pMax{px + pw, y + chipH};
        const bool active = m_filtersPending.*(pill.field);
        const float rad = chipH * 0.5f;
        if (active) {
            list->AddRectFilled(pMin, pMax, theme::kLink, rad);
        } else {
            list->AddRect(pMin, pMax, theme::kLink, rad, std::max(1.2f, 1.25f * dp));
        }
        medium.text({px + chipPad, y + (chipH - bodyLineH) * 0.5f}, theme::kBodySize,
                    active ? theme::kTextOnLight : theme::kLink, pill.label);
        if (m_searchFilterDropdown < 0 && m_touch.tapped(pMin, pMax)) {
            m_filtersPending.*(pill.field) = !active;
        }
        px += pw + chipGapX;
    }

    // Footer divider + Cancelar / Aplicar in blue.
    const float footerTop = panelMax.y - footerH;
    list->AddLine({panelMin.x, footerTop}, {panelMax.x, footerTop}, theme::kDivider,
                  std::max(1.0f, dp));

    const float btnH = c.dp(36.0f);
    const float btnY = footerTop + (footerH - btnH) * 0.5f;
    const float applyW = medium.measure(theme::kBodySize, applyLabel).x + c.dp(24.0f);
    const float cancelW = medium.measure(theme::kBodySize, cancelLabel).x + c.dp(24.0f);

    const ImVec2 applyMax{panelMax.x - c.dp(12.0f), btnY + btnH};
    const ImVec2 applyMin{applyMax.x - applyW, btnY};
    const ImVec2 cancelMax{applyMin.x - c.dp(6.0f), btnY + btnH};
    const ImVec2 cancelMin{cancelMax.x - cancelW, btnY};

    if (m_searchFilterDropdown < 0) {
        drawPressed(frame, cancelMin, cancelMax);
        drawPressed(frame, applyMin, applyMax);
    }

    medium.text({cancelMin.x + c.dp(12.0f), btnY + (btnH - bodyLineH) * 0.5f}, theme::kBodySize,
                theme::kLink, cancelLabel);
    medium.text({applyMin.x + c.dp(12.0f), btnY + (btnH - bodyLineH) * 0.5f}, theme::kBodySize,
                theme::kLink, applyLabel);

    if (m_searchFilterDropdown < 0) {
        if (m_touch.tapped(cancelMin, cancelMax)) {
            m_searchFiltersModalOpen = false;
            return;
        }
        if (m_touch.tapped(applyMin, applyMax)) {
            m_filters = m_filtersPending;
            m_searchFiltersModalOpen = false;
            m_searchFilterDropdown = -1;
            int chipIdx = -1;
            if (m_filters == innertube::SearchFilters{}) {
                chipIdx = 0;
            } else if (m_filters == innertube::SearchFilters{.type = ResultType::Short}) {
                chipIdx = 1;
            } else if (m_filters == innertube::SearchFilters{.type = ResultType::Video}) {
                chipIdx = 3;
            } else if (m_filters == innertube::SearchFilters{.date = UploadDate::ThisWeek}) {
                chipIdx = 4;
            } else if (m_filters == innertube::SearchFilters{.live = true}) {
                chipIdx = 5;
            }
            const std::string query(m_query.data());
            later([this, query, chipIdx] {
                if (!m_stack.empty() && m_stack.back().route == Route::Search && !query.empty()) {
                    submitSearch(m_stack.back(), query);
                }
                m_searchChipIndex = chipIdx;
            });
            return;
        }
    }

    // Floating dropdown menu when one of the 4 selector rows is open.
    if (m_searchFilterDropdown >= 0) {
        const float itemH = c.dp(44.0f);
        const float menuX = valueX - c.dp(6.0f);
        const float menuW = panelMax.x - c.dp(14.0f) - menuX;
        float menuY = rowTops[static_cast<std::size_t>(m_searchFilterDropdown)];

        struct DropOpt {
            std::string_view label;
            int val;
        };
        std::array<DropOpt, 6> opts{};
        int count = 0;
        if (m_searchFilterDropdown == 0) {
            count = 6;
            opts = {{
                {typeName(ResultType::Any), static_cast<int>(ResultType::Any)},
                {typeName(ResultType::Video), static_cast<int>(ResultType::Video)},
                {typeName(ResultType::Short), static_cast<int>(ResultType::Short)},
                {typeName(ResultType::Channel), static_cast<int>(ResultType::Channel)},
                {typeName(ResultType::Playlist), static_cast<int>(ResultType::Playlist)},
                {typeName(ResultType::Movie), static_cast<int>(ResultType::Movie)},
            }};
        } else if (m_searchFilterDropdown == 1) {
            count = 4;
            opts[0] = {durationName(Duration::Any), static_cast<int>(Duration::Any)};
            opts[1] = {durationName(Duration::UnderThreeMinutes),
                       static_cast<int>(Duration::UnderThreeMinutes)};
            opts[2] = {durationName(Duration::ThreeToTwentyMinutes),
                       static_cast<int>(Duration::ThreeToTwentyMinutes)};
            opts[3] = {durationName(Duration::OverTwentyMinutes),
                       static_cast<int>(Duration::OverTwentyMinutes)};
        } else if (m_searchFilterDropdown == 2) {
            count = 6;
            opts = {{
                {dateName(UploadDate::Any), static_cast<int>(UploadDate::Any)},
                {dateName(UploadDate::LastHour), static_cast<int>(UploadDate::LastHour)},
                {dateName(UploadDate::Today), static_cast<int>(UploadDate::Today)},
                {dateName(UploadDate::ThisWeek), static_cast<int>(UploadDate::ThisWeek)},
                {dateName(UploadDate::ThisMonth), static_cast<int>(UploadDate::ThisMonth)},
                {dateName(UploadDate::ThisYear), static_cast<int>(UploadDate::ThisYear)},
            }};
        } else {
            count = 2;
            opts[0] = {sortName(false), 0};
            opts[1] = {sortName(true), 1};
        }

        const float menuH = itemH * static_cast<float>(count);
        if (menuY + menuH > panelMax.y - c.dp(8.0f)) {
            menuY = std::max(panelMin.y + c.dp(8.0f), panelMax.y - c.dp(8.0f) - menuH);
        }
        const ImVec2 mMin{menuX, menuY};
        const ImVec2 mMax{menuX + menuW, menuY + menuH};
        c.rect(mMin, mMax, theme::isDark ? IM_COL32(0x2b, 0x2b, 0x2b, 0xff) : theme::kSurfaceRaised,
               0.0f);

        bool tappedInside = false;
        for (int k = 0; k < count; ++k) {
            const float oy = menuY + itemH * static_cast<float>(k);
            const ImVec2 oMin{menuX, oy};
            const ImVec2 oMax{menuX + menuW, oy + itemH};
            drawPressed(frame, oMin, oMax);
            c.text({menuX + c.dp(16.0f), oy + (itemH - c.lineHeight(theme::kTitleSize)) * 0.5f},
                   theme::kTitleSize, theme::kTextPrimary, opts[static_cast<std::size_t>(k)].label);
            if (m_touch.tapped(oMin, oMax)) {
                tappedInside = true;
                const int v = opts[static_cast<std::size_t>(k)].val;
                if (m_searchFilterDropdown == 0) {
                    m_filtersPending.type = static_cast<ResultType>(v);
                } else if (m_searchFilterDropdown == 1) {
                    m_filtersPending.duration = static_cast<Duration>(v);
                } else if (m_searchFilterDropdown == 2) {
                    m_filtersPending.date = static_cast<UploadDate>(v);
                } else {
                    m_filtersPending.popular = (v != 0);
                }
                m_searchFilterDropdown = -1;
            }
        }
        if (!tappedInside && m_touch.tapped(min, max)) {
            m_searchFilterDropdown = -1;
        }
    }
}
} // namespace sloptube::app
