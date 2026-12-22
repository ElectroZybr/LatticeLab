#pragma once

#include <data-cpu/Cpu.hpp>
#include <data/Table.hpp>
#include <parallel/PartIo.hpp>
#include <tasks/Team.hpp>

namespace Parallel::Cpu {

/// Поля части в памяти CPU: колонки — `span`.
struct Views {
    template<class Tag>
    static auto read(const Transfer::ReadLease& lease, size_t rows) {
        return Data::Cpu::read<Tag>(lease, rows);
    }
    template<class Tag>
    static auto write(Transfer::WriteLease& lease, size_t rows) {
        return Data::Cpu::write<Tag>(lease, rows);
    }
};
using PartIo = Parallel::PartIo<Views>;

/// Ядро стадии на CPU: строки [begin, end) одной части; пул делит их между потоками.
struct KernelAPI {
    virtual ~KernelAPI() = default;
    virtual void run(const PartIo& io, size_t begin, size_t end) = 0;
};

/// Ядро над всеми строками части: доля пула делит их на куски и считает одновременно.
inline void run(const Tasks::Team& team, KernelAPI& kernel, const PartIo& io) {
    team.forRows(io.rows(), [&](size_t begin, size_t end) { kernel.run(io, begin, end); });
}

}
