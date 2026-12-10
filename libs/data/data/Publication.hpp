#pragma once

#include <algorithm>
#include <async/Completion.hpp>
#include <async/Observer.hpp>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

#include <lattice-tools/Exception.hpp>
#include <transfer/Domain.hpp>
#include <transfer/SourceAPI.hpp>

#include "Table.hpp"

namespace Data {

/// Поля таблицы для читателей — только в согласованной точке (конец шага), а не каждая рабочая
/// версия: доменно-независимый шлюз `Gate` фиксирует последний снимок при publish() без копии в
/// текущем домене писателя (`cpu0` или `gpu0`). Если читатель в том же домене (`gpu0`), его
/// `Transfer::Input` / `Link` берёт zero-copy alias; в другом домене — переносит напрямую.
/// Методы publish()/close() — в контексте владельца таблицы.
class Publication {
public:
    Publication(Table& table, std::vector<Table::FieldId> fields, Transfer::DomainAPI& memory)
        : table_(table), fields_(std::move(fields)) {
        (void)memory;
        for (const auto field : fields_)
            for (size_t part = 0; part < table.count(); ++part)
                entries_.push_back({field, part, std::make_unique<Gate>(table.field(field, part).source())});
    }
    ~Publication() { close(); }
    Publication(const Publication&) = delete;
    Publication& operator=(const Publication&) = delete;

    /// Фиксирует текущие последние версии опубликованных полей во всех частях без копирования.
    void publish() {
        for (auto& entry : entries_) {
            if (const auto latest = table_.field(entry.field, entry.part).source().latest())
                entry.gate->publish(*latest);
        }
    }

    Table& table() noexcept { return table_; }
    const std::vector<Table::FieldId>& fields() const noexcept { return fields_; }
    /// Опубликованные версии поля части — для `FieldInput` читателя.
    Transfer::SourceAPI& source(Table::FieldId field, size_t part) { return *find(field, part).gate; }

    void close() {
        for (auto& entry : entries_) entry.gate->close();
    }
    bool idle() const { return true; }

private:
    class Gate final : public Transfer::SourceAPI {
    public:
        explicit Gate(Transfer::SourceAPI& upstream) : upstream_(upstream) {}

        Transfer::DatasetId dataset() const override { return upstream_.dataset(); }

        std::optional<Transfer::Snapshot> latest() const override {
            std::lock_guard lock(mutex_);
            return closed_ ? std::nullopt : latest_;
        }

        Transfer::ChangePlan changesSince(Transfer::Stamp base, const Transfer::Snapshot& target) const override {
            return upstream_.changesSince(base, target);
        }

        Transfer::Subscription subscribe(std::function<void()> changed) override {
            if (!changed) throw Lattice::Exception<Publication>("Empty publication subscriber callback");
            auto observer = std::make_shared<Async::Observer>();
            observer->callback = std::move(changed);
            {
                std::lock_guard lock(mutex_);
                if (closed_) throw Lattice::Exception<Publication>("Publication source closed");
                std::erase_if(observers_, [](const auto& w) { return w.expired(); });
                observers_.push_back(observer);
            }
            return Transfer::Subscription{std::move(observer)};
        }

        bool isClosed() const override {
            std::lock_guard lock(mutex_);
            return closed_;
        }

        std::size_t bufferCapacity() const override { return upstream_.bufferCapacity(); }

        void publish(Transfer::Snapshot snap) {
            std::vector<std::weak_ptr<Async::Observer>> observers;
            {
                std::lock_guard lock(mutex_);
                if (closed_ || (latest_ && latest_->stamp() == snap.stamp())) return;
                latest_ = std::move(snap);
                observers = observers_;
            }
            notify(observers);
        }

        void close() {
            std::vector<std::weak_ptr<Async::Observer>> observers;
            {
                std::lock_guard lock(mutex_);
                if (closed_) return;
                closed_ = true;
                latest_.reset();
                observers = std::move(observers_);
                observers_.clear();
            }
            notify(observers);
        }

    private:
        static void notify(const std::vector<std::weak_ptr<Async::Observer>>& observers) {
            for (const auto& weak : observers)
                if (const auto observer = weak.lock()) (void)Async::invoke(observer);
        }

        Transfer::SourceAPI& upstream_;
        mutable std::mutex mutex_;
        std::optional<Transfer::Snapshot> latest_;
        bool closed_ = false;
        std::vector<std::weak_ptr<Async::Observer>> observers_;
    };

    struct Entry {
        Table::FieldId field;
        size_t part;
        std::unique_ptr<Gate> gate;
    };

    Entry& find(Table::FieldId field, size_t part) {
        for (auto& entry : entries_)
            if (entry.field == field && entry.part == part) return entry;
        throw Lattice::Exception<Publication>("field {} of part {} is not published", field, part);
    }

    Table& table_;
    std::vector<Table::FieldId> fields_;
    std::vector<Entry> entries_;
};

/// Published tabular data for readers: a Data::Publication of part fields and an optional lookup table
/// indexed by a key column (e.g. per-kind properties). Readers bind columns by name.
struct PublishedSource {
    virtual ~PublishedSource() = default;
    virtual Publication& publication() = 0;
    virtual Table* lookup() { return nullptr; }
};

} // namespace Data
