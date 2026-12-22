#pragma once

#include <cstdint>
#include <type_traits>

#include <data/Schema.hpp>
#include <lattice-tools/Exception.hpp>
#include <transfer/Types.hpp>
#include <wgpu/Resources.hpp>

namespace Data::Wgpu {

/// Поле одной части на GPU: буфер версии, метаданные `PartMeta` (`owned`/`total`) и смещения
/// колонок в нём. Заголовок лежит сразу после данных поля.
template<class Tag>
class Field {
    using RawTag = std::remove_const_t<Tag>;
    static constexpr bool ReadOnly = std::is_const_v<Tag>;
    using Schema = Data::Field<RawTag>;

public:
    using Resource = RawTag;
    using ReduceValue = std::conditional_t<Schema::uniform, typename Schema::ValueType, void>;
    static constexpr size_t ColumnCount = Schema::columns;

    Field(const ::Wgpu::Buffer& buffer, const ::Transfer::Layout& layout, PartMeta meta)
        : buffer_(&buffer), capacity_(0), meta_(meta) {
        init(layout);
    }
    Field(const ::Wgpu::Buffer& buffer, const ::Transfer::Layout& layout, size_t rows)
        : buffer_(&buffer), capacity_(0), meta_{0, 0} {
        init(layout);
        if (rows > capacity_) throw Lattice::Exception<Field>("{} rows in a part of capacity {}", rows, capacity_);
        meta_ = {uint32_t(rows), uint32_t(rows)};
    }

    const ::Wgpu::Buffer& buffer() const noexcept { return *buffer_; }
    size_t rows() const noexcept { return meta_.owned; }
    size_t ownedRows() const noexcept { return meta_.owned; }
    size_t totalRows() const noexcept { return meta_.total; }
    PartMeta meta() const noexcept { return meta_; }
    void setMeta(PartMeta meta)
        requires(!ReadOnly)
    {
        if (meta.total > capacity_ || meta.owned > meta.total)
            throw Lattice::Exception<Field>("invalid part meta ({}/{}) for capacity {}", meta.owned, meta.total,
                                            capacity_);
        meta_ = meta;
    }
    void setTotalRows(size_t total)
        requires(!ReadOnly)
    {
        if (total > capacity_)
            throw Lattice::Exception<Field>("invalid total rows {} for capacity {}", total, capacity_);
        setMeta({meta_.owned, uint32_t(total)});
    }

    size_t capacity() const noexcept { return capacity_; }
    uint64_t dataBytes() const noexcept { return uint64_t(Schema::rowBytes()) * capacity_; }
    uint64_t headerOffset() const noexcept { return dataBytes(); }

    /// Начало колонки в байтах от начала буфера.
    template<class Column>
    uint64_t byteOffset() const {
        constexpr auto at = Schema::template index<Column>();
        static_assert(at < Schema::columns, "the column is not in this field");
        return uint64_t(Schema::template rowOffset<at>()) * capacity_;
    }
    /// Начало колонки в элементах её типа: `field[offset + row]` в шейдере.
    template<class Column>
    uint64_t offset() const {
        const uint64_t bytes = byteOffset<Column>();
        constexpr uint64_t elemSize = sizeof(typename Column::type);
        if (bytes % elemSize != 0)
            throw Lattice::Exception<Field>("column offset {} is not aligned to {} bytes", bytes, elemSize);
        return bytes / elemSize;
    }

private:
    void init(const ::Transfer::Layout& layout) {
        if (layout.bytes < FieldSchema::HeaderBytes)
            throw Lattice::Exception<Field>("{} bytes too small for a field header", layout.bytes);
        if (layout.bytes > buffer_->size()) throw Lattice::Exception<Field>("field exceeds its GPU allocation");
        const uint64_t data = layout.bytes - FieldSchema::HeaderBytes;
        constexpr uint64_t rowSize = Schema::rowBytes();
        if (data % rowSize != 0)
            throw Lattice::Exception<Field>("{} data bytes not divisible by row size {}", data, rowSize);
        capacity_ = size_t(data / rowSize);
        if (capacity_ == 0 || capacity_ % 64 != 0)
            throw Lattice::Exception<Field>("field capacity {} must be a nonzero multiple of 64", capacity_);
        if (layout.schema != Schema::schema(capacity_).key())
            throw Lattice::Exception<Field>("field schema does not match '{}'", Lattice::typeName<RawTag>());
        if (meta_.total > capacity_ || meta_.owned > meta_.total)
            throw Lattice::Exception<Field>("invalid part meta ({}/{}) for capacity {}", meta_.owned, meta_.total,
                                            capacity_);
    }

    const ::Wgpu::Buffer* buffer_;
    size_t capacity_;
    PartMeta meta_;
};

} // namespace Data::Wgpu
