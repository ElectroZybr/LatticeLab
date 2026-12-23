#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include <data/Schema.hpp>
#include <transfer/Domain.hpp>
#include <transfer/Snapshot.hpp>
#include <transfer/Versions.hpp>

#include "Access.hpp"

namespace Compute {

struct ImplEntry;

/// Одна часть для аргументов `All<T>`.
struct PartBinding {
    const Transfer::ReadLease* readLease = nullptr;
    Data::PartMeta meta{};
};

/// Одно направленное ребро обмена для аргументов `Outgoing<T>` / `Incoming<T>`.
struct EdgeBinding {
    uint32_t edgeId = 0;
    uint32_t from = 0;
    uint32_t to = 0;
    uint32_t tag = 0;
    uint64_t* actualBytes = nullptr;
    const Transfer::ReadLease* readLease = nullptr;
    Transfer::WriteLease* writeLease = nullptr;
};

/// Входной аргумент для `BackendExecutorAPI::execute`.
struct ExecArg {
    ArgDesc desc;
    Transfer::Versions* versions = nullptr;
    size_t resourcePart = 0;
    Data::PartMeta meta{};
    Data::PartMeta* outMeta = nullptr; // обратная запись обновлённого `PartMeta` после ядра
    bool writeTableHeader = false;
    Data::FieldSchema::Header tableHeader{};
    uint64_t uniformBytes = 0;
    uint64_t dataBytes = 0;
    ReduceOp initReduce = ReduceOp::None;
    void* userObj = nullptr;
    // Заполняется исполнителем при подготовке запуска:
    const Transfer::ReadLease* readLease = nullptr;
    Transfer::WriteLease* writeLease = nullptr;
    std::span<const PartBinding> allParts;
    std::span<const EdgeBinding> edgeBindings;
};

/// Диапазон исполнения одной операции на аппаратном таймере бэкенда (от начала пачки, мкс).
struct OpTimingSpan {
    uint32_t opId = 0;
    double startUs = 0.0;
    double endUs = 0.0;
    double durUs = 0.0;
};

/// Открытый интерфейс исполнителя одного устройства (CPU, WGPU, CUDA, HIP, удалённая нода).
class BackendExecutorAPI {
public:
    virtual ~BackendExecutorAPI() = default;

    virtual std::string_view backend() const noexcept = 0;
    virtual Transfer::DomainAPI& memory() noexcept = 0;
    virtual bool isHost() const noexcept { return false; }
    virtual uint64_t capsMask() const noexcept { return 0; }
    virtual void serve() {}
    virtual void wait() {}
    virtual bool supportsHardwareTimings() const noexcept { return false; }
    virtual void beginTimingBatch() {}
    virtual void setNextOpTiming(uint32_t /*opId*/, bool /*enabled*/) {}
    virtual std::vector<OpTimingSpan> readTimingBatch() { return {}; }
    virtual std::span<const std::byte> mapRead(const Transfer::ReadLease&) const { return {}; }
    virtual std::span<std::byte> mapWrite(Transfer::WriteLease&) const { return {}; }
    virtual void writeBytes(Transfer::WriteLease& dst, std::span<const std::byte> src) = 0;
    virtual void readBytes(const Transfer::ReadLease& src, std::span<std::byte> dst) = 0;
    /// Поэлементная редукция `dst[i] = op(dst[i], src[i])` на `dataBytes` байтах (кросс-устройственное сведение).
    virtual Transfer::Completion reduceBuffer(ReduceOp op, const Transfer::ReadLease& src, Transfer::WriteLease& dst,
                                              uint64_t dataBytes) = 0;
    /// Прогрев шейдеров / пайплайнов во время `rt.compile(...)`.
    virtual void warmup(const ImplEntry&, std::string_view /*opPath*/) {}
    /// Исполнение одной операции над частью `part`. Возвращает `Completion` готовности выходов.
    virtual Transfer::Completion execute(const ImplEntry& impl, std::string_view opPath, size_t part,
                                         Data::PartMeta meta, std::span<const ExecArg> args) = 0;
};

} // namespace Compute
