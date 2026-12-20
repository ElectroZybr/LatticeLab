#pragma once

#include <array>
#include <cstring>
#include <limits>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include <lattice-tools/TableAPI.hpp>

#include "Table.hpp"

namespace Data {

/// Таблица из одной части как `Lattice::Table`: справочники, CLI, загрузчик. Колонки — колонки
/// всех полей по порядку объявления; версии — в памяти `memory`. Запись ячейки — новая версия её
/// поля: читатели видят строку старой или новой, не наполовину. Строки можно искать по тексту
/// колонки-ключа. Методы — в контексте владельца.
class Rows : public Lattice::Table {
    using Error = Lattice::Exception<Rows>;

public:
    static constexpr size_t npos = std::numeric_limits<size_t>::max();

    explicit Rows(Transfer::DomainAPI& memory, size_t capacity = 16)
        : memory_(memory), table_({.parts = 1, .capacity = capacity}) {}

    Data::Table& table() noexcept { return table_; }
    const Data::Table& table() const noexcept { return table_; }

    template<class Tag>
    void add(Transfer::PoolLimits limits = {.buffers = 3}) {
        opened(table_.add<Tag>(limits));
    }
    void add(std::string name, std::vector<ColumnSchema> columns, Transfer::PoolLimits limits = {.buffers = 3}) {
        opened(table_.add(std::move(name), std::move(columns), limits));
    }

    bool canAddRow() const noexcept override { return true; }
    bool columnEditable(size_t index) const override { return column(index).type().write != nullptr; }

    size_t rows() const noexcept override { return table_.rows(0); }
    size_t columns() const noexcept override {
        size_t count = 0;
        for (const auto& field : fields_) count += table_.schema(field.id).columns.size();
        return count;
    }
    Lattice::ColumnView column(size_t index) const override {
        const auto [field, column] = locate(index);
        const auto& schema = table_.schema(field->id);
        const auto view = Cpu::columns(*field->latest, schema);
        return {schema.columns[column].name, schema.columns[column].type, view.element(column, 0), rows(),
                schema.columns[column].type.size};
    }
    void resize(size_t rows) override {
        if (rows > table_.capacity()) table_.reserve(std::max(rows, 2 * table_.capacity()), memory_);
        for (auto& field : fields_) refresh(field);
        for (auto& field : fields_) {
            const auto& schema = table_.schema(field.id);
            auto write = next(field);
            const auto view = Cpu::columns(write, schema);
            for (size_t c = 0; c < schema.columns.size(); ++c) {
                const size_t size = schema.columns[c].type.size;
                if (rows > this->rows())
                    std::memset(static_cast<std::byte*>(view.element(c, 0)) + this->rows() * size, 0,
                                (rows - this->rows()) * size);
            }
            view.setRows(rows);
            publish(field, std::move(write));
        }
        table_.setRows(0, rows);
        std::erase_if(keys_, [&](const auto& entry) { return entry.second >= rows; });
    }

    /// Колонка-ключ: текст уникален для каждой строки.
    template<class Tag>
    void setKey() {
        using T = typename Tag::type;
        static_assert(std::is_same_v<T, std::array<char, sizeof(T)>>, "a key is text: std::array<char, N>");
        const auto column = findColumn(columnName<Tag>());
        if (!column) throw Error("key column '{}' is not in the table", columnName<Tag>());
        key_ = *column;
        keys_.clear();
        const auto view = this->column(key_);
        for (size_t row = 0; row < rows(); ++row)
            if (auto name = text(view.element(row), view.type().size); !name.empty())
                keys_.emplace(std::move(name), row);
    }
    size_t find(std::string_view name) const {
        const auto found = keys_.find(std::string(name));
        return found == keys_.end() ? npos : found->second;
    }
    bool hasRow(std::string_view name) const { return find(name) != npos; }
    size_t requireRow(std::string_view name) const {
        const size_t row = find(name);
        if (row == npos) throw Error("row '{}' not found", name);
        return row;
    }
    /// Новая строка с этим ключом; остальные колонки — нули.
    size_t addRow(std::string_view name) {
        if (key_ == npos) throw Error("no key column: setKey<Tag>()");
        const auto type = column(key_).type();
        if (name.size() >= type.size) throw Error("key '{}' is longer than {} characters", name, type.size - 1);
        if (hasRow(name)) throw Error("row '{}' already exists", name);
        const size_t row = addRows(1);
        std::string value(type.size, '\0');
        std::copy(name.begin(), name.end(), value.begin());
        write(key_, row, value.data(), type);
        return row;
    }
    using Lattice::Table::column;
    using Lattice::Table::set;

    template<class Tag>
    std::span<const typename Tag::type> span() const {
        return column(columnName<Tag>()).template values<typename Tag::type>();
    }
    template<class Tag>
    const typename Tag::type& at(size_t row) const {
        return span<Tag>()[row];
    }
    /// Ячейка колонки тега — новой версией её поля.
    template<class Tag>
    void set(size_t row, const typename Tag::type& value) {
        const auto column = findColumn(columnName<Tag>());
        if (!column) throw Error("no column '{}'", columnName<Tag>());
        write(*column, row, &value, Lattice::tableType<typename Tag::type>());
    }

protected:
    void writeElement(size_t index, size_t row, const void* value) override {
        if (index == key_) {
            const auto name = text(value, this->column(key_).type().size);
            if (const auto found = keys_.find(name); found != keys_.end() && found->second != row)
                throw Error("row '{}' already exists", name);
        }
        const auto [field, column] = locate(index);
        auto& self = const_cast<Opened&>(*field);
        const auto& schema = table_.schema(self.id);
        const auto& type = schema.columns[column].type;
        auto draft = next(self);
        void* dst = Cpu::columns(draft, schema).element(column, row);
        if (type.assign)
            type.assign(dst, value);
        else
            std::memcpy(dst, value, type.size);
        publish(self, std::move(draft));
        written(index, row);
    }
    void written(size_t index, size_t row) override {
        if (index != key_) return;
        const auto view = this->column(key_);
        auto name = text(view.element(row), view.type().size);
        std::erase_if(keys_, [&](const auto& entry) { return entry.second == row; });
        if (!name.empty() && !keys_.emplace(std::move(name), row).second) throw Error("two rows have one key");
    }

private:
    struct Opened {
        Data::Table::FieldId id;
        std::optional<Transfer::ReadLease> latest;
    };

    static std::string text(const void* chars, size_t size) {
        return {static_cast<const char*>(chars), strnlen(static_cast<const char*>(chars), size)};
    }
    /// Поле и номер колонки в нём.
    std::pair<const Opened*, size_t> locate(size_t index) const {
        for (const auto& field : fields_) {
            const auto count = table_.schema(field.id).columns.size();
            if (index < count) return {&field, index};
            index -= count;
        }
        throw Error("no column {}", index);
    }
    /// Новое поле: пустая первая версия, чтобы колонки были видны сразу.
    void opened(Data::Table::FieldId id) {
        auto& field = fields_.emplace_back(Opened{.id = id});
        auto write = next(field);
        const auto view = Cpu::columns(write, table_.schema(id));
        std::memset(view.element(0, 0), 0, table_.schema(id).header());
        view.setRows(rows());
        publish(field, std::move(write));
    }
    /// Буфер следующей версии с копией последней.
    Transfer::WriteLease next(Opened& field) {
        auto write = table_.field(field.id, 0).write(memory_);
        if (!write) throw Error("no free buffer for field '{}'", table_.name(field.id));
        if (field.latest) {
            const auto from = Transfer::Cpu::map(*field.latest);
            const auto to = Transfer::Cpu::map(*write);
            std::memcpy(to.data(), from.data(), std::min(from.size(), to.size()));
        }
        return std::move(*write);
    }
    void publish(Opened& field, Transfer::WriteLease write) {
        auto& versions = table_.field(field.id, 0);
        field.latest = versions.publish(std::move(write)).read();
    }
    /// После смены раскладки последняя версия — уже в новой.
    void refresh(Opened& field) {
        if (auto latest = Cpu::latest(table_.field(field.id, 0))) field.latest = std::move(*latest);
    }

    Transfer::DomainAPI& memory_;
    Data::Table table_;
    std::vector<Opened> fields_;
    size_t key_ = npos;
    std::unordered_map<std::string, size_t> keys_;
};

}
