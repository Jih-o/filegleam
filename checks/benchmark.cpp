#include "everything.hpp"
#include "exchange_rates.hpp"
#include "hotkey.hpp"
#include "local_index.hpp"
#include "quick_actions.hpp"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iomanip>
#include <iostream>
#include <thread>

namespace {

using namespace palette;
using Clock = std::chrono::steady_clock;
using Milliseconds = std::chrono::duration<double, std::milli>;

template <typename Function>
bool Measure(const Query& query, Function search) {
    std::vector<double> timings;
    Matches last;
    for (int i = 0; i < 30; ++i) {
        const auto start = Clock::now();
        auto matches = search(query);
        timings.push_back(Milliseconds(Clock::now() - start).count());
        if (!matches) {
            std::cerr << "search_failed\n";
            return false;
        }
        last = std::move(*matches);
    }
    std::ranges::sort(timings);
    std::cout << std::fixed << std::setprecision(2) << "total=" << last.total << " returned=" << last.items.size()
              << " query_p50_ms=" << (timings[14] + timings[15]) / 2 << " query_p95_ms=" << timings[28] << '\n';
    return true;
}

bool WaitForMatch(LocalIndex& index, std::wstring_view search, std::wstring_view path, bool present) {
    const auto query = ParseQuery(search);
    const auto deadline = Clock::now() + std::chrono::seconds(4);
    while (Clock::now() < deadline) {
        const auto matches = index.search(query);
        if (std::ranges::any_of(matches.items, [&](const Hit& hit) { return hit.path == path; }) == present) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    return false;
}

bool WriteEmpty(const std::wstring& path) {
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_NEW,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    return CloseHandle(file) != FALSE;
}

struct Fixture {
    std::wstring root;
    std::wstring before_dir;
    std::wstring after_dir;
    std::wstring initial;
    std::wstring created;
    std::wstring renamed;
    std::wstring moved;

    explicit Fixture(std::wstring location) : root(std::move(location)), before_dir(root + L"\\Before"),
        after_dir(root + L"\\After"), initial(root + L"\\계획표 문서.PDF"), created(before_dir + L"\\Live check.txt"),
        renamed(before_dir + L"\\LIVE CHECK.txt"), moved(after_dir + L"\\LIVE CHECK.txt") {}

    ~Fixture() {
        DeleteFileW(initial.c_str());
        DeleteFileW(created.c_str());
        DeleteFileW(renamed.c_str());
        DeleteFileW(moved.c_str());
        RemoveDirectoryW(before_dir.c_str());
        RemoveDirectoryW(after_dir.c_str());
        RemoveDirectoryW(root.c_str());
    }
};

bool CheckWatcher() {
    wchar_t temp[MAX_PATH];
    if (!GetTempPathW(ARRAYSIZE(temp), temp)) return false;
    const auto root = std::wstring(temp) + L"FileGleam-check-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
        std::to_wstring(GetTickCount64());
    if (!CreateDirectoryW(root.c_str(), nullptr)) return false;
    Fixture f(root);
    if (!CreateDirectoryW(f.before_dir.c_str(), nullptr) || !WriteEmpty(f.initial)) return false;
    LocalIndex index(root);
    if (!WaitForMatch(index, L"\"계획표 문서\" ext:pdf", f.initial, true)) { std::cerr << "initial_failed\n"; return false; }
    if (!WriteEmpty(f.created) || !WaitForMatch(index, L"live ext:txt path:before", f.created, true)) {
        std::cerr << "create_failed\n";
        return false;
    }
    if (!MoveFileExW(f.created.c_str(), f.renamed.c_str(), 0) || !WaitForMatch(index, L"live", f.renamed, true) ||
        !WaitForMatch(index, L"live", f.created, false)) {
        std::cerr << "case_rename_failed\n";
        return false;
    }
    if (!MoveFileExW(f.before_dir.c_str(), f.after_dir.c_str(), 0) || !WaitForMatch(index, L"live path:after", f.moved, true) ||
        !WaitForMatch(index, L"live path:before", f.renamed, false)) {
        std::cerr << "folder_rename_failed\n";
        return false;
    }
    if (!DeleteFileW(f.moved.c_str()) || !WaitForMatch(index, L"live", f.moved, false)) {
        std::cerr << "delete_failed\n";
        return false;
    }
    std::cout << "watcher=pass unicode=pass extension=pass path=pass create=pass rename=pass folder_move=pass delete=pass\n";
    return true;
}

bool CheckHotkey() {
    WinSpaceChord chord;
    using Result = WinSpaceChord::Result;
    for (DWORD win : {VK_LWIN, VK_RWIN}) {
        if (chord.key(VK_SPACE, true, true) != Result::Pass || chord.key(win, true, false) != Result::Pass ||
            chord.key(L'R', true, false) != Result::Pass || chord.key(VK_SPACE, true, false) != Result::Pass ||
            chord.key(VK_SPACE, false, false) != Result::Pass || chord.key(VK_SPACE, true, true) != Result::Capture ||
            chord.key(VK_SPACE, true, true) != Result::Suppress || chord.key(win, false, false) != Result::Pass ||
            chord.key(VK_SPACE, false, false) != Result::Suppress || chord.key(VK_SPACE, true, true) != Result::Pass) {
            std::cerr << "hotkey=fail\n";
            return false;
        }
    }
    std::cout << "hotkey=pass left_win=pass right_win=pass repeat=pass other_keys=pass\n";
    return true;
}

bool CheckQuickActions() {
    struct Test {
        std::wstring_view expression;
        std::wstring_view expected;
        QuickKind kind = QuickKind::Calculation;
        QuickState state = QuickState::Ready;
    };
    const Test examples[] = {
        {L"24+33=", L"57"}, {L"24+33＝  ", L"57"}, {L"=24+33", L"57"},
        {L"2 * (3 + 4)", L"14"}, {L"-2^2", L"-4"}, {L"2^3^2", L"512"},
        {L"15% of 240", L"36"}, {L"240의 15%", L"36"}, {L"√144", L"12"},
        {L"1,500.25 × 2", L"3,000.5"}, {L"0.1 + 0.2", L"0.3"}, {L"=2026-12-01", L"2,013"},
        {L"5÷0", L"0으로 나눌 수 없습니다", QuickKind::Calculation, QuickState::Error},
        {L"32°F in Celsius", L"0 °C", QuickKind::Measure},
        {L"180cm 인치 =", L"70.8661417323 in", QuickKind::Measure},
        {L"1 GiB → MiB", L"1,024 MiB", QuickKind::Measure}
    };
    for (std::size_t i = 0; i < ARRAYSIZE(examples); ++i) {
        const auto& example = examples[i];
        const auto action = ParseQuickAction(example.expression);
        const auto* result = action ? std::get_if<QuickAnswer>(&*action) : nullptr;
        if (!result || result->kind != example.kind || result->state != example.state || result->value != example.expected ||
            (result->state == QuickState::Ready && result->clipboard.empty())) {
            std::cerr << "quick_answer_failed case=" << i << '\n';
            return false;
        }
    }
    const auto conversion = [](std::wstring_view text, double amount, std::wstring_view from, std::wstring_view to) {
        const auto action = ParseQuickAction(text);
        const auto* money = action ? std::get_if<MoneyConversion>(&*action) : nullptr;
        return money && money->amount == amount && money->from == from && money->to == to;
    };
    if (!conversion(L"100달러를 원으로", 100, L"USD", L"KRW") ||
        !conversion(L"달러 환율", 1, L"USD", L"KRW") ||
        !conversion(L"10만 원 달러", 100000, L"KRW", L"USD") ||
        !conversion(L"€200 in USD", 200, L"EUR", L"USD") ||
        !conversion(L"5000 JPY", 5000, L"JPY", L"KRW") ||
        !conversion(L"1,200.50 CAD to KRW", 1200.5, L"CAD", L"KRW")) {
        std::cerr << "currency_input_failed\n";
        return false;
    }
    for (const auto text : {L"2026-12-01", L"2026/12/01", L"2026-12", L"2026", L"1.2.3", L"11/22.txt",
        L"100 USD 보고서", L"path:C:\\Work", L"새 제목", L"\"2+2\""}) {
        if (ParseQuickAction(text)) {
            std::cerr << "file_search_regression\n";
            return false;
        }
    }
    constexpr std::string_view example_xml =
        "<Envelope><Cube xmlns='http://www.ecb.int/vocabulary/2002-08-01/eurofxref'>"
        "<Cube time='2026-11-30'><Cube currency='USD' rate='1.25'/><Cube currency='KRW' rate='1600'/>"
        "<Cube currency='GBP' rate=''/><Cube xmlns='' currency='JPY' rate='185'/></Cube>"
        "</Cube></Envelope>";
    const auto table = ParseReferenceRates({reinterpret_cast<const std::uint8_t*>(example_xml.data()), example_xml.size()});
    if (!table || table->date != L"2026-11-30" || table->rate(L"USD", L"KRW") != 1280 ||
        table->rate(L"EUR", L"KRW") != 1600 || table->rate(L"USD", L"AUD") ||
        table->rate(L"EUR", L"GBP") || table->rate(L"EUR", L"JPY")) {
        std::cerr << "reference_rates_failed\n";
        return false;
    }
    std::cout << "calculator=pass percentage=pass units=pass currency_syntax=pass ecb_xml=pass file_queries=pass\n";
    return true;
}

bool CheckLiveRates() {
    ExchangeRates exchange(nullptr, 0);
    const auto deadline = Clock::now() + std::chrono::seconds(13);
    while (Clock::now() < deadline) {
        const auto quote = exchange.quote({100, L"USD", L"KRW"});
        if (quote.state == QuickState::Ready && quote.clipboard.ends_with(L" KRW") &&
            quote.detail.find(L"ECB ") != std::wstring::npos) {
            const auto source = quote.detail.find(L"ECB ");
            std::wcout << L"fx=pass value=" << quote.clipboard << L" source=" << quote.detail.substr(source, 14) << L'\n';
            return true;
        }
        if (quote.state == QuickState::Error) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
    }
    std::cerr << "fx_unavailable\n";
    return false;
}

} // namespace

int wmain(int count, wchar_t** arguments) {
    if (count == 2 && std::wstring_view(arguments[1]) == L"watch") return CheckWatcher() ? 0 : 1;
    if (count == 2 && std::wstring_view(arguments[1]) == L"hotkey") return CheckHotkey() ? 0 : 1;
    if (count == 2 && std::wstring_view(arguments[1]) == L"quick") return CheckQuickActions() ? 0 : 1;
    if (count == 2 && std::wstring_view(arguments[1]) == L"fx") return CheckLiveRates() ? 0 : 1;
    if (count == 3 && std::wstring_view(arguments[1]) == L"everything") {
        EverythingIndex index;
        if (index.status() != EverythingIndex::Status::Ready) {
            std::cerr << "everything_unavailable\n";
            return 1;
        }
        std::cout << "source=everything ";
        return Measure(ParseQuery(arguments[2]), [&](const Query& value) { return index.search(value); }) ? 0 : 1;
    }
    if (count == 4 && std::wstring_view(arguments[1]) == L"local" && IsAbsolutePath(arguments[2])) {
        const auto start = Clock::now();
        LocalIndex index(arguments[2]);
        const auto deadline = start + std::chrono::minutes(3);
        auto status = index.status();
        while (status.ready_roots + status.unavailable_roots < status.total_roots && Clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            status = index.status();
        }
        const auto build_time = Milliseconds(Clock::now() - start).count();
        if (!status.ready_roots) {
            std::cerr << "local_index_unavailable\n";
            return 1;
        }
        std::cout << std::fixed << std::setprecision(2) << "source=" << (status.ntfs_roots ? "ntfs" : "folder")
                  << " indexed=" << status.entries << " build_ms=" << build_time << '\n';
        return Measure(ParseQuery(arguments[3]), [&](const Query& value) {
            return std::optional(index.search(value));
        }) ? 0 : 1;
    }
    std::cerr << "Usage: FileGleamCheck watch | hotkey | quick | fx | everything QUERY | local ROOT QUERY\n";
    return 2;
}
