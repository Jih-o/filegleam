#include "exchange_rates.hpp"

#include <shlobj.h>
#include <shlwapi.h>
#include <winhttp.h>
#include <wrl/client.h>
#include <xmllite.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <utility>
#include <vector>

namespace palette {
namespace {

using Bytes = std::vector<std::uint8_t>;
using Clock = std::chrono::steady_clock;
using Microsoft::WRL::ComPtr;
using namespace std::chrono_literals;

constexpr auto RefreshInterval = 4h;
constexpr auto RetryDelay = 45s;
constexpr std::size_t MaxXmlSize = 64 * 1024;
constexpr wchar_t EcbHost[] = L"www.ecb.europa.eu";
constexpr wchar_t EcbPath[] = L"/stats/eurofxref/eurofxref-daily.xml";
constexpr wchar_t EcbNamespace[] = L"http://www.ecb.int/vocabulary/2002-08-01/eurofxref";

struct InternetCloser {
    void operator()(void* handle) const { WinHttpCloseHandle(handle); }
};
using InternetHandle = std::unique_ptr<void, InternetCloser>;

std::optional<Bytes> DownloadRates() {
    const InternetHandle session(WinHttpOpen(L"FileGleam", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session || !WinHttpSetTimeouts(session.get(), 1800, 2500, 2200, 3200)) return std::nullopt;
    const InternetHandle connection(WinHttpConnect(session.get(), EcbHost, INTERNET_DEFAULT_HTTPS_PORT, 0));
    if (!connection) return std::nullopt;
    const InternetHandle request(WinHttpOpenRequest(connection.get(), L"GET", EcbPath, nullptr,
        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE));
    if (!request) return std::nullopt;
    DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    if (!WinHttpSetOption(request.get(), WINHTTP_OPTION_REDIRECT_POLICY, &policy, sizeof(policy)) ||
        !WinHttpSendRequest(request.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(request.get(), nullptr)) return std::nullopt;
    DWORD status = 0;
    DWORD size = sizeof(status);
    if (!WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
            WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX) || status != 200) return std::nullopt;

    Bytes output;
    std::array<std::uint8_t, 4096> chunk;
    for (;;) {
        DWORD received = 0;
        if (!WinHttpReadData(request.get(), chunk.data(), static_cast<DWORD>(chunk.size()), &received) ||
            output.size() + received > MaxXmlSize) return std::nullopt;
        if (!received) return output;
        output.insert(output.end(), chunk.begin(), chunk.begin() + received);
    }
}

std::wstring CacheDirectory() {
    PWSTR path = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_DEFAULT, nullptr, &path))) return {};
    std::wstring directory(path);
    CoTaskMemFree(path);
    // Reuse the offline cache from versions released under the File Palette name.
    return directory + L"\\FilePalette";
}

struct CachedXml {
    Bytes bytes;
    Clock::duration age;
};

std::optional<CachedXml> ReadCache(const std::wstring& directory) {
    if (directory.empty()) return std::nullopt;
    const auto path = directory + L"\\ecb-rates.xml";
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return std::nullopt;
    LARGE_INTEGER size{};
    FILETIME written{};
    const bool valid = GetFileSizeEx(file, &size) && size.QuadPart > 0 && size.QuadPart <= static_cast<LONGLONG>(MaxXmlSize) &&
        GetFileTime(file, nullptr, nullptr, &written);
    if (!valid) {
        CloseHandle(file);
        return std::nullopt;
    }
    Bytes contents(static_cast<std::size_t>(size.QuadPart));
    DWORD copied = 0;
    const bool read = ReadFile(file, contents.data(), static_cast<DWORD>(contents.size()), &copied, nullptr) &&
        copied == contents.size();
    CloseHandle(file);
    if (!read) return std::nullopt;

    FILETIME now{};
    GetSystemTimeAsFileTime(&now);
    const auto time_value = [](const FILETIME& value) {
        return (static_cast<std::uint64_t>(value.dwHighDateTime) << 32) | value.dwLowDateTime;
    };
    const auto current = time_value(now);
    const auto timestamp = time_value(written);
    const auto age_seconds = current >= timestamp ? std::min((current - timestamp) / 10000000, std::uint64_t{86400}) : 86400;
    return CachedXml{std::move(contents), std::chrono::seconds(age_seconds)};
}

void SaveCache(const std::wstring& directory, const Bytes& bytes) {
    if (directory.empty()) return;
    if (!CreateDirectoryW(directory.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) return;
    const auto path = directory + L"\\ecb-rates.xml";
    const auto temporary = path + L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
    const HANDLE file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    const bool saved = WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) &&
        written == bytes.size() && FlushFileBuffers(file);
    CloseHandle(file);
    if (!saved || !MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(temporary.c_str());
    }
}

std::wstring Attribute(IXmlReader& reader, const wchar_t* name) {
    if (reader.MoveToAttributeByName(name, nullptr) != S_OK) return {};
    const wchar_t* value = nullptr;
    UINT count = 0;
    std::wstring result;
    if (reader.GetValue(&value, &count) == S_OK && value) result.assign(value, count);
    reader.MoveToElement();
    return result;
}

bool ValidDate(std::wstring_view date) {
    using namespace std::chrono;
    if (date.size() != 10 || date[4] != L'-' || date[7] != L'-') return false;
    const auto digits = [](std::wstring_view part) {
        unsigned result = 0;
        for (const auto ch : part) {
            if (ch < L'0' || ch > L'9') return 0u;
            result = result * 10 + static_cast<unsigned>(ch - L'0');
        }
        return result;
    };
    const auto y = digits(date.substr(0, 4));
    return y >= 1999 && (year(static_cast<int>(y)) / month(digits(date.substr(5, 2))) / day(digits(date.substr(8, 2)))).ok();
}

std::wstring PairLabel(const MoneyConversion& request) {
    return FormatValue(request.amount) + L" " + request.from + L" → " + request.to;
}

QuickAnswer MoneyAnswer(const MoneyConversion& request, double rate, std::wstring date, bool stale) {
    const double converted = request.amount * rate;
    if (!std::isfinite(converted)) {
        return {QuickKind::Currency, QuickState::Error, L"변환 범위를 벗어났습니다", L"", L""};
    }
    const int decimals = request.to == L"KRW" || request.to == L"JPY" || request.to == L"ISK" ? 0 : 2;
    const auto value = FormatValue(converted, true, decimals) + L" " + request.to;
    auto detail = L"1 " + request.from + L" = " + FormatValue(rate, true, 6) + L" " + request.to;
    if (!date.empty()) detail += L"  ·  ECB " + date;
    if (stale) detail += L"  ·  저장값";
    return {QuickKind::Currency, QuickState::Ready, value, std::move(detail), value};
}

} // namespace

std::optional<double> RateTable::rate(const std::wstring& from, const std::wstring& to) const {
    const auto source = per_euro.find(from);
    const auto target = per_euro.find(to);
    if (source == per_euro.end() || target == per_euro.end()) return std::nullopt;
    return target->second / source->second;
}

std::optional<RateTable> ParseReferenceRates(std::span<const std::uint8_t> xml) {
    if (xml.empty() || xml.size() > MaxXmlSize) return std::nullopt;
    ComPtr<IStream> stream;
    stream.Attach(SHCreateMemStream(xml.data(), static_cast<UINT>(xml.size())));
    ComPtr<IXmlReader> reader;
    if (!stream || FAILED(CreateXmlReader(IID_PPV_ARGS(&reader), nullptr)) ||
        FAILED(reader->SetProperty(XmlReaderProperty_DtdProcessing, DtdProcessing_Prohibit)) ||
        FAILED(reader->SetInput(stream.Get()))) return std::nullopt;

    RateTable table;
    XmlNodeType type{};
    HRESULT result;
    UINT date_depth = 0;
    bool inside_daily_rates = false;
    while ((result = reader->Read(&type)) == S_OK) {
        UINT depth;
        if (FAILED(reader->GetDepth(&depth))) return std::nullopt;
        if (type == XmlNodeType_EndElement && inside_daily_rates && depth == date_depth) inside_daily_rates = false;
        if (type != XmlNodeType_Element) continue;
        const wchar_t* name = nullptr;
        const wchar_t* ns = nullptr;
        if (reader->GetLocalName(&name, nullptr) != S_OK || !name || std::wstring_view(name) != L"Cube" ||
            reader->GetNamespaceUri(&ns, nullptr) != S_OK || !ns || std::wstring_view(ns) != EcbNamespace) continue;
        const auto date = Attribute(*reader.Get(), L"time");
        if (!date.empty() && ValidDate(date)) {
            if (!table.date.empty()) return std::nullopt;
            table.date = date;
            date_depth = depth;
            inside_daily_rates = !reader->IsEmptyElement();
            continue;
        }
        if (!inside_daily_rates || depth != date_depth + 1) continue;
        const auto code = Attribute(*reader.Get(), L"currency");
        if (code.size() != 3 || code == L"EUR" ||
            !std::ranges::all_of(code, [](wchar_t ch) { return ch >= L'A' && ch <= L'Z'; })) continue;
        const auto raw = Attribute(*reader.Get(), L"rate");
        std::wstring_view remaining = raw;
        if (const auto value = ParseDecimal(remaining); value && remaining.empty() && *value > 0 && std::isfinite(*value)) {
            table.per_euro.try_emplace(code, *value);
        }
    }
    if (result != S_FALSE || table.date.empty() || table.per_euro.empty()) return std::nullopt;
    table.per_euro.emplace(L"EUR", 1);
    return table;
}

ExchangeRates::ExchangeRates(HWND window, UINT changed_message) : window_(window), changed_message_(changed_message) {}

ExchangeRates::~ExchangeRates() {
    thread_.request_stop();
    wake_.notify_all();
}

QuickAnswer ExchangeRates::quote(const MoneyConversion& request) {
    if (request.from == request.to) return MoneyAnswer(request, 1, {}, false);
    std::lock_guard lock(lock_);
    if (!reading_ && Clock::now() >= refresh_after_) {
        if (!thread_.joinable()) thread_ = std::jthread([this](std::stop_token stop) { run(stop); });
        reading_ = true;
        requested_ = true;
        wake_.notify_one();
    }
    if (table_) {
        if (const auto rate = table_->rate(request.from, request.to)) {
            return MoneyAnswer(request, *rate, table_->date, stale_);
        }
        return {QuickKind::Currency, QuickState::Error, L"해당 통화의 기준 환율이 없습니다", PairLabel(request), L""};
    }
    if (reading_) return {QuickKind::Currency, QuickState::Loading, L"환율을 가져오는 중…", PairLabel(request), L""};
    return {QuickKind::Currency, QuickState::Error, L"기준 환율을 가져오지 못했습니다", L"ECB 연결을 다시 시도합니다", L""};
}

void ExchangeRates::changed() const {
    if (window_) PostMessageW(window_, changed_message_, 0, 0);
}

void ExchangeRates::run(std::stop_token stop) {
    bool read_cache = false;
    std::wstring directory;
    while (!stop.stop_requested()) {
        {
            std::unique_lock lock(lock_);
            if (!wake_.wait(lock, stop, [&] { return requested_; })) return;
            requested_ = false;
        }
        try {
            if (!read_cache) {
                read_cache = true;
                directory = CacheDirectory();
                if (const auto saved = ReadCache(directory)) {
                    if (auto table = ParseReferenceRates(saved->bytes)) {
                        const bool fresh = saved->age < RefreshInterval;
                        {
                            std::lock_guard lock(lock_);
                            table_ = std::move(table);
                            stale_ = !fresh;
                            if (fresh) {
                                refresh_after_ = Clock::now() + (RefreshInterval - saved->age);
                                reading_ = false;
                            }
                        }
                        changed();
                        if (fresh) continue;
                    }
                }
            }
            if (const auto bytes = DownloadRates(); bytes && !stop.stop_requested()) {
                if (auto table = ParseReferenceRates(*bytes)) {
                    bool save = false;
                    {
                        std::lock_guard lock(lock_);
                        if (!table_ || table->date >= table_->date) {
                            table_ = std::move(table);
                            stale_ = false;
                            save = true;
                        }
                        reading_ = false;
                        refresh_after_ = Clock::now() + RefreshInterval;
                    }
                    changed();
                    if (save) SaveCache(directory, *bytes);
                    continue;
                }
            }
        } catch (...) {
            // Keep the most recent valid table if a refresh fails.
        }
        {
            std::lock_guard lock(lock_);
            reading_ = false;
            stale_ = table_.has_value();
            refresh_after_ = Clock::now() + RetryDelay;
        }
        changed();
    }
}

} // namespace palette
