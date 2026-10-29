#pragma once

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstring>
#include <new>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include <Lattice/tools/TypeName.hpp>
#include <Lattice/tools/Exception.hpp>
#include <Lattice/kernel/TableAPI.hpp>

namespace Data {

/// Name of a column: the tag's own `name` (`static constexpr std::string_view name`) or its
/// type name. Columns are looked up by name too, so names are unique within a table.
template<class Tag>
constexpr std::string_view columnName() {
    if constexpr (requires { Tag::name; })
        return Tag::name;
    else
        return Lattice::typeName<Tag>();
}

/**
 @brief Контейнер табличных данных в формате Structure of Arrays.

 Хранит данные по колонкам в общем непрерывном буфере и предоставляет
 типизированный доступ к значениям, управление колонками и размером таблицы.
*/

class SoA : public Lattice::Table {
public:
    SoA() = default;
    SoA(const SoA&) = delete;
    SoA& operator=(const SoA&) = delete;
    SoA(SoA&& other) noexcept
        : size_(std::exchange(other.size_, 0)), capacity_(std::exchange(other.capacity_, 0)),
          storageBytes_(std::exchange(other.storageBytes_, 0)), storage_(std::exchange(other.storage_, nullptr)),
          columns_(std::move(other.columns_)) {}

    SoA& operator=(SoA&& other) noexcept {
        if (this == &other) return *this;
        releaseStorage();
        size_ = std::exchange(other.size_, 0);
        capacity_ = std::exchange(other.capacity_, 0);
        storageBytes_ = std::exchange(other.storageBytes_, 0);
        storage_ = std::exchange(other.storage_, nullptr);
        columns_ = std::move(other.columns_);
        return *this;
    }

    ~SoA() { releaseStorage(); }

    // -----------------------------------------------------------------
    // Public API
    // -----------------------------------------------------------------

    void clear() noexcept { size_ = 0; }

    void reserve(size_t required) {
        if (required <= capacity_) return;

        size_t newCapacity = capacity_ == 0 ? required : capacity_;
        while (newCapacity < required) newCapacity = newCapacity * 3 / 2 + 1;

        relayout(newCapacity);
    }

    void resize(size_t n) override {
        reserve(n);
        size_ = n;
    }

    [[nodiscard]] size_t size() const noexcept { return size_; }
    [[nodiscard]] size_t capacity() const noexcept { return capacity_; }
    [[nodiscard]] size_t storageBytes() const noexcept { return storageBytes_; }

    [[nodiscard]] size_t rows() const noexcept override { return size_; }

    /// The whole storage block: every column at its offset, capacity() rows each;
    /// its size is a multiple of 4 bytes.
    [[nodiscard]] std::span<const std::byte> bytes() const noexcept { return {storage_, storageBytes_}; }

    /// Byte offset of a visible column inside bytes().
    [[nodiscard]] size_t columnOffset(size_t index) const {
        size_t visibleIndex = 0;
        for (const auto& column : columns_)
            if (column.active && visibleIndex++ == index) return column.offset;
        throw Lattice::Exception<SoA>("Column {} is out of range [0, {})", index, visibleIndex);
    }

    [[nodiscard]] size_t columns() const noexcept override {
        return std::count_if(columns_.begin(), columns_.end(), [](const Column& column) { return column.active; });
    }

    using Lattice::Table::column;

    [[nodiscard]] Lattice::ColumnView column(size_t index) const override {
        size_t visibleIndex = 0;
        for (const auto& column : columns_) {
            if (!column.active) continue;
            if (visibleIndex++ != index) continue;

            return {column.name, column.type, storage_ ? storage_ + column.offset : nullptr, size_, column.elementSize};
        }

        throw Lattice::Exception<SoA>("Column {} is out of range [0, {})", index, visibleIndex);
    }

protected:
    void* mutableElement(size_t index, size_t row) override {
        if (row >= size_) throw Lattice::Exception<SoA>("Row {} is out of range", row);

        size_t visibleIndex = 0;
        for (auto& column : columns_) {
            if (!column.active) continue;
            if (visibleIndex++ == index) return storage_ + column.offset + row * column.elementSize;
        }

        throw Lattice::Exception<SoA>("Column {} is out of range", index);
    }

public:
    // -------
    // Add/remove column
    template<class Tag>
    typename Tag::type* addCol() {
        using T = typename Tag::type;
        static_assert(std::is_trivially_copyable_v<T>);
        static_assert(std::is_standard_layout_v<T>);

        const size_t id = typeId<Tag>();

        if (id >= columns_.size()) columns_.resize(id + 1);

        Column& col = columns_[id];
        if (col.active) {
            assert(col.type.is<T>());
            return getCol<Tag>();
        }

        const std::string_view name = columnName<Tag>();
        for (size_t other = 0; other < columns_.size(); ++other)
            if (other != id && columns_[other].active && columns_[other].name == name)
                throw Lattice::Exception<SoA>("Column '{}' already exists: give the tag a `name`", name);
        col.name = name;
        col.elementSize = sizeof(T);
        col.alignment = alignof(T);
        col.type = Lattice::tableType<T>();
        col.active = true;

        relayout(capacity_);

        return getCol<Tag>();
    }

    template<class Tag>
    void removeCol() {
        const size_t id = typeId<Tag>();

        if (id >= columns_.size() || !columns_[id].active) {
            throw Lattice::Exception<SoA>("Column '{}' not found", columnName<Tag>());
        }

        columns_[id] = Column{};
        relayout(capacity_);
    }
    /// Exchange the values of two columns of one type without copying them: their storage
    /// is swapped. Pointers taken before point to the other column after.
    template<class A, class B>
    void swapColumns() {
        static_assert(std::is_same_v<typename A::type, typename B::type>);
        auto* a = findColumn<A>();
        auto* b = findColumn<B>();
        if (!a || !b)
            throw Lattice::Exception<SoA>("swap of '{}' and '{}': no such column", columnName<A>(), columnName<B>());
        std::swap(a->offset, b->offset);
    }

    // -------
    // Сырой указатель на колонку
    template<class Tag>
    [[nodiscard]] typename Tag::type* getCol() noexcept {
        using T = typename Tag::type;
        auto* column = findColumn<Tag>();
        if (!column) return nullptr;
        return reinterpret_cast<T*>(storage_ + column->offset);
    }

    template<class Tag>
    [[nodiscard]] const typename Tag::type* getCol() const noexcept {
        using T = typename Tag::type;
        const auto* column = findColumn<Tag>();
        if (!column) return nullptr;
        return reinterpret_cast<T*>(storage_ + column->offset);
    }

    [[nodiscard]] void* get(std::string_view name) noexcept {
        for (auto& column : columns_) {
            if (column.active && column.name == name) return storage_ + column.offset;
        }

        return nullptr;
    }

    [[nodiscard]] const void* get(std::string_view name) const noexcept {
        for (const auto& column : columns_) {
            if (column.active && column.name == name) return storage_ + column.offset;
        }

        return nullptr;
    }

    [[nodiscard]] bool has(std::string_view name) const noexcept { return findColumn(name) != nullptr; }

    // -------
    // require
    template<class Tag>
    [[nodiscard]] typename Tag::type* require() {
        using T = typename Tag::type;
        auto* column = findColumn<Tag>();
        if (!column) { throw Lattice::Exception<SoA>("Column '{}' not found", columnName<Tag>()); }
        return reinterpret_cast<T*>(storage_ + column->offset);
    }

    template<class Tag>
    [[nodiscard]] const typename Tag::type* require() const {
        using T = typename Tag::type;
        const auto* column = findColumn<Tag>();
        if (!column) { throw Lattice::Exception<SoA>("Column '{}' not found", columnName<Tag>()); }
        return reinterpret_cast<const T*>(storage_ + column->offset);
    }
    // -------
    // span
    template<class Tag>
    [[nodiscard]] std::span<typename Tag::type> span() noexcept {
        return {getCol<Tag>(), size_};
    }

    template<class Tag>
    [[nodiscard]] std::span<const typename Tag::type> span() const noexcept {
        return {getCol<Tag>(), size_};
    }

    /// Column by name, typed: for code that is told column names (a layout) instead
    /// of tags. Throws with the list of columns when absent or of another type.
    template<class T>
    [[nodiscard]] std::span<T> span(std::string_view name) {
        return {const_cast<T*>(std::as_const(*this).template span<T>(name).data()), size_};
    }

    template<class T>
    [[nodiscard]] std::span<const T> span(std::string_view name) const {
        const Column* column = findColumn(name);
        if (!column) {
            std::string names;
            for (const auto& col : columns_)
                if (col.active) names += (names.empty() ? "" : ", ") + col.name;
            throw Lattice::Exception<SoA>("Column '{}' not found; columns: [{}]", name, names);
        }
        if (!column->type.template is<std::remove_cv_t<T>>())
            throw Lattice::Exception<SoA>("Column '{}' contains '{}', requested '{}'", name, column->type.name,
                                          Lattice::typeKey<std::remove_cv_t<T>>());
        return {reinterpret_cast<const T*>(storage_ + column->offset), size_};
    }
    // -------
    // доступ по индексу
    template<class Tag>
    [[nodiscard]] typename Tag::type& at(size_t index) noexcept {
        return getCol<Tag>()[index];
    }

    template<class Tag>
    [[nodiscard]] const typename Tag::type& at(size_t index) const noexcept {
        return getCol<Tag>()[index];
    }

    void swapRows(size_t a, size_t b) noexcept {
        if (a == b) return;

        alignas(64) std::byte scratch[64];

        for (const Column& col : columns_) {
            if (!col.active) continue;

            std::byte* lhs = storage_ + col.offset + a * col.elementSize;
            std::byte* rhs = storage_ + col.offset + b * col.elementSize;

            if (col.elementSize <= sizeof(scratch)) {
                std::memcpy(scratch, lhs, col.elementSize);
                std::memcpy(lhs, rhs, col.elementSize);
                std::memcpy(rhs, scratch, col.elementSize);
            } else {
                std::vector<std::byte> tmp(col.elementSize);
                std::memcpy(tmp.data(), lhs, col.elementSize);
                std::memcpy(lhs, rhs, col.elementSize);
                std::memcpy(rhs, tmp.data(), col.elementSize);
            }
        }
    }

private:
    struct Column {
        std::string name;
        size_t offset = 0;
        size_t elementSize = 0;
        size_t alignment = 0;
        Lattice::TableType type;
        bool active = false;
    };

    size_t size_ = 0;
    size_t capacity_ = 0;
    size_t storageBytes_ = 0;
    std::byte* storage_ = nullptr;
    std::vector<Column> columns_;

    // ----- type → dense id -----
    static size_t& nextTypeId() {
        static size_t counter = 0;
        return counter;
    }

    template<class Tag>
    static size_t typeId() {
        static const size_t id = nextTypeId()++;
        return id;
    }

    static size_t alignUp(size_t value, size_t alignment) noexcept {
        return (value + alignment - 1) & ~(alignment - 1);
    }

    template<class Tag>
    Column* findColumn() noexcept {
        const auto id = typeId<Tag>();

        if (id >= columns_.size()) return nullptr;

        Column& col = columns_[id];

        if (!col.active) return nullptr;

        if (!col.type.template is<typename Tag::type>()) return nullptr;
        return &col;
    }

    template<class Tag>
    const Column* findColumn() const noexcept {
        const auto id = typeId<Tag>();

        if (id >= columns_.size()) return nullptr;

        const Column& col = columns_[id];

        if (!col.active) return nullptr;

        if (!col.type.template is<typename Tag::type>()) return nullptr;

        return &col;
    }

    Column* findColumn(std::string_view name) noexcept {
        return const_cast<Column*>(std::as_const(*this).findColumn(name));
    }

    const Column* findColumn(std::string_view name) const noexcept {
        for (const auto& col : columns_) {
            if (col.active && col.name == name) return &col;
        }

        return nullptr;
    }

    /// Storage on a cache line: the columns' offsets keep their lines.
    static std::byte* allocate(size_t bytes) {
        if (!bytes) return nullptr;
        auto* storage = static_cast<std::byte*>(::operator new(bytes, std::align_val_t{64}));
        std::memset(storage, 0, bytes);
        return storage;
    }

    static void deallocate(std::byte* ptr) noexcept {
        if (ptr) ::operator delete(ptr, std::align_val_t{64});
    }

    void releaseStorage() noexcept {
        deallocate(storage_);
        storage_ = nullptr;
        storageBytes_ = 0;
        capacity_ = 0;
    }

    void relayout(size_t newCapacity) {
        const size_t oldColumnCount = columns_.size();
        std::vector<Column> oldColumns = columns_;
        std::byte* oldStorage = storage_;

        // A column starts on a cache line: vector loads of a row range do not straddle lines.
        constexpr size_t Line = 64;
        size_t totalBytes = 0;
        for (Column& col : columns_) {
            if (!col.active) continue;
            totalBytes = alignUp(totalBytes, std::max(col.alignment, Line));
            col.offset = totalBytes;
            totalBytes += col.elementSize * newCapacity;
        }
        // Whole 32-bit words: the block can be copied as is (e.g. to a GPU buffer).
        totalBytes = alignUp(totalBytes, 4);

        std::byte* newStorage = allocate(totalBytes);

        if (oldStorage && newStorage && size_ > 0) {
            for (size_t i = 0; i < oldColumnCount; ++i) {
                if (!oldColumns[i].active) continue;
                std::memcpy(newStorage + columns_[i].offset, oldStorage + oldColumns[i].offset,
                            oldColumns[i].elementSize * size_);
            }
        }

        deallocate(oldStorage);
        storage_ = newStorage;
        storageBytes_ = totalBytes;
        capacity_ = newCapacity;
    }
};
}
