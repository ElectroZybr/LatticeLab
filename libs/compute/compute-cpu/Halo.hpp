#pragma once

#include <compute/Access.hpp>
#include <data-cpu/Field.hpp>
#include <data-cpu/Halo.hpp>
#include <lattice-tools/Exception.hpp>

#include "Pass.hpp"

namespace Compute::Cpu {

/// Доменно-независимая упаковка строк поля `Tag` по `Data::SendLists` в исходящие рёбра `Outgoing`.
template<class Tag>
void packField(CpuPass&, const Data::Cpu::Field<Tag>& src, const Data::Cpu::SendLists& lists,
               Write<Outgoing<Data::Cpu::FieldPacket<Tag>>> outbox) {
    if (lists.edges() != outbox.size())
        throw Lattice::Exception<Data::SendLists>("SendLists edge count {} does not match Outgoing edge count {}",
                                                  lists.edges(), outbox.size());
    for (size_t e = 0; e < outbox.size(); ++e) { Data::Cpu::gatherRows(src, lists.indices(e), outbox[e]); }
}

/// Доменно-независимая распаковка входящих пакетов `Incoming` в хвост `[owned .. total)` поля `Tag`.
template<class Tag>
void unpackField(CpuPass&, const Incoming<Data::Cpu::FieldPacket<Tag>>& inbox, Data::Cpu::Field<Tag>& dst) {
    size_t writeAt = dst.ownedRows();
    for (size_t e = 0; e < inbox.size(); ++e) {
        Data::Cpu::appendRows(inbox[e], dst, writeAt);
        writeAt += inbox[e].rows();
    }
    dst.setTotalRows(writeAt);
}

} // namespace Compute::Cpu
