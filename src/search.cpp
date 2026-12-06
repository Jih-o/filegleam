#include "search.hpp"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cwctype>
#include <tuple>

namespace palette {

std::wstring_view FoldInto(std::wstring_view text, wchar_t* buffer, int capacity) {
    if (text.empty() || text.size() > static_cast<std::size_t>(capacity)) {
        return text;
    }

    bool ascii = true;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const wchar_t character = text[i];
        ascii &= character < 128;
        buffer[i] = character >= L'a' && character <= L'z' ? character - (L'a' - L'A') : character;
    }
    if (ascii) {
        return {buffer, text.size()};
    }

    const int count = LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_UPPERCASE, text.data(),
        static_cast<int>(text.size()), buffer, capacity, nullptr, nullptr, 0);
    if (count > 0) {
        return {buffer, static_cast<std::size_t>(count)};
    }
    for (std::size_t i = 0; i < text.size(); ++i) {
        buffer[i] = static_cast<wchar_t>(std::towupper(text[i]));
    }
    return {buffer, text.size()};
}

std::wstring Fold(std::wstring_view text) {
    std::array<wchar_t, 512> buffer;
    if (text.size() <= buffer.size()) {
        return std::wstring(FoldInto(text, buffer.data(), static_cast<int>(buffer.size())));
    }
    std::wstring storage(text.size() * 2, L'\0');
    const auto folded = FoldInto(text, storage.data(), static_cast<int>(storage.size()));
    if (folded.data() != storage.data()) {
        return std::wstring(folded);
    }
    storage.resize(folded.size());
    return storage;
}

namespace {

std::wstring_view TrimQuery(std::wstring_view text) {
    while (!text.empty() && std::iswspace(text.front())) text.remove_prefix(1);
    while (!text.empty() && std::iswspace(text.back())) text.remove_suffix(1);
    return text;
}

std::wstring NormalizeLocation(std::wstring_view value) {
    if (value.size() < 2 || (value[1] != L':' && value.front() != L'\\' && value.front() != L'/')) return {};
    std::wstring path(value);
    std::replace(path.begin(), path.end(), L'/', L'\\');
    if (path.starts_with(L"\\\\?\\")) {
        path.erase(0, 4);
        if (path.size() >= 4 && Fold(std::wstring_view(path).substr(0, 4)) == L"UNC\\") path.replace(0, 4, L"\\\\");
        else if (path.size() < 3 || path[1] != L':') return {};
    }
    if (path.size() == 2 && path[1] == L':') path += L'\\';
    if (!IsAbsolutePath(path) || path.find_first_of(L"\"<>|*?") != std::wstring::npos ||
        path.find(L':', path[1] == L':' ? 2 : 0) != std::wstring::npos) return {};
    return path;
}

Query ParseTerms(std::wstring_view text) {
    Query query;
    std::wstring token;
    const auto append = [&] {
        if (token.empty()) {
            return;
        }
        Field field = Field::Name;
        std::wstring folded = Fold(token);
        std::size_t prefix = 0;
        if (folded.starts_with(L"EXT:")) {
            field = Field::Extension;
            prefix = token.size() > 4 && token[4] == L'.' ? 5 : 4;
        } else if (folded.starts_with(L"PATH:")) {
            field = Field::Path;
            prefix = 5;
        } else if (token.find_first_of(L"\\/") != std::wstring::npos ||
            (token.size() == 2 && token[1] == L':')) {
            field = Field::Path;
        }
        token.erase(0, prefix);
        if (field == Field::Path) {
            std::replace(token.begin(), token.end(), L'/', L'\\');
        }
        if (!token.empty()) {
            query.terms.push_back({field, token, Fold(token)});
        }
        token.clear();
    };

    bool quoted = false;
    for (const auto character : text) {
        if (character == L'"') {
            quoted = !quoted;
        } else if (!quoted && std::iswspace(character)) {
            append();
        } else {
            token += character;
        }
    }
    append();
    return query;
}

} // namespace

Query ParseQuery(std::wstring_view text) {
    text = TrimQuery(text.substr(0, QueryLimit));
    std::wstring_view candidate = text, filters;
    if (candidate.starts_with(L'"')) {
        candidate.remove_prefix(1);
        const auto end = candidate.find(L'"');
        if (end != candidate.npos) {
            filters = TrimQuery(candidate.substr(end + 1));
            candidate = candidate.substr(0, end);
        }
    } else if (candidate.size() > 1 && (candidate[1] == L':' || candidate.starts_with(L"\\\\") || candidate.starts_with(L"//"))) {
        // A pasted path may contain ordinary spaces. Only an explicit filter
        // ends the path here. Quoting the folder also permits bare name terms.
        for (std::size_t i = 1; i < text.size(); ++i) {
            if (!std::iswspace(text[i - 1]) || (text[i] != L'e' && text[i] != L'E' && text[i] != L'p' && text[i] != L'P')) continue;
            const auto prefix = Fold(text.substr(i, 5));
            if (prefix.starts_with(L"EXT:") || prefix == L"PATH:") {
                filters = text.substr(i);
                candidate = TrimQuery(text.substr(0, i));
                break;
            }
        }
    }
    auto location = NormalizeLocation(candidate);
    if (location.empty()) return ParseTerms(text);
    if (!filters.empty()) {
        auto query = ParseTerms(filters);
        if (location.back() != L'\\') location += L'\\';
        query.terms.insert(query.terms.begin(), {Field::Path, location, Fold(location)});
        return query;
    }
    // Keep the legacy "C:\Photos invoice" spelling as a fallback, within that folder only.
    auto query = ParseTerms(text);
    if (text.front() != L'"' && query.terms.size() > 1 && query.terms.front().field == Field::Path &&
        std::all_of(query.terms.begin() + 1, query.terms.end(), [](const Term& t) { return t.field == Field::Name; })) {
        auto& scope = query.terms.front();
        if (!scope.text.ends_with(L'\\')) {
            scope.text += L'\\';
            scope.folded += L'\\';
        }
    } else {
        query.terms.clear();
    }
    query.location = std::move(location);
    return query;
}

std::wstring Query::everything_text(bool prefer_prefix) const {
    std::wstring text;
    for (const auto& term : terms) {
        if (!text.empty()) {
            text += L' ';
        }
        if (term.field == Field::Extension) {
            text += L"ext:";
        } else if (term.field == Field::Path) {
            text += L"path:";
        } else if (prefer_prefix) {
            text += L"startwith:";
        }
        text += L'"';
        text += term.text;
        text += L'"';
    }
    return text;
}

std::wstring_view ParentPath(std::wstring_view path) {
    const auto last = path.find_last_of(L"\\/");
    if (last == std::wstring_view::npos) {
        return {};
    }
    return path.substr(0, last == 2 && path[1] == L':' ? 3 : last);
}

bool IsAbsolutePath(std::wstring_view path) {
    if (path.size() >= 3 && path[1] == L':' && path[2] == L'\\' &&
        ((path[0] >= L'A' && path[0] <= L'Z') || (path[0] >= L'a' && path[0] <= L'z'))) {
        return true;
    }
    if (!path.starts_with(L"\\\\") || path.starts_with(L"\\\\.\\") || path.starts_with(L"\\\\?\\")) {
        return false;
    }
    const auto separator = path.find(L'\\', 2);
    return separator != std::wstring_view::npos && separator > 2 && separator + 1 < path.size();
}

std::wstring ExtendedPath(std::wstring_view path) {
    if (path.starts_with(L"\\\\")) {
        return L"\\\\?\\UNC\\" + std::wstring(path.substr(2));
    }
    return L"\\\\?\\" + std::wstring(path);
}

int NameScore(std::wstring_view name, bool directory, const Query& query) {
    int score = 0;
    const auto dot = name.find_last_of(L'.');
    const auto stem = directory || dot == 0 ? name : name.substr(0, dot);
    for (const auto& term : query.terms) {
        switch (term.field) {
        case Field::Path:
            break;
        case Field::Extension:
            if (directory || dot == std::wstring_view::npos || dot == 0 || name.substr(dot + 1) != term.folded) {
                return -1;
            }
            break;
        case Field::Name: {
            const auto position = name.find(term.folded);
            if (position == std::wstring_view::npos) {
                return -1;
            }
            if (name == term.folded || stem == term.folded) {
                break;
            }
            score += position == 0 ? 1 : 2 + static_cast<int>(position);
            break;
        }
        }
    }
    return score;
}

void SortHits(std::vector<Hit>& hits, const Query& query) {
    struct RankedHit {
        Hit hit;
        int score;
    };
    std::vector<RankedHit> ranked;
    ranked.reserve(hits.size());
    for (auto& hit : hits) {
        const auto score = NameScore(Fold(hit.name), hit.directory, query);
        ranked.push_back({std::move(hit), score < 0 ? 10000 : score});
    }
    std::stable_sort(ranked.begin(), ranked.end(), [](const RankedHit& a, const RankedHit& b) {
        return std::tuple(a.score, a.hit.name.size(), a.hit.path.size()) <
            std::tuple(b.score, b.hit.name.size(), b.hit.path.size());
    });
    hits.clear();
    for (auto& entry : ranked) {
        hits.push_back(std::move(entry.hit));
    }
}

} // namespace palette
