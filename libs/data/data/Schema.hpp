#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <vector>

#include <lattice-tools/Exception.hpp>
#include <lattice-tools/TypeName.hpp>
#include <transfer/Types.hpp>

namespace Data {

/// Версионные метаданные части: число своих строк (`owned`) и общее с призраками гало (`total`).
struct PartMeta {
    uint32_t owned = 0;
    uint32_t total = 0;

    constexpr uint32_t rows() const noexcept { return owned; }
    friend bool operator==(const PartMeta&, const PartMeta&) = default;
};

/// Роль ресурса в прикладной модели: состояние (идёт в контрольные точки) или производный кэш.
enum class ResourceRole : uint8_t { State, Transient };

/// Описание типа колонки поля: имя, размер и выравнивание (без зависимости от TableAPI).
struct TypeDesc {
    std::string_view name;
    size_t size = 0;
    size_t alignment = 0;

    template<typename T>
    bool is() const noexcept {
        return name == Lattice::typeKey<T>() && size == sizeof(T) && alignment == alignof(T);
    }
    friend bool operator==(const TypeDesc&, const TypeDesc&) = default;
};

template<typename T>
constexpr TypeDesc typeDesc() noexcept {
    return {Lattice::typeKey<T>(), sizeof(T), alignof(T)};
}

/// Имя колонки тега: `Tag::name`, иначе имя типа.
template<class Tag>
constexpr std::string_view columnName() {
    if constexpr (requires { Tag::name; })
        return Tag::name;
    else
        return Lattice::typeName<Tag>();
}

struct ColumnSchema {
    std::string name;
    TypeDesc type;
    friend bool operator==(const ColumnSchema&, const ColumnSchema&) = default;
};

/// Буфер поля одной части: колонки подряд блоками по `capacity` строк, затем заголовок в 64
/// байтах. Ёмкость кратна 64 строкам: каждый блок начинается с границы 64 байт, размер буфера
/// однозначно даёт ёмкость.
struct FieldSchema {
    struct Header {
        uint32_t rows, capacity, columns, pad;
        uint64_t key, pad1;
    };
    static_assert(sizeof(Header) == 32);

    std::vector<ColumnSchema> columns;
    size_t capacity = 0;

    static constexpr size_t HeaderBytes = 64;
    static size_t round(size_t rows) { return (std::max<size_t>(rows, 1) + 63) / 64 * 64; }

    /// Начало колонки в байтах; при column == columns.size() — начало заголовка.
    uint64_t offset(size_t column) const {
        uint64_t at = 0;
        for (size_t i = 0; i < column; ++i) at += columns[i].type.size * capacity;
        return at;
    }
    uint64_t header() const { return offset(columns.size()); }
    uint64_t bytes() const { return header() + HeaderBytes; }
    /// Одинаковые имена, типы, порядок и ёмкость — одинаковый ключ.
    uint64_t key() const {
        uint64_t hash = 0xcbf29ce484222325;
        const auto mix = [&](uint64_t value) { hash = (hash ^ value) * 0x100000001b3; };
        for (const auto& column : columns) {
            for (char c : column.name) mix(uint8_t(c));
            for (char c : column.type.name) mix(uint8_t(c));
        }
        mix(capacity);
        return hash;
    }
    Transfer::Layout layout() const { return {.bytes = bytes(), .alignment = 64, .schema = key()}; }
    std::optional<size_t> find(std::string_view name) const {
        for (size_t i = 0; i < columns.size(); ++i)
            if (columns[i].name == name) return i;
        return std::nullopt;
    }
};

/// Схемы, в которых поле записывало версии: читатель доставленной версии находит её схему по
/// ключу раскладки. Общая с читателями других потоков.
class Schemas {
public:
    void add(const FieldSchema& schema) {
        std::lock_guard lock(mutex_);
        if (!locked(schema.key())) known_.push_back(std::make_shared<const FieldSchema>(schema));
    }
    std::shared_ptr<const FieldSchema> find(uint64_t key) const {
        std::lock_guard lock(mutex_);
        return locked(key);
    }

private:
    std::shared_ptr<const FieldSchema> locked(uint64_t key) const {
        for (const auto& schema : known_)
            if (schema->key() == key) return schema;
        return nullptr;
    }

    mutable std::mutex mutex_;
    std::vector<std::shared_ptr<const FieldSchema>> known_;
};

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
    static constexpr size_t columns = std::tuple_size_v<Columns>;
    using ValueType = typename std::tuple_element_t<0, Columns>::type;
    /// Все колонки поля имеют один и тот же тип элементов (скаляр, вектор, кватернион, тензор, D3Q19...).
    static constexpr bool uniform = []<class... C>(std::tuple<C...>*) {
        return (std::is_same_v<typename C::type, ValueType> && ...);
    }(static_cast<Columns*>(nullptr));

    /// Номер колонки в поле.
    template<class Column>
    static constexpr size_t index() {
        return []<class... C>(std::tuple<C...>*) {
            size_t at = 0, found = columns;
            ((std::is_same_v<C, Column> ? found = at : ++at), ...);
            return found;
        }(static_cast<Columns*>(nullptr));
    }
    /// Байты всех колонок одной строки.
    static constexpr size_t rowBytes() {
        return []<class... C>(std::tuple<C...>*) {
            return (sizeof(typename C::type) + ...);
        }(static_cast<Columns*>(nullptr));
    }
    /// Байты строки колонок до `At`-й.
    template<size_t At>
    static constexpr size_t rowOffset() {
        return []<size_t... I>(std::index_sequence<I...>) {
            return (size_t(0) + ... + sizeof(typename std::tuple_element_t<I, Columns>::type));
        }(std::make_index_sequence<At>());
    }
    static FieldSchema schema(size_t capacity) {
        FieldSchema schema{.capacity = FieldSchema::round(capacity)};
        [&]<class... C>(std::tuple<C...>*) {
            (schema.columns.push_back({std::string(columnName<C>()), typeDesc<typename C::type>()}), ...);
        }(static_cast<Columns*>(nullptr));
        return schema;
    }
};

/// Устройство-независимая математика раскладки непрерывного массива `T`.
template<class T>
struct ArraySchema {
    using Value = std::remove_const_t<T>;
    static_assert(std::is_trivially_copyable_v<Value> && std::is_standard_layout_v<Value>);
    static_assert(!std::is_volatile_v<T> && !std::is_pointer_v<Value> && !std::is_member_pointer_v<Value>);
    using Error = Lattice::Exception<ArraySchema>;

    /// Схема этой сборки (тип, размер, выравнивание), а не формат для сети.
    static constexpr uint64_t schema() noexcept {
        uint64_t hash = 0xcbf29ce484222325;
        for (char c : std::string_view{"Data.Array/v1:"}) hash = (hash ^ uint8_t(c)) * 0x100000001b3;
        for (char c : Lattice::typeKey<Value>()) hash = (hash ^ uint8_t(c)) * 0x100000001b3;
        for (uint64_t value : {uint64_t(sizeof(Value)), uint64_t(alignof(Value))})
            for (unsigned shift = 0; shift < 64; shift += 8) hash = (hash ^ uint8_t(value >> shift)) * 0x100000001b3;
        return hash;
    }

    static size_t bytes(size_t count) {
        if (count > std::numeric_limits<size_t>::max() / sizeof(Value))
            throw Error("array of {} elements exceeds the address space", count);
        return count * sizeof(Value);
    }

    static Transfer::Layout layout(size_t count) {
        return {.bytes = bytes(count), .alignment = alignof(Value), .schema = schema()};
    }

    /// Диапазон элементов → диапазон байтов, с проверкой границ.
    static Transfer::ByteRange byteRange(size_t extent, size_t offset, size_t count) {
        if (offset > extent || count > extent - offset) throw Error("array region exceeds its extent");
        bytes(extent); // проверить и весь массив, не только диапазон
        return {bytes(offset), bytes(count)};
    }

    static size_t count(uint64_t bytes, uint64_t storedSchema) {
        if (storedSchema != schema()) throw Error("array schema does not match '{}'", Lattice::typeKey<Value>());
        if (bytes > std::numeric_limits<size_t>::max() || bytes % sizeof(Value))
            throw Error("{} bytes do not contain whole addressable '{}' elements", bytes, Lattice::typeKey<Value>());
        return size_t(bytes / sizeof(Value));
    }
};

} // namespace Data
