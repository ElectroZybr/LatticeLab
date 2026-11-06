#pragma once

#include <data/Field.hpp>
#include <transferwgpu/Storage.hpp>
#include <wgpu/Types.hpp>

namespace Data::Wgpu {

/// Поле одной части на GPU: буфер версии и места колонок в нём — для привязки и шейдера.
template<class Tag>
class FieldView {
    using Element = typename std::tuple_element_t<0, typename Field<Tag>::Columns>::type;
    static_assert([]<class... C>(std::tuple<C...>*) { return (std::is_same_v<typename C::type, Element> && ...); }(
                      static_cast<typename Field<Tag>::Columns*>(nullptr)),
                  "a shader reads the columns of a field as one array: one type");

public:
    FieldView(const ::Wgpu::Buffer& buffer, const ::Transfer::Layout& layout, size_t rows)
        : buffer_(&buffer),
          capacity_((layout.bytes - FieldSchema::HeaderBytes) / (Field<Tag>::columns * sizeof(Element))), rows_(rows) {
        if (rows > capacity_) throw Lattice::Exception<FieldView>("{} rows in a part of capacity {}", rows, capacity_);
    }
    const ::Wgpu::Buffer& buffer() const noexcept { return *buffer_; }
    size_t rows() const noexcept { return rows_; }
    size_t capacity() const noexcept { return capacity_; }
    /// Начало колонки в элементах: `field[offset + row]` в шейдере.
    template<class Column>
    uint64_t offset() const {
        constexpr auto at = Field<Tag>::template index<Column>();
        static_assert(at < Field<Tag>::columns, "the column is not in this field");
        return at * capacity_;
    }

private:
    const ::Wgpu::Buffer* buffer_;
    size_t capacity_;
    size_t rows_;
};

template<class Tag>
FieldView<Tag> read(const ::Transfer::ReadLease& lease, size_t rows) {
    return {::Transfer::Wgpu::buffer(lease), lease.storage().layout(), rows};
}
template<class Tag>
FieldView<Tag> write(::Transfer::WriteLease& lease, size_t rows) {
    return {::Transfer::Wgpu::buffer(lease), lease.storage().layout(), rows};
}
/// Привязка колонок поля: одна на поле, колонки — по offset(); заголовок не входит.
template<class Tag>
::Wgpu::Binding binding(uint32_t index, const FieldView<Tag>& view) {
    using Element = typename std::tuple_element_t<0, typename Field<Tag>::Columns>::type;
    return {
        .binding = index, .buffer = &view.buffer(), .size = Field<Tag>::columns * view.capacity() * sizeof(Element)};
}

}
