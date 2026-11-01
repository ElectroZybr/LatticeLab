#pragma once

#include <data/Array.hpp>
#include <transferwgpu/Storage.hpp>

#include "ArrayView.hpp"

namespace Data::Wgpu {

/// Доступ к версии массива в памяти GPU.
template<class T>
struct ArrayAccess {
    using ReadView = ArrayView<const T>;
    using WriteView = ArrayView<T>;
    static ReadView read(const ::Transfer::ReadLease& lease) {
        return {::Transfer::Wgpu::buffer(lease), lease.storage().layout()};
    }
    static WriteView write(::Transfer::WriteLease& lease) {
        return {::Transfer::Wgpu::buffer(lease), lease.storage().layout()};
    }
};

template<class T>
using Array = ::Data::Array<T, ArrayAccess<T>>;

}
