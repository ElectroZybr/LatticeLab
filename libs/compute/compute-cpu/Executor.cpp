#include "Executor.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <vector>

#include <lattice-tools/Exception.hpp>
#include <transfer-cpu/Storage.hpp>

namespace Compute {
namespace {
using Error = Lattice::Exception<CpuExecutor>;
constexpr size_t kInlineArgs = 16;
constexpr size_t kInlineParts = 32;

void initReduceBuffer(ReduceOp op, std::span<std::byte> raw, uint64_t dataBytes) {
    if (op == ReduceOp::Sum) {
        std::memset(raw.data(), 0, std::min(raw.size(), size_t(dataBytes)));
        return;
    }
    const size_t n = std::min(raw.size(), size_t(dataBytes)) / sizeof(float);
    auto* dst = reinterpret_cast<float*>(raw.data());
    const float fill =
        op == ReduceOp::Min ? std::numeric_limits<float>::infinity() : -std::numeric_limits<float>::infinity();
    std::fill_n(dst, n, fill);
}

void writeFieldHeaders(std::span<const ExecArg> args) {
    for (const auto& a : args) {
        if (!a.writeLease || !a.writeTableHeader) continue;
        auto raw = Transfer::Cpu::map(*a.writeLease);
        if (raw.size() < a.dataBytes + sizeof(Data::FieldSchema::Header)) continue;
        Data::FieldSchema::Header hdr = a.tableHeader;
        hdr.rows = a.outMeta ? a.outMeta->total : a.meta.total;
        std::memcpy(raw.data() + a.dataBytes, &hdr, sizeof(hdr));
    }
}

} // namespace

CpuExecutor::CpuExecutor(Machine::CpuDevice& device, Tasks::Team team)
    : device_(device), team_(team), caps_(Platform::supportedCaps()) {}

std::span<const std::byte> CpuExecutor::mapRead(const Transfer::ReadLease& src) const {
    return Transfer::Cpu::map(src);
}

std::span<std::byte> CpuExecutor::mapWrite(Transfer::WriteLease& dst) const { return Transfer::Cpu::map(dst); }

void CpuExecutor::writeBytes(Transfer::WriteLease& dst, std::span<const std::byte> src) {
    auto out = Transfer::Cpu::map(dst);
    std::memset(out.data(), 0, out.size());
    const size_t n = std::min(out.size(), src.size());
    if (n > 0) std::memcpy(out.data(), src.data(), n);
}

void CpuExecutor::readBytes(const Transfer::ReadLease& src, std::span<std::byte> dst) {
    const auto in = Transfer::Cpu::map(src);
    const size_t n = std::min(in.size(), dst.size());
    if (n > 0) std::memcpy(dst.data(), in.data(), n);
}

Transfer::Completion CpuExecutor::reduceBuffer(ReduceOp op, const Transfer::ReadLease& src, Transfer::WriteLease& dst,
                                               uint64_t dataBytes) {
    const auto inBytes = Transfer::Cpu::map(src);
    auto outBytes = Transfer::Cpu::map(dst);
    const size_t bytes = std::min({inBytes.size(), outBytes.size(), size_t(dataBytes)});
    const size_t count = bytes / sizeof(float);
    const auto* in = reinterpret_cast<const float*>(inBytes.data());
    auto* out = reinterpret_cast<float*>(outBytes.data());

    const auto apply = [op, in, out](size_t begin, size_t end) {
        if (op == ReduceOp::Sum) {
            for (size_t i = begin; i < end; ++i) out[i] += in[i];
        } else if (op == ReduceOp::Min) {
            for (size_t i = begin; i < end; ++i) out[i] = std::min(out[i], in[i]);
        } else if (op == ReduceOp::Max) {
            for (size_t i = begin; i < end; ++i) out[i] = std::max(out[i], in[i]);
        }
    };
    if (count < 4096)
        apply(0, count);
    else
        team_.forRows(count, apply);
    return {};
}

Transfer::Completion CpuExecutor::execute(const ImplEntry& impl, std::string_view /*opPath*/, size_t part,
                                          Data::PartMeta meta, std::span<const ExecArg> args) {
    const auto* payload = static_cast<const Detail::CpuPayload*>(impl.backendPayload.get());
    if (!payload || !payload->invoker) throw Error("CPU implementation '{}' has no invoker", impl.variant);

    CpuExecMode effectiveMode = payload->mode;
    if (effectiveMode == CpuExecMode::Rows) {
        for (const auto& a : args) {
            if (a.desc.access != AccessMode::Read && a.uniformBytes > 0) {
                effectiveMode = CpuExecMode::Part;
                break;
            }
        }
    }

    std::array<CpuArgBinding, kInlineArgs> inlineBindings{};
    std::array<void*, kInlineArgs> inlineUserObjs{};
    std::vector<CpuArgBinding> heapBindings;
    std::vector<void*> heapUserObjs;
    CpuArgBinding* bindings = inlineBindings.data();
    void** userObjs = inlineUserObjs.data();
    if (args.size() > kInlineArgs) {
        heapBindings.resize(args.size());
        heapUserObjs.resize(args.size());
        bindings = heapBindings.data();
        userObjs = heapUserObjs.data();
    }

    size_t totalAllParts = 0;
    size_t totalEdges = 0;
    for (const auto& a : args) {
        totalAllParts += a.allParts.size();
        totalEdges += a.edgeBindings.size();
    }
    std::array<CpuPartBinding, kInlineParts> inlineParts{};
    std::vector<CpuPartBinding> heapParts;
    CpuPartBinding* partBindings = inlineParts.data();
    if (totalAllParts > kInlineParts) {
        heapParts.resize(totalAllParts);
        partBindings = heapParts.data();
    }
    std::array<CpuEdgeBinding, kInlineParts> inlineEdges{};
    std::vector<CpuEdgeBinding> heapEdges;
    CpuEdgeBinding* edgeBindings = inlineEdges.data();
    if (totalEdges > kInlineParts) {
        heapEdges.resize(totalEdges);
        edgeBindings = heapEdges.data();
    }
    size_t partCursor = 0;
    size_t edgeCursor = 0;

    for (size_t i = 0; i < args.size(); ++i) {
        const auto& a = args[i];
        userObjs[i] = a.userObj;
        if (a.desc.scope == Scope::Outgoing || a.desc.scope == Scope::Incoming) {
            const size_t offset = edgeCursor;
            for (const auto& eb : a.edgeBindings) {
                std::span<std::byte> raw;
                if (eb.writeLease) {
                    raw = Transfer::Cpu::map(*eb.writeLease);
                } else if (eb.readLease) {
                    const auto ro = Transfer::Cpu::map(*eb.readLease);
                    raw = {const_cast<std::byte*>(ro.data()), ro.size()};
                }
                edgeBindings[edgeCursor++] = {.edgeId = eb.edgeId,
                                              .from = eb.from,
                                              .to = eb.to,
                                              .tag = eb.tag,
                                              .data = raw.data(),
                                              .bytes = raw.size(),
                                              .actualBytes = eb.actualBytes};
            }
            bindings[i] = {.resourcePart = a.resourcePart,
                           .edgeBindings = {edgeBindings + offset, a.edgeBindings.size()}};
            continue;
        }
        if (!a.allParts.empty()) {
            const size_t offset = partCursor;
            for (size_t p = 0; p < a.allParts.size(); ++p) {
                const auto& pb = a.allParts[p];
                const auto ro = Transfer::Cpu::map(*pb.readLease);
                partBindings[partCursor++] = {
                    .data = const_cast<std::byte*>(ro.data()), .bytes = ro.size(), .meta = pb.meta};
            }
            bindings[i] = {.resourcePart = a.resourcePart, .allParts = {partBindings + offset, a.allParts.size()}};
            continue;
        }
        std::span<std::byte> raw;
        if (a.writeLease && a.readLease) {
            const auto src = Transfer::Cpu::map(*a.readLease);
            raw = Transfer::Cpu::map(*a.writeLease);
            std::memcpy(raw.data(), src.data(), std::min(src.size(), raw.size()));
        } else if (a.writeLease) {
            raw = Transfer::Cpu::map(*a.writeLease);
            if (a.initReduce != ReduceOp::None) initReduceBuffer(a.initReduce, raw, a.dataBytes);
        } else if (a.readLease) {
            const auto ro = Transfer::Cpu::map(*a.readLease);
            raw = {const_cast<std::byte*>(ro.data()), ro.size()};
        }
        // В построчном режиме мутация `PartMeta` запрещена (иначе data race между потоками `team_`).
        bindings[i] = {.data = raw.data(),
                       .bytes = raw.size(),
                       .resourcePart = a.resourcePart,
                       .meta = a.meta,
                       .outMeta = effectiveMode == CpuExecMode::Part ? a.outMeta : nullptr};
    }

    if (effectiveMode == CpuExecMode::Part) {
        CpuPass pass{part, 0, meta.owned, meta, &team_};
        payload->invoker(payload->rawFn, pass, bindings, userObjs);
    } else if (meta.owned > 0) {
        team_.forRows(meta.owned, [&](size_t begin, size_t end) {
            CpuPass pass{part, begin, end, meta, &team_};
            payload->invoker(payload->rawFn, pass, bindings, userObjs);
        });
    }
    writeFieldHeaders(args);
    return {};
}

} // namespace Compute
