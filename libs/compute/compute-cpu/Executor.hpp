#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>

#include <compute/ExecutorAPI.hpp>
#include <compute/Runtime.hpp>
#include <machine/CpuDevice.hpp>
#include <tasks/Team.hpp>

#include "Pass.hpp"

namespace Compute {

/// Реализация исполнителя для CPU (`Machine::CpuDevice` + `Tasks::Team`).
class CpuExecutor final : public BackendExecutorAPI {
public:
    CpuExecutor(Machine::CpuDevice& device, Tasks::Team team);

    std::string_view backend() const noexcept override { return CpuBackend::name; }
    Transfer::DomainAPI& memory() noexcept override { return device_.memory(); }
    bool isHost() const noexcept override { return true; }
    uint64_t capsMask() const noexcept override { return static_cast<uint64_t>(caps_); }
    std::span<const std::byte> mapRead(const Transfer::ReadLease& src) const override;
    std::span<std::byte> mapWrite(Transfer::WriteLease& dst) const override;
    void writeBytes(Transfer::WriteLease& dst, std::span<const std::byte> src) override;
    void readBytes(const Transfer::ReadLease& src, std::span<std::byte> dst) override;
    Transfer::Completion reduceBuffer(ReduceOp op, const Transfer::ReadLease& src, Transfer::WriteLease& dst,
                                      uint64_t dataBytes) override;
    Transfer::Completion execute(const ImplEntry& impl, std::string_view opPath, size_t part, Data::PartMeta meta,
                                 std::span<const ExecArg> args) override;

    Tasks::Team& team() noexcept { return team_; }
    CpuCaps caps() const noexcept { return caps_; }

private:
    Machine::CpuDevice& device_;
    Tasks::Team team_;
    CpuCaps caps_;
};

namespace Cpu {

inline std::unique_ptr<BackendExecutorAPI> makeExecutor(Machine::CpuDevice& device, Tasks::Team team) {
    return std::make_unique<CpuExecutor>(device, team);
}

inline void addDevice(Runtime& rt, std::string id, Machine::CpuDevice& device, Tasks::Team team) {
    rt.addDevice(std::move(id), makeExecutor(device, team));
}

inline void addDevice(Runtime& rt, std::string id, Machine::CpuDevice& device) {
    addDevice(rt, std::move(id), device, Tasks::Team{device.pool()});
}

} // namespace Cpu

} // namespace Compute
