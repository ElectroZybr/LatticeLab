#pragma once

#include <cstdint>
#include <tuple>

#include <compute/Access.hpp>
#include <data-wgpu/Field.hpp>
#include <data-wgpu/Halo.hpp>
#include <lattice-tools/Exception.hpp>

#include "Pass.hpp"

namespace Compute::Wgpu {

namespace Detail {
template<class Tuple>
struct AllColumns4Bytes : std::false_type {};
template<class... Cols>
struct AllColumns4Bytes<std::tuple<Cols...>> : std::bool_constant<((sizeof(typename Cols::type) == 4) && ...)> {};
} // namespace Detail

/// Доменно-независимая упаковка строк поля `Tag` на GPU (`GatherRows.wgsl`).
template<class Tag>
void packField(WgpuPass& pass, const Data::Wgpu::Field<Tag>& src, const Data::Wgpu::SendLists& lists,
               Write<Outgoing<Data::Wgpu::FieldPacket<Tag>>> outbox) {
    static_assert(Detail::AllColumns4Bytes<typename Data::Field<std::remove_const_t<Tag>>::Columns>::value,
                  "WGPU GatherRows requires every field column element to be exactly 4 bytes");
    if (lists.edges() != outbox.size())
        throw Lattice::Exception<Data::SendLists>("SendLists edge count {} does not match Outgoing edge count {}",
                                                  lists.edges(), outbox.size());
    struct GatherInfo { uint32_t rows, colWords, srcCapacity, indicesOffset; };
    for (size_t e = 0; e < outbox.size(); ++e) {
        const uint32_t count = lists.count(e);
        outbox[e].setRows(count);
        if (count == 0) {
            pass.clearBuffer(outbox[e].buffer(), 0, sizeof(Data::FieldPacketHeader));
            continue;
        }
        pass.dispatch(Data::Wgpu::kGatherRowsShader, count, src.buffer(), lists.buffer(), outbox[e].buffer(),
                      GatherInfo{count, Data::FieldPacket<Tag>::ColWords, uint32_t(src.capacity()), lists.offset(e)});
    }
}

/// Доменно-независимая распаковка входящих пакетов на GPU в хвост `[owned .. total)` (`AppendRows.wgsl`).
template<class Tag>
void unpackField(WgpuPass& pass, const Incoming<Data::Wgpu::FieldPacket<Tag>>& inbox, Data::Wgpu::Field<Tag>& dst) {
    static_assert(Detail::AllColumns4Bytes<typename Data::Field<std::remove_const_t<Tag>>::Columns>::value,
                  "WGPU AppendRows requires every field column element to be exactly 4 bytes");
    struct AppendInfo { uint32_t rows, colWords, dstCapacity, writeAt; };
    size_t writeAt = dst.ownedRows();
    for (size_t e = 0; e < inbox.size(); ++e) {
        const uint32_t count = uint32_t(inbox[e].rows());
        if (count == 0) continue;
        pass.dispatch(Data::Wgpu::kAppendRowsShader, count, inbox[e].buffer(), dst.buffer(),
                      AppendInfo{count, Data::FieldPacket<Tag>::ColWords, uint32_t(dst.capacity()), uint32_t(writeAt)});
        writeAt += count;
    }
    dst.setTotalRows(writeAt);
}

} // namespace Compute::Wgpu
