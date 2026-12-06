#include "local_index.hpp"

#include <windows.h>
#include <winioctl.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <limits>
#include <mutex>
#include <optional>
#include <queue>
#include <shared_mutex>
#include <span>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <utility>

namespace palette {
namespace {

constexpr DWORD ShareAll = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
constexpr auto BufferSize = 1024 * 1024;
constexpr std::uint64_t FolderRootId = 1;
constexpr DWORD JournalReasons = USN_REASON_FILE_CREATE | USN_REASON_FILE_DELETE | USN_REASON_RENAME_NEW_NAME;

class Handle {
public:
    explicit Handle(HANDLE value = nullptr) : value_(value) {}
    ~Handle() { if (*this) CloseHandle(value_); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    explicit operator bool() const { return value_ && value_ != INVALID_HANDLE_VALUE; }
    HANDLE get() const { return value_; }

private:
    HANDLE value_;
};

std::wstring Join(std::wstring_view parent, std::wstring_view name) {
    std::wstring path(parent);
    if (!path.empty() && path.back() != L'\\') {
        path += L'\\';
    }
    path += name;
    return path;
}

struct Candidate {
    int score;
    Hit hit;

    bool operator<(const Candidate& other) const {
        return std::tuple(score, hit.name.size(), hit.path.size(), std::wstring_view(hit.path)) <
            std::tuple(other.score, other.hit.name.size(), other.hit.path.size(), std::wstring_view(other.hit.path));
    }
};

using BestHits = std::priority_queue<Candidate>;

class Catalog {
public:
    Catalog(std::wstring root, std::uint64_t root_id, bool index_children)
        : root_(std::move(root)), root_id_(root_id), children_indexed_(index_children) {}

    void upsert(std::uint64_t id, std::uint64_t parent, std::wstring_view name, DWORD attributes) {
        if (id == root_id_ || name.empty() || name.size() > 255 || !parent) {
            return;
        }
        const bool directory = (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        const auto existing = slots_.find(id);
        if (existing != slots_.end()) {
            Entry& entry = entries_[existing->second];
            if (entry.parent != parent || name_of(entry) != name || entry.directory != directory) {
                if (children_indexed_ && entry.parent != parent) {
                    detach(entry.parent, existing->second);
                    children_[parent].push_back(existing->second);
                }
                stale_characters_ += entry.length + entry.folded_length;
                entry = make_entry(parent, name, directory);
            }
            return;
        }
        const auto slot = static_cast<std::uint32_t>(entries_.size());
        entries_.push_back(make_entry(parent, name, directory));
        ids_.push_back(id);
        slots_.emplace(id, slot);
        if (children_indexed_) {
            children_[parent].push_back(slot);
        }
    }

    std::uint64_t add_file(std::uint64_t parent, std::wstring_view name, DWORD attributes) {
        const auto id = next_id_++;
        upsert(id, parent, name, attributes);
        return id;
    }

    void erase(std::uint64_t id) {
        if (const auto it = slots_.find(id); it != slots_.end()) {
            auto& entry = entries_[it->second];
            if (children_indexed_) detach(entry.parent, it->second);
            stale_characters_ += entry.length + entry.folded_length;
            entry.length = 0;
            slots_.erase(it);
        }
    }

    void erase_folder_entry(std::uint64_t id) {
        std::vector<std::uint64_t> pending{id};
        while (!pending.empty()) {
            const auto current = pending.back();
            pending.pop_back();
            if (const auto children = children_.find(current); children != children_.end()) {
                for (const auto slot : children->second) {
                    if (entries_[slot].length) {
                        pending.push_back(ids_[slot]);
                    }
                }
                children_.erase(children);
            }
            erase(current);
        }
    }

    std::uint64_t find_child(std::uint64_t parent, std::wstring_view name, bool ignore_case) const {
        const auto it = children_.find(parent);
        if (it == children_.end()) {
            return 0;
        }
        std::uint64_t fallback = 0;
        std::array<wchar_t, 512> buffer;
        const auto folded = ignore_case ? FoldInto(name, buffer.data(), static_cast<int>(buffer.size())) : name;
        for (const auto slot : it->second) {
            const auto& entry = entries_[slot];
            if (!entry.length) {
                continue;
            }
            if (name_of(entry) == name) {
                return ids_[slot];
            }
            if (ignore_case && folded_of(entry) == folded) {
                fallback = ids_[slot];
            }
        }
        return fallback;
    }

    std::uint64_t find_folder(std::wstring_view relative) const {
        auto parent = root_id_;
        while (!relative.empty()) {
            const auto separator = relative.find(L'\\');
            parent = find_child(parent, relative.substr(0, separator), true);
            const auto current = slots_.find(parent);
            if (current == slots_.end() || !entries_[current->second].directory) {
                return 0;
            }
            if (separator == std::wstring_view::npos) {
                break;
            }
            relative.remove_prefix(separator + 1);
        }
        return parent;
    }

    const std::wstring& root() const { return root_; }
    std::size_t size() const { return slots_.size(); }

    std::optional<Matches> search_location(std::wstring_view path, Cancellation cancel) {
        const bool contents_only = path.ends_with(L'\\');
        if (contents_only) path.remove_suffix(1);
        auto base = std::wstring_view(root_);
        if (base.ends_with(L'\\')) base.remove_suffix(1);
        const auto begins_at = [](std::wstring_view value, std::wstring_view prefix) {
            return value.size() >= prefix.size() &&
                (value.size() == prefix.size() || value[prefix.size()] == L'\\') &&
                CompareStringOrdinal(value.data(), static_cast<int>(prefix.size()),
                    prefix.data(), static_cast<int>(prefix.size()), TRUE) == CSTR_EQUAL;
        };
        const bool under_root = begins_at(path, base);
        if (!under_root && !begins_at(base, path)) return std::nullopt;
        if (!ensure_children(cancel)) return Matches{};

        Matches matches;
        auto id = root_id_;
        auto rest = under_root && path.size() > base.size() ? path.substr(base.size() + 1) : std::wstring_view{};
        const auto emit = [&](std::uint32_t slot) {
            ++matches.total;
            if (matches.items.size() == ResultLimit) return;
            const auto& entry = entries_[slot];
            const auto name = name_of(entry);
            matches.items.push_back({std::wstring(name), Join(full_folder(entry.parent), name), entry.directory});
        };
        while (!rest.empty()) {
            const auto sep = rest.find(L'\\');
            const auto name = rest.substr(0, sep);
            const auto child = find_child(id, name, true);
            if (!child) {
                if (sep == rest.npos && !contents_only) {
                    const auto prefix = Fold(name);
                    if (auto it = children_.find(id); it != children_.end()) {
                        for (const auto slot : it->second) {
                            if (cancel.requested()) return Matches{};
                            if (folded_of(entries_[slot]).starts_with(prefix)) emit(slot);
                        }
                    }
                }
                return matches;
            }
            id = child;
            if (sep == rest.npos) break;
            if (!entries_[slots_.at(id)].directory) return matches;
            rest.remove_prefix(sep + 1);
        }
        if (id == root_id_) {
            if (!under_root || !contents_only) {
                const auto name = base.substr(base.rfind(L'\\') + 1);
                matches.items.push_back({std::wstring(name), root_, true});
                ++matches.total;
            }
        } else {
            const auto slot = slots_.at(id);
            if (!contents_only) emit(slot);
            if (!entries_[slot].directory) return matches;
        }
        const auto known_total = matches.total + slots_.size();
        std::queue<std::uint64_t> folders;
        folders.push(id);
        while (!folders.empty()) {
            const auto branch = children_.find(folders.front());
            folders.pop();
            if (branch == children_.end()) continue;
            for (const auto slot : branch->second) {
                if (cancel.requested()) return Matches{};
                emit(slot);
                if (id == root_id_ && matches.items.size() == ResultLimit) {
                    matches.total = known_total;
                    return matches;
                }
                if (entries_[slot].directory) folders.push(ids_[slot]);
            }
        }
        return matches;
    }

    void compact_if_needed() {
        if (entries_.size() - slots_.size() <= std::max<std::size_t>(16384, entries_.size() / 4) &&
            stale_characters_ <= std::max<std::size_t>(1024 * 1024, characters_.size() / 3)) {
            return;
        }
        Catalog compacted(root_, root_id_, children_indexed_);
        compacted.next_id_ = next_id_;
        compacted.entries_.reserve(slots_.size());
        compacted.ids_.reserve(slots_.size());
        compacted.slots_.reserve(slots_.size());
        compacted.characters_.reserve(characters_.size() - stale_characters_);
        for (std::size_t slot = 0; slot < entries_.size(); ++slot) {
            const auto& entry = entries_[slot];
            if (entry.length) {
                compacted.upsert(ids_[slot], entry.parent, name_of(entry), entry.directory ? FILE_ATTRIBUTE_DIRECTORY : 0);
            }
        }
        *this = std::move(compacted);
    }

    void collect(const Query& query, BestHits& best, std::uint64_t& total, Cancellation cancel) const {
        const bool filter_paths = std::ranges::any_of(query.terms, [](const Term& term) { return term.field == Field::Path; });
        std::unordered_map<std::uint64_t, std::wstring> folded_parents;
        for (std::size_t slot = 0; slot < entries_.size(); ++slot) {
            if ((slot & 4095) == 0 && cancel.requested()) {
                return;
            }
            const auto& entry = entries_[slot];
            if (!entry.length) {
                continue;
            }
            const int score = NameScore(folded_of(entry), entry.directory, query);
            if (score < 0) {
                continue;
            }
            if (filter_paths && !match_path(entry, query, folded_parents)) {
                continue;
            }
            ++total;
            if (best.size() == ResultLimit && (score > best.top().score ||
                (score == best.top().score && entry.length > best.top().hit.name.size()))) {
                continue;
            }
            auto parent = full_folder(entry.parent);
            if (parent.empty()) {
                continue;
            }
            const auto name = name_of(entry);
            Candidate hit{score, {std::wstring(name), Join(parent, name), entry.directory}};
            if (best.size() < ResultLimit) {
                best.push(std::move(hit));
            } else if (hit < best.top()) {
                best.pop();
                best.push(std::move(hit));
            }
        }
    }

private:
    void detach(std::uint64_t parent, std::uint32_t slot) {
        if (auto it = children_.find(parent); it != children_.end()) {
            std::erase(it->second, slot);
            if (it->second.empty()) children_.erase(it);
        }
    }

    bool ensure_children(Cancellation cancel) {
        if (children_indexed_) return true;
        // Defer the NTFS parent lookup table until the first absolute path query on this volume.
        decltype(children_) built;
        for (std::uint32_t i = 0; i < entries_.size(); ++i) {
            if ((i & 4095) == 0 && cancel.requested()) return false;
            if (entries_[i].length) built[entries_[i].parent].push_back(i);
        }
        children_.swap(built);
        children_indexed_ = true;
        return true;
    }

    struct Entry {
        std::uint64_t parent;
        std::uint32_t offset;
        std::uint16_t length;
        std::uint16_t folded_length;
        bool directory;
    };

    Entry make_entry(std::uint64_t parent, std::wstring_view name, bool directory) {
        std::array<wchar_t, 512> buffer;
        const auto folded = FoldInto(name, buffer.data(), static_cast<int>(buffer.size()));
        const bool same = name == folded;
        const Entry entry{parent, static_cast<std::uint32_t>(characters_.size()),
            static_cast<std::uint16_t>(name.size()), static_cast<std::uint16_t>(same ? 0 : folded.size()), directory};
        characters_.append(name);
        if (!same) {
            characters_.append(folded);
        }
        return entry;
    }

    std::wstring_view name_of(const Entry& entry) const {
        return {characters_.data() + entry.offset, entry.length};
    }

    std::wstring_view folded_of(const Entry& entry) const {
        if (!entry.folded_length) {
            return name_of(entry);
        }
        return {characters_.data() + entry.offset + entry.length, entry.folded_length};
    }

    std::wstring full_folder(std::uint64_t id) const {
        std::vector<std::wstring_view> segments;
        std::size_t length = root_.size();
        while (id != root_id_) {
            const auto current = slots_.find(id);
            if (current == slots_.end() || length >= 32767) {
                return {};
            }
            const auto& entry = entries_[current->second];
            if (!entry.directory || id == entry.parent) {
                return {};
            }
            segments.push_back(name_of(entry));
            length += entry.length + 1;
            id = entry.parent;
        }
        std::wstring path = root_;
        path.reserve(length);
        for (auto it = segments.rbegin(); it != segments.rend(); ++it) {
            if (path.back() != L'\\') {
                path += L'\\';
            }
            path += *it;
        }
        return path;
    }

    bool match_path(const Entry& entry, const Query& query,
        std::unordered_map<std::uint64_t, std::wstring>& parents) const {
        auto [cached, inserted] = parents.try_emplace(entry.parent);
        if (inserted) {
            const auto folder = full_folder(entry.parent);
            if (!folder.empty()) {
                cached->second = Fold(folder);
                if (cached->second.back() != L'\\') {
                    cached->second += L'\\';
                }
            }
        }
        if (cached->second.empty()) {
            return false;
        }
        std::wstring path;
        for (const auto& term : query.terms) {
            if (term.field != Field::Path || cached->second.find(term.folded) != std::wstring::npos) {
                continue;
            }
            if (path.empty()) {
                path = cached->second;
                path += folded_of(entry);
            }
            if (path.find(term.folded) == std::wstring::npos) {
                return false;
            }
        }
        return true;
    }

    std::wstring root_;
    std::uint64_t root_id_;
    bool children_indexed_;
    std::uint64_t next_id_ = FolderRootId + 1;
    std::vector<Entry> entries_;
    std::vector<std::uint64_t> ids_;
    std::wstring characters_;
    std::unordered_map<std::uint64_t, std::uint32_t> slots_;
    std::unordered_map<std::uint64_t, std::vector<std::uint32_t>> children_;
    std::size_t stale_characters_ = 0;
};

bool ScanDirectory(Catalog& tree, std::wstring path, std::uint64_t id, std::stop_token stop) {
    struct Directory { std::wstring path; std::uint64_t id; };
    std::vector<Directory> pending;
    pending.push_back({ExtendedPath(path), id});
    bool first = true;
    while (!pending.empty() && !stop.stop_requested()) {
        auto directory = std::move(pending.back());
        pending.pop_back();
        const auto pattern = Join(directory.path, L"*");
        WIN32_FIND_DATAW data;
        const HANDLE find = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &data, FindExSearchNameMatch, nullptr,
            FIND_FIRST_EX_LARGE_FETCH);
        if (find == INVALID_HANDLE_VALUE) {
            const auto error = GetLastError();
            if (first && error != ERROR_FILE_NOT_FOUND && error != ERROR_NO_MORE_FILES) {
                return false;
            }
            first = false;
            continue;
        }
        first = false;
        do {
            const std::wstring_view name(data.cFileName);
            if (name == L"." || name == L"..") {
                continue;
            }
            const auto child = tree.add_file(directory.id, name, data.dwFileAttributes);
            if ((data.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) == FILE_ATTRIBUTE_DIRECTORY) {
                pending.push_back({Join(directory.path, name), child});
            }
        } while (!stop.stop_requested() && FindNextFileW(find, &data));
        FindClose(find);
    }
    return !stop.stop_requested();
}

struct DirectoryChange {
    std::wstring path;
    bool removed;
};

class DirectoryWatcher {
public:
    explicit DirectoryWatcher(const std::wstring& root)
        : handle_(CreateFileW(ExtendedPath(root).c_str(), FILE_LIST_DIRECTORY, ShareAll, nullptr, OPEN_EXISTING,
            FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr)),
          event_(CreateEventW(nullptr, TRUE, FALSE, nullptr)), buffer_(BufferSize) {}

    ~DirectoryWatcher() {
        if (pending_) {
            CancelIoEx(handle_.get(), &operation_);
            DWORD bytes;
            GetOverlappedResult(handle_.get(), &operation_, &bytes, TRUE);
        }
    }

    bool arm() {
        if (!handle_ || !event_) {
            return false;
        }
        ResetEvent(event_.get());
        operation_ = {};
        operation_.hEvent = event_.get();
        pending_ = ReadDirectoryChangesW(handle_.get(), buffer_.data(), static_cast<DWORD>(buffer_.size()), TRUE,
            FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME, nullptr, &operation_, nullptr) != FALSE;
        return pending_;
    }

    enum class State { Idle, Changes, Overflow };

    State read(std::vector<DirectoryChange>& changes) {
        if (WaitForSingleObject(event_.get(), 250) == WAIT_TIMEOUT) {
            return State::Idle;
        }
        DWORD size = 0;
        pending_ = false;
        if (!GetOverlappedResult(handle_.get(), &operation_, &size, FALSE) || !size || size > buffer_.size()) {
            return State::Overflow;
        }
        constexpr std::size_t HeaderSize = offsetof(FILE_NOTIFY_INFORMATION, FileName);
        std::size_t offset = 0;
        while (offset + HeaderSize <= size) {
            FILE_NOTIFY_INFORMATION info{};
            std::memcpy(&info, buffer_.data() + offset, HeaderSize);
            if (info.FileNameLength % sizeof(wchar_t) || info.FileNameLength > size - offset - HeaderSize) {
                return State::Overflow;
            }
            std::wstring name(info.FileNameLength / sizeof(wchar_t), L'\0');
            std::memcpy(name.data(), buffer_.data() + offset + HeaderSize, info.FileNameLength);
            changes.push_back({std::move(name), info.Action == FILE_ACTION_REMOVED || info.Action == FILE_ACTION_RENAMED_OLD_NAME});
            if (!info.NextEntryOffset) {
                return arm() ? State::Changes : State::Overflow;
            }
            if (info.NextEntryOffset < HeaderSize + info.FileNameLength || info.NextEntryOffset > size - offset) {
                return State::Overflow;
            }
            offset += info.NextEntryOffset;
        }
        return State::Overflow;
    }

private:
    Handle handle_;
    Handle event_;
    std::vector<std::byte> buffer_;
    OVERLAPPED operation_{};
    bool pending_ = false;
};

bool ApplyFolderChanges(Catalog& tree, const std::vector<DirectoryChange>& changes, std::stop_token stop) {
    bool changed = false;
    for (const auto& [path, removed] : changes) {
        if (stop.stop_requested()) {
            break;
        }
        const auto separator = path.find_last_of(L'\\');
        const std::wstring_view relative(path);
        const auto parent = tree.find_folder(separator == std::wstring::npos ? L"" : relative.substr(0, separator));
        if (!parent) {
            continue;
        }
        const auto name = separator == std::wstring::npos ? relative : relative.substr(separator + 1);
        const auto existing = tree.find_child(parent, name, false);
        if (removed) {
            if (existing) {
                tree.erase_folder_entry(existing);
                changed = true;
            }
            continue;
        }
        if (existing) {
            continue;
        }
        const auto full_path = Join(tree.root(), path);
        const DWORD attributes = GetFileAttributesW(ExtendedPath(full_path).c_str());
        if (attributes != INVALID_FILE_ATTRIBUTES) {
            const auto child = tree.add_file(parent, name, attributes);
            if ((attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) == FILE_ATTRIBUTE_DIRECTORY) {
                ScanDirectory(tree, full_path, child, stop);
            }
            changed = true;
        }
    }
    return changed;
}

bool IsNtfsDrive(const std::wstring& root) {
    wchar_t fs[16]{};
    return root.size() == 3 && root[1] == L':' && root[2] == L'\\' &&
        GetVolumeInformationW(root.c_str(), nullptr, 0, nullptr, nullptr, nullptr, fs, ARRAYSIZE(fs)) &&
        CompareStringOrdinal(fs, -1, L"NTFS", -1, TRUE) == CSTR_EQUAL;
}

std::uint64_t ReadRootId(const std::wstring& root) {
    Handle handle(CreateFileW(root.c_str(), FILE_READ_ATTRIBUTES, ShareAll, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS, nullptr));
    BY_HANDLE_FILE_INFORMATION info;
    if (!handle || !GetFileInformationByHandle(handle.get(), &info)) {
        return 0;
    }
    return (static_cast<std::uint64_t>(info.nFileIndexHigh) << 32) | info.nFileIndexLow;
}

bool ReadJournalInfo(HANDLE handle, USN_JOURNAL_DATA_V0& journal) {
    DWORD returned = 0;
    return DeviceIoControl(handle, FSCTL_QUERY_USN_JOURNAL, nullptr, 0, &journal, sizeof(journal),
        &returned, nullptr) && returned >= sizeof(journal);
}

bool ReadRecords(Catalog& tree, std::span<const std::byte> records, bool changes) {
    constexpr auto HeaderSize = offsetof(USN_RECORD_V2, FileName);
    while (!records.empty()) {
        USN_RECORD_V2 record{};
        if (records.size() < HeaderSize) {
            return false;
        }
        std::memcpy(&record, records.data(), HeaderSize);
        if (record.MajorVersion != 2 || record.RecordLength < HeaderSize || record.RecordLength > records.size() ||
            record.FileNameOffset < HeaderSize || record.FileNameOffset > record.RecordLength ||
            record.FileNameLength > record.RecordLength - record.FileNameOffset ||
            record.FileNameLength % sizeof(wchar_t) || record.FileNameLength > 255 * sizeof(wchar_t)) {
            return false;
        }
        if (changes && (record.Reason & USN_REASON_FILE_DELETE)) {
            tree.erase(record.FileReferenceNumber);
        } else {
            std::array<wchar_t, 255> name;
            std::memcpy(name.data(), records.data() + record.FileNameOffset, record.FileNameLength);
            tree.upsert(record.FileReferenceNumber, record.ParentFileReferenceNumber,
                {name.data(), record.FileNameLength / sizeof(wchar_t)}, record.FileAttributes);
        }
        records = records.subspan(record.RecordLength);
    }
    return true;
}

bool ReadMft(Catalog& tree, HANDLE handle, std::span<std::byte> buffer, std::stop_token stop) {
    MFT_ENUM_DATA_V0 input{0, 0, std::numeric_limits<USN>::max()};
    while (!stop.stop_requested()) {
        DWORD returned = 0;
        if (!DeviceIoControl(handle, FSCTL_ENUM_USN_DATA, &input, sizeof(input), buffer.data(),
            static_cast<DWORD>(buffer.size()), &returned, nullptr)) {
            return GetLastError() == ERROR_HANDLE_EOF;
        }
        if (returned < sizeof(input.StartFileReferenceNumber) || returned > buffer.size()) {
            return false;
        }
        const auto previous = input.StartFileReferenceNumber;
        std::memcpy(&input.StartFileReferenceNumber, buffer.data(), sizeof(input.StartFileReferenceNumber));
        if (input.StartFileReferenceNumber <= previous ||
            !ReadRecords(tree, buffer.first(returned).subspan(sizeof(input.StartFileReferenceNumber)), false)) {
            return false;
        }
    }
    return false;
}

bool ReadJournal(Catalog& tree, HANDLE handle, READ_USN_JOURNAL_DATA_V0& input, std::span<std::byte> buffer,
    bool& changed) {
    DWORD returned = 0;
    if (!DeviceIoControl(handle, FSCTL_READ_USN_JOURNAL, &input, sizeof(input), buffer.data(),
            static_cast<DWORD>(buffer.size()), &returned, nullptr) || returned < sizeof(USN) || returned > buffer.size()) {
        return false;
    }
    USN next;
    std::memcpy(&next, buffer.data(), sizeof(next));
    if (next < input.StartUsn || !ReadRecords(tree, buffer.first(returned).subspan(sizeof(next)), true)) {
        return false;
    }
    input.StartUsn = next;
    changed = returned > sizeof(next);
    return true;
}

void Wait(std::stop_token stop, unsigned ticks) {
    while (ticks-- && !stop.stop_requested()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
}

} // namespace

class LocalIndex::Volume {
public:
    explicit Volume(std::wstring root) : root_(std::move(root)), worker_([this](std::stop_token stop) { run(stop); }) {}

    std::optional<Matches> search_location(std::wstring_view path, Cancellation cancel) const {
        std::unique_lock lock(lock_);
        return catalog_ ? catalog_->search_location(path, cancel) : std::nullopt;
    }

    void collect(const Query& query, BestHits& best, std::uint64_t& total, Cancellation cancel) const {
        std::shared_lock lock(lock_);
        if (catalog_) {
            catalog_->collect(query, best, total, cancel);
        }
    }

    void add_status(LocalStatus& status) const {
        ++status.total_roots;
        status.entries += entries_.load();
        const auto mode = mode_.load();
        status.ready_roots += mode == Mode::Folder || mode == Mode::Ntfs;
        status.ntfs_roots += mode == Mode::Ntfs;
        status.unavailable_roots += mode == Mode::Unavailable;
        status.revision += revision_.load();
    }

private:
    enum class Mode { Building, Folder, Ntfs, Unavailable };

    void publish(std::unique_ptr<Catalog> tree, Mode mode) {
        std::unique_ptr<Catalog> old;
        {
            std::unique_lock lock(lock_);
            old = std::exchange(catalog_, std::move(tree));
            entries_ = catalog_ ? catalog_->size() : 0;
            mode_ = mode;
            ++revision_;
        }
    }

    void run(std::stop_token stop) noexcept {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        try {
            if (IsNtfsDrive(root_)) {
                run_ntfs(stop);
            }
            while (!stop.stop_requested()) {
                run_folder(stop);
            }
        } catch (...) {
            publish(nullptr, Mode::Unavailable);
        }
    }

    void run_ntfs(std::stop_token stop) {
        const auto volume_path = L"\\\\.\\" + root_.substr(0, 2);
        Handle volume(CreateFileW(volume_path.c_str(), GENERIC_READ, ShareAll, nullptr, OPEN_EXISTING, 0, nullptr));
        USN_JOURNAL_DATA_V0 journal{};
        if (!volume || !ReadJournalInfo(volume.get(), journal)) {
            return;
        }
        const auto root_id = ReadRootId(root_);
        if (!root_id) {
            return;
        }
        std::vector<std::byte> buffer(BufferSize);
        // Rebuild the MFT snapshot if the journal rolls over during indexing or monitoring.
        for (int attempt = 0; attempt < 3 && !stop.stop_requested(); ++attempt) {
            if (!ReadJournalInfo(volume.get(), journal)) {
                return;
            }
            auto tree = std::make_unique<Catalog>(root_, root_id, false);
            if (!ReadMft(*tree, volume.get(), buffer, stop)) {
                return;
            }
            READ_USN_JOURNAL_DATA_V0 cursor{journal.NextUsn, JournalReasons, FALSE, 0, 0, journal.UsnJournalID};
            bool changed = false;
            if (!ReadJournal(*tree, volume.get(), cursor, buffer, changed)) {
                continue;
            }
            publish(std::move(tree), Mode::Ntfs);
            while (!stop.stop_requested()) {
                bool success;
                {
                    std::unique_lock lock(lock_);
                    success = ReadJournal(*catalog_, volume.get(), cursor, buffer, changed);
                    if (success && changed) {
                        catalog_->compact_if_needed();
                        entries_ = catalog_->size();
                        ++revision_;
                    }
                }
                if (!success) {
                    break;
                }
                if (!changed) {
                    Wait(stop, 2);
                }
            }
        }
    }

    void run_folder(std::stop_token stop) {
        DirectoryWatcher watcher(root_);
        const bool watching = watcher.arm();
        auto tree = std::make_unique<Catalog>(root_, FolderRootId, true);
        if (!ScanDirectory(*tree, root_, FolderRootId, stop)) {
            if (!stop.stop_requested()) {
                publish(nullptr, Mode::Unavailable);
                Wait(stop, 50);
            }
            return;
        }
        publish(std::move(tree), Mode::Folder);
        if (!watching) {
            Wait(stop, 300);
            return;
        }
        while (!stop.stop_requested()) {
            std::vector<DirectoryChange> changes;
            const auto state = watcher.read(changes);
            if (state == DirectoryWatcher::State::Overflow) {
                return;
            }
            if (state == DirectoryWatcher::State::Changes) {
                std::unique_lock lock(lock_);
                if (ApplyFolderChanges(*catalog_, changes, stop)) {
                    catalog_->compact_if_needed();
                    entries_ = catalog_->size();
                    ++revision_;
                }
            }
        }
    }

    std::wstring root_;
    mutable std::shared_mutex lock_;
    std::unique_ptr<Catalog> catalog_;
    std::atomic<std::uint64_t> entries_ = 0;
    std::atomic<std::uint64_t> revision_ = 0;
    std::atomic<Mode> mode_ = Mode::Building;
    std::jthread worker_;
};

LocalIndex::LocalIndex(std::wstring root) {
    if (!root.empty()) {
        volumes_.push_back(std::make_unique<Volume>(std::move(root)));
        return;
    }
    const DWORD drives = GetLogicalDrives();
    for (unsigned i = 0; i < 26; ++i) {
        std::wstring path{static_cast<wchar_t>(L'A' + i), L':', L'\\'};
        if ((drives & (1u << i)) && GetDriveTypeW(path.c_str()) == DRIVE_FIXED) {
            volumes_.push_back(std::make_unique<Volume>(std::move(path)));
        }
    }
}

LocalIndex::~LocalIndex() = default;

LocalStatus LocalIndex::status() const {
    LocalStatus status;
    for (const auto& volume : volumes_) {
        volume->add_status(status);
    }
    return status;
}

Matches LocalIndex::search(const Query& query, Cancellation cancel) const {
    Matches matches;
    if (!query.location.empty()) {
        for (const auto& volume : volumes_) {
            if (cancel.requested()) return {};
            if (auto scoped = volume->search_location(query.location, cancel)) {
                if (scoped->total || query.terms.empty() || query.location.ends_with(L'\\')) return std::move(*scoped);
                break;
            }
        }
    }
    if (query.terms.empty()) {
        return matches;
    }
    BestHits best;
    for (const auto& volume : volumes_) {
        if (cancel.requested()) {
            return {};
        }
        volume->collect(query, best, matches.total, cancel);
    }
    matches.items.resize(best.size());
    while (!best.empty()) {
        matches.items[best.size() - 1] = best.top().hit;
        best.pop();
    }
    return matches;
}

} // namespace palette
