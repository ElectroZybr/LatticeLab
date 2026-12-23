#pragma once

#include <atomic>
#include <memory>
#include <utility>
#include <vector>

#include <lattice-tools/Exception.hpp>
#include <transfer/Gate.hpp>

#include "Table.hpp"

namespace Data {

class Publication;

/// Опубликованные табличные данные для читателей (рендер): группа полей частей и опциональный
/// справочник по ключевой колонке.
struct PublishedSource {
    virtual ~PublishedSource() = default;
    virtual Publication& publication() = 0;
    virtual Table* lookup() { return nullptr; }
};

/// Группа шлюзов `Transfer::Gate` для согласованной публикации набора полей таблицы: читатели
/// видят только версии, зафиксированные вызовом `publish()`, без копирования данных.
class Publication : public PublishedSource {
public:
    explicit Publication(Table& table, std::vector<Table::FieldId> fields = {}, Table* lookup = nullptr)
        : alive_(std::make_shared<std::atomic<bool>>(true)), table_(table),
          fields_(fields.empty() ? table.fields() : std::move(fields)), lookup_(lookup) {
        gates_.reserve(fields_.size() * table_.count());
        for (const auto field : fields_)
            for (size_t part = 0; part < table_.count(); ++part)
                gates_.push_back(std::make_unique<Transfer::Gate>(table_.field(field, part).source()));
    }
    ~Publication() override {
        alive_->store(false, std::memory_order_release);
        close();
    }
    Publication(const Publication&) = delete;
    Publication& operator=(const Publication&) = delete;

    std::shared_ptr<const std::atomic<bool>> aliveToken() const noexcept { return alive_; }

    void publish() {
        for (auto& gate : gates_) gate->commit();
    }
    Table& table() noexcept { return table_; }
    const std::vector<Table::FieldId>& fields() const noexcept { return fields_; }
    Transfer::SourceAPI& source(Table::FieldId field, size_t part) {
        for (size_t i = 0; i < fields_.size(); ++i)
            if (fields_[i] == field && part < table_.count()) return *gates_[i * table_.count() + part];
        throw Lattice::Exception<Publication>("field {} of part {} is not published", field, part);
    }
    void close() {
        for (auto& gate : gates_) gate->close();
    }
    bool idle() const { return true; }

    Publication& publication() override { return *this; }
    Table* lookup() override { return lookup_; }
    void setLookup(Table* table) noexcept { lookup_ = table; }

private:
    std::shared_ptr<std::atomic<bool>> alive_;
    Table& table_;
    std::vector<Table::FieldId> fields_;
    Table* lookup_ = nullptr;
    std::vector<std::unique_ptr<Transfer::Gate>> gates_;
};

} // namespace Data
