#pragma once

#include <array>
#include <algorithms/Operations.hpp>
#include <data/Array.hpp>
#include <parallelcpu/Execute.hpp>
#include "Algorithms.hpp"

namespace Algorithms::Cpu {

/// Executes a description into its output Source, in the owner context of that Source:
/// WaitingInputs while the input producer is pending, Backpressure without a free output
/// buffer, otherwise the published output version (an input of the next operation).
template<class T, class Op>
Parallel::Cpu::Result tryExecute(Tasks::Pool& pool, size_t workers, Transfer::Source& output,
                                 const Algorithms::Scan<T, Op>& scan) {
    const std::array inputs{scan.input};
    return Parallel::Cpu::tryExecute(
        pool, workers, output, scan.output, inputs,
        [&](std::span<const Transfer::ReadLease> reads, Transfer::WriteLease& write) {
            struct Kernel {
                const Algorithms::Scan<T, Op>& scan;
                std::span<const T> in;
                std::span<T> out;
                void run(Tasks::Pool& pool, size_t workers) const {
                    if (scan.kind == ScanKind::Inclusive)
                        inclusiveScan(pool, workers, in, out, scan.identity, scan.op, scan.blocks);
                    else
                        exclusiveScan(pool, workers, in, out, scan.identity, scan.op, scan.blocks);
                }
            };
            Kernel kernel{scan, Data::Cpu::ArrayAccess<T>::read(reads[0]).values(),
                          Data::Cpu::ArrayAccess<T>::write(write).values()};
            if (kernel.out.size() != kernel.in.size())
                throw Error("scan of {} elements into {}", kernel.in.size(), kernel.out.size());
            return kernel;
        });
}

template<class T, class Op>
Parallel::Cpu::Result tryExecute(Tasks::Pool& pool, size_t workers, Transfer::Source& output,
                                 const Algorithms::Reduce<T, Op>& reduce) {
    const std::array inputs{reduce.input};
    return Parallel::Cpu::tryExecute(pool, workers, output, reduce.output, inputs,
                                     [&](std::span<const Transfer::ReadLease> reads, Transfer::WriteLease& write) {
                                         struct Kernel {
                                             const Algorithms::Reduce<T, Op>& reduce;
                                             std::span<const T> in;
                                             std::span<T> out;
                                             void run(Tasks::Pool& pool, size_t workers) const {
                                                 out[0] = Cpu::reduce(pool, workers, in, reduce.identity, reduce.op,
                                                                      reduce.blocks);
                                             }
                                         };
                                         Kernel kernel{reduce, Data::Cpu::ArrayAccess<T>::read(reads[0]).values(),
                                                       Data::Cpu::ArrayAccess<T>::write(write).values()};
                                         if (kernel.out.size() != 1)
                                             throw Error("a reduction writes one element, not {}", kernel.out.size());
                                         return kernel;
                                     });
}
}
