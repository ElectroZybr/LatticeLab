#pragma once

#include <memory>
#include <optional>
#include <vector>

#include <transfer/Domain.hpp>
#include <transfer/Link.hpp>

#include "Table.hpp"

namespace Data {

/// Поля таблицы для читателей — только в согласованной точке (конец шага), а не каждая рабочая
/// версия: у поля каждой части своя реплика в домене версий, туда приходит именно та версия, что
/// была последней при publish(), без копии. Читатели следуют за репликой (`source`). Методы — в
/// контексте владельца таблицы; перед уничтожением — close() и обслуживание домена до idle().
class Publication {
public:
    Publication(Table& table, std::vector<Table::FieldId> fields, Transfer::DomainAPI& memory)
        : table_(table), fields_(std::move(fields)) {
        for (const auto field : fields_)
            for (size_t part = 0; part < table.count(); ++part)
                entries_.push_back({field, part,
                                    std::make_unique<Transfer::Link>(
                                        table.field(field, part).source(), memory.provider(), memory.transport(),
                                        memory.executor(), Transfer::LinkOptions{.latest = false})});
    }
    ~Publication() { close(); }
    Publication(const Publication&) = delete;
    Publication& operator=(const Publication&) = delete;

    /// Последние версии полей всех частей — читателям; неизменённые не трогаются. Пока прошлая ещё
    /// едет, новая не просится: каждый запрос держит свою версию, и шаги быстрее доставки заняли бы
    /// все буферы поля; читатель получит следующую после доставки.
    void publish() {
        for (auto& entry : entries_) {
            if (entry.request && entry.request->status() == Transfer::Request::Status::Pending) continue;
            const auto latest = table_.field(entry.field, entry.part).source().latest();
            if (!latest || (entry.request && entry.request->target() == latest->stamp())) continue;
            entry.request = entry.link->request(*latest);
        }
    }

    Table& table() noexcept { return table_; }
    const std::vector<Table::FieldId>& fields() const noexcept { return fields_; }
    /// Опубликованные версии поля части — для `FieldInput` читателя.
    Transfer::SourceAPI& source(Table::FieldId field, size_t part) { return find(field, part).link->replica(); }

    void close() {
        for (auto& entry : entries_) entry.link->close();
    }
    bool idle() const {
        for (const auto& entry : entries_)
            if (entry.link->drain().status() == Transfer::Completion::Status::Pending) return false;
        return true;
    }

private:
    struct Entry {
        Table::FieldId field;
        size_t part;
        std::unique_ptr<Transfer::Link> link;
        std::optional<Transfer::Request> request;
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

}
