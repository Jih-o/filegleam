#include "search_worker.hpp"

#include "everything.hpp"
#include "exchange_rates.hpp"

#include <utility>

namespace palette {

SearchWorker::SearchWorker(HWND window, UINT ready_message, UINT rates_message, bool force_local, std::wstring root)
    : window_(window), ready_message_(ready_message), rates_message_(rates_message), force_local_(force_local), root_(std::move(root)),
      thread_([this](std::stop_token stop) { run(stop); }) {}

SearchWorker::~SearchWorker() {
    ++current_;
    thread_.request_stop();
    wake_.notify_all();
}

void SearchWorker::request(std::wstring text, std::uint64_t version) {
    {
        std::lock_guard lock(lock_);
        pending_ = Request{++current_, version, std::move(text)};
    }
    wake_.notify_one();
}

std::optional<SearchUpdate> SearchWorker::take_update() {
    std::lock_guard lock(lock_);
    return std::exchange(result_, std::nullopt);
}

void SearchWorker::publish(SearchUpdate update, Cancellation cancellation) {
    std::lock_guard lock(lock_);
    if (!cancellation.requested()) {
        result_ = std::move(update);
        PostMessageW(window_, ready_message_, 0, 0);
    }
}

void SearchWorker::run(std::stop_token stop) {
    EverythingIndex everything;
    ExchangeRates rates(window_, rates_message_);
    std::unique_ptr<LocalIndex> local;
    std::optional<SearchUpdate> previous_local;
    while (!stop.stop_requested()) {
        Request request;
        {
            std::unique_lock lock(lock_);
            if (!wake_.wait(lock, stop, [&] { return pending_.has_value(); })) {
                break;
            }
            request = std::move(*pending_);
            pending_.reset();
        }
        const Cancellation cancellation{&current_, request.id};
        SearchUpdate update{request.version, Backend::Connecting, {}, {}, {}};
        try {
            const auto query = ParseQuery(request.text);
            if (auto action = query.location.empty() ? ParseQuickAction(request.text) : std::nullopt; action && !cancellation.requested()) {
                if (auto* conversion = std::get_if<MoneyConversion>(&*action)) {
                    update.answer = rates.quote(*conversion);
                } else {
                    update.answer = std::get<QuickAnswer>(std::move(*action));
                }
                publish(std::move(update), cancellation);
                continue;
            }
            if (!force_local_) {
                const auto status = everything.status();
                if (status == EverythingIndex::Status::Ready) {
                    if (auto matches = everything.search(query, cancellation)) {
                        update.backend = Backend::Everything;
                        update.matches = std::move(*matches);
                        publish(std::move(update), cancellation);
                        continue;
                    }
                } else if (status == EverythingIndex::Status::Loading && !local) {
                    publish(std::move(update), cancellation);
                    continue;
                }
            }
            if (cancellation.requested()) {
                continue;
            }
            if (!local) {
                local = std::make_unique<LocalIndex>(root_);
            }
            update.backend = Backend::Local;
            update.local = local->status();
            if (previous_local && previous_local->version == request.version &&
                previous_local->local.revision == update.local.revision) {
                update.matches = previous_local->matches;
            } else {
                update.matches = local->search(query, cancellation);
                if (!cancellation.requested()) {
                    previous_local = update;
                }
            }
        } catch (...) {
            update.backend = Backend::Unavailable;
        }
        publish(std::move(update), cancellation);
    }
}

} // namespace palette
