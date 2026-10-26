#pragma once

#include <algorithm>
#include <array>
#include <type_traits>
#include <cstddef>
#include <cstring>
#include <limits>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>

#include "SoA.hpp"

namespace StdData {

/**
 @brief Таблица с поиском строки по значению столбца-ключа.

 Ключ — обычный столбец с текстом (`std::array<char, N>`, например `Element`): имя строки —
 это её данные, без отдельного реестра. Индекс ключ → строка следует за каждой записью в
 столбец-ключ, в том числе через общий контракт `Lattice::Table::write`.
*/

class NamedSoA : public SoA {
public:
    static constexpr size_t npos = std::numeric_limits<size_t>::max();

    NamedSoA() = default;

    /// The key column, added before; its text is unique per row.
    template<class Tag>
    void setKey() {
        using T = typename Tag::type;
        static_assert(std::is_same_v<T, std::array<char, sizeof(T)>>,
                      "The key of a NamedSoA is text: std::array<char, N>");
        const auto column = Lattice::Table::findColumn(columnName<Tag>());
        if (!column) throw Lattice::Exception<NamedSoA>("Key column '{}' is not in the table", columnName<Tag>());
        key_ = *column;
        reindex();
    }

    void clear() noexcept {
        SoA::clear();
        rows_.clear();
    }

    [[nodiscard]] size_t find(std::string_view name) const noexcept {
        const auto found = rows_.find(std::string(name));
        return found == rows_.end() ? npos : found->second;
    }

    [[nodiscard]] bool hasRow(std::string_view name) const noexcept { return find(name) != npos; }

    /// A row with this key; the other columns keep their defaults.
    [[nodiscard]] size_t addRow(std::string_view name) {
        requireKey();
        const auto type = column(key_).type();
        if (name.size() >= type.size)
            throw Lattice::Exception<NamedSoA>("Key '{}' is longer than {} characters", name, type.size - 1);
        if (hasRow(name)) throw Lattice::Exception<NamedSoA>("Row '{}' already exists", name);
        const size_t row = addRows(1);
        std::string text(type.size, '\0');
        std::copy(name.begin(), name.end(), text.begin());
        write(key_, row, text.data(), type);
        return row;
    }

    [[nodiscard]] size_t requireRow(std::string_view name) const {
        const size_t row = find(name);
        if (row == npos) throw Lattice::Exception<NamedSoA>("Row '{}' not found", name);
        return row;
    }

    void resize(size_t rows) override {
        SoA::resize(rows);
        std::erase_if(rows_, [&](const auto& entry) { return entry.second >= rows; });
    }

protected:
    void writeElement(size_t column, size_t row, const void* value) override {
        // A key another row has is refused before the cell changes.
        if (column == key_) {
            const auto next = text(static_cast<const char*>(value), this->column(key_).type().size);
            if (const auto found = rows_.find(next); found != rows_.end() && found->second != row)
                throw Lattice::Exception<NamedSoA>("Row '{}' already exists", next);
        }
        SoA::writeElement(column, row, value);
    }

    void written(size_t column, size_t row) override {
        if (column != key_) return;
        const auto key = this->column(key_);
        auto next = text(static_cast<const char*>(key.element(row)), key.type().size);
        std::erase_if(rows_, [&](const auto& entry) { return entry.second == row; });
        if (!next.empty() && !rows_.emplace(std::move(next), row).second)
            throw Lattice::Exception<NamedSoA>("Two rows have the key '{}'",
                                               text(static_cast<const char*>(key.element(row)), key.type().size));
    }

private:
    static std::string text(const char* chars, size_t size) { return {chars, strnlen(chars, size)}; }

    void requireKey() const {
        if (key_ == npos) throw Lattice::Exception<NamedSoA>("NamedSoA has no key column: setKey<Tag>()");
    }

    void reindex() {
        rows_.clear();
        const auto key = column(key_);
        for (size_t row = 0; row < rows(); ++row)
            if (auto name = text(static_cast<const char*>(key.element(row)), key.type().size); !name.empty())
                rows_.emplace(std::move(name), row);
    }

    size_t key_ = npos;
    std::unordered_map<std::string, size_t> rows_;
};

} // namespace StdData
