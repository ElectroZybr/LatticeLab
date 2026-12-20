#pragma once

#include <memory>
#include <mutex>
#include <optional>
#include <vector>

#include "SourceAPI.hpp"

namespace Transfer {

/// Точка фиксации для читателей `SourceAPI`: пропускает наружу только снимки, зафиксированные
/// вызовом `commit()` или `publish()`, без копирования данных. Рабочие версии источника между
/// фиксациями читателям не видны.
class Gate final : public SourceAPI {
public:
    explicit Gate(SourceAPI& upstream);
    ~Gate() override;
    Gate(const Gate&) = delete;
    Gate& operator=(const Gate&) = delete;

    DatasetId dataset() const override { return upstream_.dataset(); }
    std::optional<Snapshot> latest() const override;
    ChangePlan changesSince(Stamp base, const Snapshot& target) const override;
    Subscription subscribe(std::function<void()> changed) override;
    bool isClosed() const override;
    std::size_t bufferCapacity() const override { return upstream_.bufferCapacity(); }

    /// Фиксирует текущую последнюю версию `upstream` без копирования; повтор той же версии не
    /// будит подписчиков.
    void commit();
    /// Фиксирует переданный снимок без копирования; повтор того же штампа не будит подписчиков.
    void publish(Snapshot snapshot);
    void close();

private:
    static void notify(const std::vector<std::weak_ptr<Async::Observer>>& observers);

    SourceAPI& upstream_;
    mutable std::mutex mutex_;
    std::optional<Snapshot> latest_;
    bool closed_ = false;
    std::vector<std::weak_ptr<Async::Observer>> observers_;
};

} // namespace Transfer
