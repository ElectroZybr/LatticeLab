#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include <data/Schema.hpp>
#include <transfer/Domain.hpp>
#include <transfer/Snapshot.hpp>
#include <transfer/Versions.hpp>

#include "Access.hpp"

namespace Compute {

struct ImplEntry;

/// Входной аргумент для `BackendExecutorAPI::execute`.
struct ExecArg {
    ArgDesc desc;
    Transfer::Versions* versions = nullptr;
    Data::PartMeta meta{};
    uint64_t uniformBytes = 0;
    void* userObj = nullptr;
    // Заполняется исполнителем при подготовке запуска:
    const Transfer::ReadLease* readLease = nullptr;
    Transfer::WriteLease* writeLease = nullptr;
};

/// Открытый интерфейс исполнителя одного устройства (CPU, WGPU, CUDA, HIP, удалённая нода).
class BackendExecutorAPI {
public:
    virtual ~BackendExecutorAPI() = default;

    virtual std::string_view backend() const noexcept = 0;
    virtual Transfer::DomainAPI& memory() noexcept = 0;
    virtual bool isHost() const noexcept { return false; }
    virtual uint64_t capsMask() const noexcept { return 0; }
    virtual void serve() { memory().serve(); }
    virtual void wait() {}
    virtual void writeBytes(Transfer::WriteLease& dst, std::span<const std::byte> src) = 0;
    virtual void readBytes(const Transfer::ReadLease& src, std::span<std::byte> dst) = 0;
    /// Прогрев шейдеров / пайплайнов во время `rt.compile(...)`.
    virtual void warmup(const ImplEntry&, std::string_view /*opPath*/) {}
    /// Исполнение одной операции над частью `part`. Возвращает `Completion` готовности выходов.
    virtual Transfer::Completion execute(const ImplEntry& impl, std::string_view opPath, size_t part,
                                         Data::PartMeta meta, std::span<const ExecArg> args) = 0;
};

} // namespace Compute
