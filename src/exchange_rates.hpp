#pragma once

#include "quick_actions.hpp"

#include <windows.h>

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <span>
#include <thread>
#include <unordered_map>

namespace palette {

struct RateTable {
    std::wstring date;
    std::unordered_map<std::wstring, double> per_euro;

    std::optional<double> rate(const std::wstring& from, const std::wstring& to) const;
};

std::optional<RateTable> ParseReferenceRates(std::span<const std::uint8_t> xml);

class ExchangeRates {
public:
    ExchangeRates(HWND window, UINT changed_message);
    ~ExchangeRates();

    QuickAnswer quote(const MoneyConversion& request);

private:
    void run(std::stop_token stop);
    void changed() const;

    HWND window_;
    UINT changed_message_;
    std::mutex lock_;
    std::condition_variable_any wake_;
    std::optional<RateTable> table_;
    std::chrono::steady_clock::time_point refresh_after_{};
    bool requested_ = false;
    bool reading_ = false;
    bool stale_ = false;
    std::jthread thread_;
};

} // namespace palette
