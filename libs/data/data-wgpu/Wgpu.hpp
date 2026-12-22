#pragma once

#include <transfer-wgpu/Storage.hpp>

#include "Array.hpp"
#include "CSR.hpp"
#include "Field.hpp"
#include "Halo.hpp"
#include "Tensor.hpp"
#include "Uniform.hpp"

namespace Data::Wgpu {

template<class T>
Array<const T> read(const ::Transfer::ReadLease& lease) {
    return {::Transfer::Wgpu::buffer(lease), lease.storage().layout()};
}

template<class T>
Array<T> write(::Transfer::WriteLease& lease) {
    return {::Transfer::Wgpu::buffer(lease), lease.storage().layout()};
}

template<class Tag>
Field<const Tag> read(const ::Transfer::ReadLease& lease, size_t rows) {
    return {::Transfer::Wgpu::buffer(lease), lease.storage().layout(), rows};
}

template<class Tag>
Field<Tag> write(::Transfer::WriteLease& lease, size_t rows) {
    return {::Transfer::Wgpu::buffer(lease), lease.storage().layout(), rows};
}

/// Привязка вида массива на GPU.
template<class T>
::Wgpu::Binding binding(uint32_t index, const Array<T>& view) {
    return {.binding = index, .buffer = &view.buffer(), .size = view.size_bytes()};
}

/// Привязка колонок поля: одна на поле, колонки — по byteOffset()/offset(); заголовок не входит.
template<class Tag>
::Wgpu::Binding binding(uint32_t index, const Field<Tag>& view) {
    return {.binding = index, .buffer = &view.buffer(), .size = view.dataBytes()};
}

/// Привязка uniform-буфера на GPU.
template<class T>
::Wgpu::Binding binding(uint32_t index, const Uniform<T>& view) {
    return {.binding = index, .buffer = &view.buffer(), .size = view.size()};
}

/// Привязка регулярного тензора на GPU.
template<class T, size_t Rank>
::Wgpu::Binding binding(uint32_t index, const Tensor<T, Rank>& view) {
    return {.binding = index, .buffer = &view.buffer(), .size = view.size_bytes()};
}

/// Привязка CSR-буфера на GPU.
template<class Index, class Value>
::Wgpu::Binding binding(uint32_t index, const CSR<Index, Value>& view) {
    return {.binding = index, .buffer = &view.buffer(), .size = view.size()};
}

/// Привязка списков отправки на GPU.
inline ::Wgpu::Binding binding(uint32_t index, const SendLists& view) {
    return {.binding = index, .buffer = &view.buffer(), .size = view.size()};
}

/// Привязка пакета строк поля на GPU.
template<class Tag>
::Wgpu::Binding binding(uint32_t index, const FieldPacket<Tag>& view) {
    return {.binding = index, .buffer = &view.buffer(), .size = view.capacityBytes()};
}

} // namespace Data::Wgpu
