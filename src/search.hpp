#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace palette {

inline constexpr std::size_t ResultLimit = 100;
inline constexpr std::size_t QueryLimit = 32767;
inline constexpr std::size_t QuickActionLimit = 256;

enum class Field { Name, Extension, Path };

struct Term {
    Field field;
    std::wstring text;
    std::wstring folded;
};

struct Query {
    std::vector<Term> terms;
    std::wstring location;
    std::wstring everything_text(bool prefer_prefix = false) const;
};

struct Hit {
    std::wstring name;
    std::wstring path;
    bool directory;

    bool operator==(const Hit&) const = default;
};

struct Matches {
    std::vector<Hit> items;
    std::uint64_t total = 0;
};

struct Cancellation {
    const std::atomic<std::uint64_t>* current = nullptr;
    std::uint64_t request = 0;

    bool requested() const noexcept {
        return current && current->load(std::memory_order_relaxed) != request;
    }
};

std::wstring Fold(std::wstring_view text);
std::wstring_view FoldInto(std::wstring_view text, wchar_t* buffer, int capacity);
Query ParseQuery(std::wstring_view text);
std::wstring_view ParentPath(std::wstring_view path);
std::wstring ExtendedPath(std::wstring_view path);
bool IsAbsolutePath(std::wstring_view path);

// A smaller score is a better match. A negative score means the name failed a filter.
int NameScore(std::wstring_view folded_name, bool directory, const Query& query);
void SortHits(std::vector<Hit>& hits, const Query& query);

} // namespace palette
