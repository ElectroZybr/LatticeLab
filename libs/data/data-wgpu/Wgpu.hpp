#pragma once

#include <transfer-wgpu/Storage.hpp>

#include "ArrayView.hpp"
#include "Field.hpp"
#include "Uniform.hpp"

namespace Data::Wgpu {

template<class T>
ArrayView<const T> read(const ::Transfer::ReadLease& lease) {
    return {::Transfer::Wgpu::buffer(lease), lease.storage().layout()};
}

template<class T>
ArrayView<T> write(::Transfer::WriteLease& lease) {
    return {::Transfer::Wgpu::buffer(lease), lease.storage().layout()};
}

template<class Tag>
FieldView<Tag> read(const ::Transfer::ReadLease& lease, size_t rows) {
    return {::Transfer::Wgpu::buffer(lease), lease.storage().layout(), rows};
}

template<class Tag>
FieldView<Tag> write(::Transfer::WriteLease& lease, size_t rows) {
    return {::Transfer::Wgpu::buffer(lease), lease.storage().layout(), rows};
}

/// Привязка вида массива на GPU.
template<class T>
::Wgpu::Binding binding(uint32_t index, const ArrayView<T>& view) {
    return {.binding = index, .buffer = &view.buffer(), .size = view.size_bytes()};
}

/// Привязка колонок поля: одна на поле, колонки — по byteOffset()/offset(); заголовок не входит.
template<class Tag>
::Wgpu::Binding binding(uint32_t index, const FieldView<Tag>& view) {
    return {.binding = index, .buffer = &view.buffer(), .size = view.dataBytes()};
}

/// Привязка uniform-буфера на GPU.
template<class T>
::Wgpu::Binding binding(uint32_t index, const Uniform<T>& view) {
    return {.binding = index, .buffer = &view.buffer(), .size = view.size()};
}

} // namespace Data::Wgpu
