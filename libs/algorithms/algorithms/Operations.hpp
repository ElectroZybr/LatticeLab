#pragma once

#include <functional>
#include <data/ArrayView.hpp>
#include <parallel/Access.hpp>
#include "Blocks.hpp"

namespace Algorithms {

/// Operations as descriptions: the exact input version, the declared output and the
/// operator. An executor decides where and on how many threads they run; the result is a
/// new version of the output resource. Input and output are arrays of T (Data::Array).

enum class ScanKind { Inclusive, Exclusive };

/// Prefix of the input into an output array of the same size.
template<class T, class Op = std::plus<>>
struct Scan {
    Parallel::Dependency input;
    Parallel::Access output;
    ScanKind kind;
    T identity;
    Op op;
    Blocks blocks;
};

/// The whole input combined into a one-element output array.
template<class T, class Op = std::plus<>>
struct Reduce {
    Parallel::Dependency input;
    Parallel::Access output;
    T identity;
    Op op;
    Blocks blocks;
};

namespace Detail {
template<class T>
uint64_t elements(const Transfer::Snapshot& input) {
    return Data::ArrayView<T>::count(input.layout().bytes, input.layout().schema); // rejects another type
}
}

template<class T, class Op = std::plus<>>
Scan<T, Op> scan(const Transfer::Snapshot& input, Transfer::DatasetId output, ScanKind kind = ScanKind::Exclusive,
                 T identity = T{}, Op op = {}, Blocks blocks = {}) {
    const auto region = Parallel::Region::whole(Detail::elements<T>(input));
    return {{input, region}, Parallel::Access::write(output, Data::ArrayView<T>::schema(), region), kind, identity, op,
            blocks};
}

template<class T, class Op = std::plus<>>
Reduce<T, Op> reduce(const Transfer::Snapshot& input, Transfer::DatasetId output, T identity = T{}, Op op = {},
                     Blocks blocks = {}) {
    return {{input, Parallel::Region::whole(Detail::elements<T>(input))},
            Parallel::Access::write(output, Data::ArrayView<T>::schema(), Parallel::Region::whole(1)),
            identity,
            op,
            blocks};
}
}
