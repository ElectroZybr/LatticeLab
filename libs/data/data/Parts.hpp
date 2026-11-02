#pragma once

#include <algorithm>
#include <cstdint>
#include <memory>
#include <span>
#include <tuple>
#include <typeindex>
#include <vector>

#include <lattice-tools/Exception.hpp>
#include <lattice-tools/TypeName.hpp>
#include <transfer/Versions.hpp>
#include <transfercpu/Storage.hpp>

#include "SoA.hpp"

namespace Data {

/// Колонки поля объявляет его тег: `using Columns = std::tuple<…>` — колонки, которые пишутся
/// вместе; тег без Columns — одна колонка, он сам.
template<class Tag>
struct FieldColumns {
    using type = std::tuple<Tag>;
};
template<class Tag>
    requires requires { typename Tag::Columns; }
struct FieldColumns<Tag> {
    using type = typename Tag::Columns;
};

template<class Tag>
struct Field {
    using Columns = typename FieldColumns<Tag>::type;
    using Element = typename std::tuple_element_t<0, Columns>::type;
    static constexpr size_t columns = std::tuple_size_v<Columns>;
    static_assert([]<class... C>(std::tuple<C...>*) { return (std::is_same_v<typename C::type, Element> && ...); }(
                      static_cast<Columns*>(nullptr)),
                  "the columns of a field have one type");

    /// Номер колонки в поле: её блок в буфере части.
    template<class Column>
    static constexpr size_t index() {
        return []<class... C>(std::tuple<C...>*) {
            size_t at = 0, found = columns;
            ((std::is_same_v<C, Column> ? found = at : ++at), ...);
            return found;
        }(static_cast<Columns*>(nullptr));
    }

    /// Буфер поля одной части: колонки подряд блоками по `capacity` строк.
    static Transfer::Layout layout(size_t capacity) {
        uint64_t schema = 0xcbf29ce484222325;
        const auto mix = [&](std::string_view text) {
            for (char c : text) schema = (schema ^ uint8_t(c)) * 0x100000001b3;
        };
        [&]<class... C>(std::tuple<C...>*) { (mix(columnName<C>()), ...); }(static_cast<Columns*>(nullptr));
        mix(Lattice::typeName<Element>());
        schema = (schema ^ capacity) * 0x100000001b3;
        return {.bytes = columns * capacity * sizeof(Element), .alignment = 64, .schema = schema};
    }
};

/// Колонки поля одной части на CPU; ничем не владеет, живёт не дольше аренды.
template<class Tag, class Byte>
class FieldView {
    using Element =
        std::conditional_t<std::is_const_v<Byte>, const typename Field<Tag>::Element, typename Field<Tag>::Element>;

public:
    FieldView(std::span<Byte> bytes, size_t rows) : bytes_(bytes), rows_(rows) {
        if (rows > capacity())
            throw Lattice::Exception<FieldView>("{} rows in a part of capacity {}", rows, capacity());
    }
    size_t rows() const noexcept { return rows_; }
    size_t capacity() const noexcept { return bytes_.size() / (Field<Tag>::columns * sizeof(Element)); }
    template<class Column>
    std::span<Element> column() const {
        constexpr auto at = Field<Tag>::template index<Column>();
        static_assert(at < Field<Tag>::columns, "the column is not in this field");
        return {reinterpret_cast<Element*>(bytes_.data()) + at * capacity(), rows_};
    }

private:
    std::span<Byte> bytes_;
    size_t rows_;
};

/// Строки [begin, end) прежней версии поля — в новую, все колонки.
template<class Tag>
void carry(const FieldView<Tag, std::byte>& next, const FieldView<Tag, const std::byte>& old, size_t begin,
           size_t end) {
    [&]<class... C>(std::tuple<C...>*) {
        (std::copy(old.template column<C>().begin() + begin, old.template column<C>().begin() + end,
                   next.template column<C>().begin() + begin),
         ...);
    }(static_cast<typename Field<Tag>::Columns*>(nullptr));
}

namespace Cpu {
template<class Tag>
FieldView<Tag, const std::byte> read(const Transfer::ReadLease& lease, size_t rows) {
    return {Transfer::Cpu::map(lease), rows};
}
template<class Tag>
FieldView<Tag, std::byte> write(Transfer::WriteLease& lease, size_t rows) {
    return {Transfer::Cpu::map(lease), rows};
}
}

/// Строки, разрезанные на части; у каждого поля каждой части свои версии (`Transfer::Versions`).
/// Методы — в контексте владельца шага; перед уничтожением — close() и обслуживание доменов
/// до idle().
class Parts {
public:
    struct Shape {
        size_t parts;
        size_t capacity; // строк в части
    };

    explicit Parts(Shape shape) : shape_(shape), rows_(shape.parts) {}

    size_t count() const noexcept { return shape_.parts; }
    size_t capacity() const noexcept { return shape_.capacity; }
    size_t rows(size_t part) const { return rows_.at(part); }
    void setRows(size_t part, size_t rows) {
        if (rows > capacity())
            throw Lattice::Exception<Parts>("part {}: {} rows in capacity {}", part, rows, capacity());
        rows_.at(part) = rows;
    }

    template<class Tag>
    void add(Transfer::PoolLimits limits = {.buffers = 2}) {
        if (find(typeid(Tag))) throw Lattice::Exception<Parts>("field '{}' already exists", Lattice::typeName<Tag>());
        auto& entry = fields_.emplace_back(std::type_index(typeid(Tag)));
        for (size_t part = 0; part < count(); ++part)
            entry.parts.push_back(std::make_unique<Transfer::Versions>(Transfer::uniqueDataset(),
                                                                       Field<Tag>::layout(capacity()), limits));
    }
    template<class Tag>
    Transfer::Versions& field(size_t part) {
        auto* entry = find(typeid(Tag));
        if (!entry) throw Lattice::Exception<Parts>("no field '{}'", Lattice::typeName<Tag>());
        return *entry->parts.at(part);
    }
    /// Поле по типу тега: для исполнителя программы, которому тег известен только как тип.
    Transfer::Versions& field(std::type_index tag, size_t part) {
        auto* entry = find(tag);
        if (!entry) throw Lattice::Exception<Parts>("no field '{}'", tag.name());
        return *entry->parts.at(part);
    }

    void close() {
        for (auto& entry : fields_)
            for (auto& versions : entry.parts) versions->close();
    }
    bool idle() const {
        for (const auto& entry : fields_)
            for (const auto& versions : entry.parts)
                if (!versions->idle()) return false;
        return true;
    }

private:
    struct Entry {
        std::type_index tag;
        std::vector<std::unique_ptr<Transfer::Versions>> parts;
    };
    Entry* find(std::type_index tag) {
        for (auto& entry : fields_)
            if (entry.tag == tag) return &entry;
        return nullptr;
    }

    Shape shape_;
    std::vector<size_t> rows_;
    std::vector<Entry> fields_;
};

}
