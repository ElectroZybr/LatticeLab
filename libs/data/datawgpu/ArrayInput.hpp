#pragma once

#include <data/ArrayInput.hpp>

#include "Array.hpp"

namespace Data::Wgpu {

template<class T>
using ArrayInput = ::Data::ArrayInput<T, ArrayAccess<T>>;

}
