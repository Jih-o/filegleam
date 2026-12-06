#include "everything.hpp"
#include "local_index.hpp"

#include <algorithm>
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <thread>

using namespace palette;
namespace {

struct Files {
    std::vector<std::pair<std::wstring, bool>> created;
    std::wstring make(std::wstring path, bool directory) {
        const auto extended = ExtendedPath(path);
        if (directory) {
            if (!CreateDirectoryW(extended.c_str(), nullptr)) throw std::runtime_error("create directory");
        } else {
            const auto h = CreateFileW(extended.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_NEW, 0, nullptr);
            if (h == INVALID_HANDLE_VALUE) throw std::runtime_error("create file");
            CloseHandle(h);
        }
        created.emplace_back(extended, directory);
        return path;
    }
    ~Files() {
        for (auto it = created.rbegin(); it != created.rend(); ++it) {
            if (it->second) RemoveDirectoryW(it->first.c_str());
            else DeleteFileW(it->first.c_str());
        }
    }
};

void require(bool ok, const char* label) { if (!ok) throw std::runtime_error(label); }
bool has(const Matches& m, std::wstring_view path) {
    return std::ranges::any_of(m.items, [&](const Hit& h) { return h.path == path; });
}

int run(const std::wstring& base, bool use_everything) {
    require(IsAbsolutePath(base), "absolute test directory required");
    Files files;
    const auto root = files.make(base + L"\\PathCheck-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()), true);
    const auto dir = files.make(root + L"\\한글 Project", true);
    const auto sub = files.make(dir + L"\\안쪽", true);
    const auto other = files.make(dir + L"-old", true);
    const std::wstring leaf = L"Setup Module (한글) = 24.exe";
    const auto file = files.make(dir + L"\\" + leaf, false);
    const auto bak = files.make(file + L".bak", false);
    const auto nested = files.make(sub + L"\\" + leaf, false);
    files.make(other + L"\\" + leaf, false);
    const auto empty = files.make(root + L"\\Empty", true);
    const auto bulk = files.make(root + L"\\Bulk", true);
    const auto deep = files.make(bulk + L"\\Group", true);
    const auto direct = files.make(bulk + L"\\zzzz.txt", false);
    for (int i = 0; i < 125; ++i) files.make(deep + L"\\a" + std::to_wstring(i) + L".txt", false);
    auto long_path = root;
    for (int i = 0; i < 3; ++i) long_path = files.make(long_path + L"\\" + std::wstring(80, L'x'), true);
    const auto long_file = files.make(long_path + L"\\공백 긴 경로.txt", false);

    const auto prefixed = ExtendedPath(file);
    const auto unc = ParseQuery(L"\"\\\\?\\UNC\\server\\share name\\자료.txt\"");
    require(ParseQuery(prefixed).location == file && unc.location == L"\\\\server\\share name\\자료.txt" &&
        ParseQuery(L"c:").location == L"c:\\" && ParseQuery(long_file).location.size() > 256, "path parser");
    require(ParseQuery(L"24/3=").location.empty() && ParseQuery(L"ext:png").location.empty(), "regular query parser");

    const auto wait = [&](auto&& check) {
        const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(12);
        do {
            if (check()) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        } while (std::chrono::steady_clock::now() < limit);
        return false;
    };

    const auto exercise = [&](auto&& search) {
        auto run_query = [&](const std::wstring& text) {
            auto m = search(ParseQuery(text));
            require(m.has_value(), "backend query");
            return std::move(*m);
        };
        const auto sole = [&](const std::wstring& text, const std::wstring& expected) {
            const auto m = run_query(text);
            return m.total == 1 && m.items.size() == 1 && m.items.front().path == expected;
        };
        const auto listing = run_query(dir);
        require(listing.total == 5 && listing.items.size() == 5 && listing.items.front().path == dir &&
            listing.items.front().directory && listing.items.back().path == nested && has(listing, file) && has(listing, bak), "exact scope and direct children first");
        const auto contents = run_query(dir + L"\\");
        require(contents.total == 4 && contents.items.size() == 4 && !has(contents, dir) && contents.items.back().path == nested, "contents only");
        require(sole(file, file) && sole(L"\"" + file + L"\"", file) && sole(prefixed, file) && sole(Fold(file), file), "exact file with copy-as-path and case");
        auto slashes = file;
        std::replace(slashes.begin(), slashes.end(), L'\\', L'/');
        require(sole(slashes, file) && sole(long_file, long_file), "forward slashes and long file");
        const auto partial = run_query(dir + L"\\Setup Mod");
        require(partial.total == 2 && has(partial, file) && has(partial, bak) && !has(partial, nested), "partial final name");
        require(run_query(file + L"\\").total == 0 && run_query(root + L"\\absent\\").total == 0, "invalid folder");
        require(sole(empty, empty) && run_query(empty + L"\\").total == 0, "empty folder");
        const auto filtered = run_query(dir + L" ext:exe");
        const auto quoted = run_query(L"\"" + dir + L"\" Setup ext:exe");
        require(filtered.total == 2 && has(filtered, file) && has(filtered, nested) && quoted.total == 2 &&
            has(quoted, file) && has(quoted, nested), "scoped search filters");
        const auto many = run_query(bulk);
        require(many.total == 128 && many.items.size() == ResultLimit && many.items.front().path == bulk &&
            ParentPath(many.items[1].path) == bulk && ParentPath(many.items[2].path) == bulk && has(many, direct), "bounded first page");
        const auto many_contents = run_query(bulk + L"\\");
        require(many_contents.total == 127 && many_contents.items.size() == ResultLimit &&
            ParentPath(many_contents.items[0].path) == bulk && ParentPath(many_contents.items[1].path) == bulk, "bounded contents");
        auto drive = root.substr(0, 3);
        const auto drive_root = run_query(drive);
        require(!drive_root.items.empty() && drive_root.items.front().path != drive, "volume root");
    };
    if (use_everything) {
        EverythingIndex engine;
        require(engine.status() == EverythingIndex::Status::Ready, "Everything unavailable");
        require(wait([&] {
            const auto m = engine.search(ParseQuery(deep + L"\\"));
            return m && m->total == 125;
        }), "test folder not indexed");
        exercise([&](const Query& q) { return engine.search(q); });
    } else {
        LocalIndex index(root);
        require(wait([&] { return index.status().ready_roots != 0; }), "local catalog not ready");
        exercise([&](const Query& q) { return std::optional(index.search(q)); });
        auto moved = sub + L"\\이동한 파일.txt";
        const auto before = ExtendedPath(file), after = ExtendedPath(moved);
        require(MoveFileExW(before.c_str(), after.c_str(), 0) != FALSE, "move fixture file");
        files.created.emplace_back(after, false);
        require(wait([&] { return has(index.search(ParseQuery(moved)), moved) && !has(index.search(ParseQuery(dir + L"\\")), file); }), "live directory change");
    }
    std::cout << (use_everything ? "everything" : "local") << " exact=pass subtree=pass partial=pass bounded_page=pass copy_as_path=pass long_path=pass filters=pass drive_root=pass\n";
    return 0;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc != 3 || (std::wstring_view(argv[1]) != L"local" && std::wstring_view(argv[1]) != L"everything")) return 2;
    try {
        return run(argv[2], std::wstring_view(argv[1]) == L"everything");
    } catch (const std::exception& why) {
        std::cerr << "path check failed: " << why.what() << '\n';
        return 1;
    }
}
