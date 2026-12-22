#include "Executor.hpp"

#include <algorithm>
#include <cstring>
#include <vector>

#include <lattice-tools/Exception.hpp>
#include <transfer-cpu/Storage.hpp>

namespace Compute {
namespace {
using Error = Lattice::Exception<CpuExecutor>;
} // namespace

CpuExecutor::CpuExecutor(Machine::CpuDevice& device, Tasks::Team team)
    : device_(device), team_(team), caps_(Platform::supportedCaps()) {}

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

Transfer::Completion CpuExecutor::execute(const ImplEntry& impl, std::string_view /*opPath*/, size_t part,
                                          Data::PartMeta meta, std::span<const ExecArg> args) {
    const auto* payload = static_cast<const Detail::CpuPayload*>(impl.backendPayload.get());
    if (!payload || !payload->invoker) throw Error("CPU implementation '{}' has no invoker", impl.variant);

    std::vector<CpuArgBinding> bindings(args.size());
    std::vector<void*> userObjs(args.size());
    for (size_t i = 0; i < args.size(); ++i) {
        const auto& a = args[i];
        userObjs[i] = a.userObj;
        std::span<std::byte> raw;
        if (a.writeLease && a.readLease) {
            // CoW-откат для ReadWrite на CPU: копируем исходную версию в новый буфер до ядра.
            const auto src = Transfer::Cpu::map(*a.readLease);
            raw = Transfer::Cpu::map(*a.writeLease);
            std::memcpy(raw.data(), src.data(), std::min(src.size(), raw.size()));
        } else if (a.writeLease) {
            raw = Transfer::Cpu::map(*a.writeLease);
        } else if (a.readLease) {
            const auto ro = Transfer::Cpu::map(*a.readLease);
            raw = {const_cast<std::byte*>(ro.data()), ro.size()};
        }
        bindings[i] = {.data = raw.data(), .bytes = raw.size(), .meta = a.meta};
    }

    if (payload->mode == CpuExecMode::Part || meta.owned == 0) {
        CpuPass pass{part, 0, meta.owned, meta, &team_};
        payload->invoker(payload->rawFn, pass, bindings.data(), userObjs.data());
        return {};
    }

    team_.forRows(meta.owned, [&](size_t begin, size_t end) {
        CpuPass pass{part, begin, end, meta, &team_};
        payload->invoker(payload->rawFn, pass, bindings.data(), userObjs.data());
    });
    return {};
}

} // namespace Compute
