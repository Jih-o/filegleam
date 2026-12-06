#pragma once

#include "local_index.hpp"
#include "quick_actions.hpp"

#include <windows.h>

#include <condition_variable>
#include <mutex>
#include <optional>
#include <thread>

namespace palette {

enum class Backend { Connecting, Everything, Local, Unavailable };

struct SearchUpdate {
    std::uint64_t version;
    Backend backend;
    LocalStatus local;
    Matches matches;
    std::optional<QuickAnswer> answer;
};

class SearchWorker {
public:
    SearchWorker(HWND window, UINT ready_message, UINT rates_message, bool force_local, std::wstring root);
    ~SearchWorker();
    void request(std::wstring text, std::uint64_t version);
    std::optional<SearchUpdate> take_update();

private:
    struct Request {
        std::uint64_t id;
        std::uint64_t version;
        std::wstring text;
    };

    void run(std::stop_token stop);
    void publish(SearchUpdate update, Cancellation cancellation);

    HWND window_;
    UINT ready_message_;
    UINT rates_message_;
    bool force_local_;
    std::wstring root_;
    std::atomic<std::uint64_t> current_ = 0;
    std::mutex lock_;
    std::condition_variable_any wake_;
    std::optional<Request> pending_;
    std::optional<SearchUpdate> result_;
    std::jthread thread_;
};

} // namespace palette
