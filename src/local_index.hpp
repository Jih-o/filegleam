#pragma once

#include "search.hpp"

#include <memory>

namespace palette {

struct LocalStatus {
    std::uint64_t entries = 0;
    unsigned ready_roots = 0;
    unsigned ntfs_roots = 0;
    unsigned total_roots = 0;
    unsigned unavailable_roots = 0;
    std::uint64_t revision = 0;
};

class LocalIndex {
public:
    explicit LocalIndex(std::wstring root = {});
    ~LocalIndex();
    LocalIndex(const LocalIndex&) = delete;
    LocalIndex& operator=(const LocalIndex&) = delete;

    LocalStatus status() const;
    Matches search(const Query& query, Cancellation cancel = {}) const;

private:
    class Volume;
    std::vector<std::unique_ptr<Volume>> volumes_;
};

} // namespace palette
