#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#include <data/Uniform.hpp>
#include <lattice-tools/Exception.hpp>
#include <transfer/Domain.hpp>
#include <transfer/Versions.hpp>

#include "Access.hpp"
#include "ComputeAPI.hpp"
#include "ExecutorAPI.hpp"
#include "Function.hpp"
#include "Placement.hpp"
#include "Traits.hpp"

namespace Compute {

enum class OpKind : uint8_t { Run, Copy };

/// Диапазон исполнения одной операции внутри шага (мкс от начала шага).
struct OpTiming {
    double startUs = 0.0;
    double endUs = 0.0;
    double durUs = 0.0;
    bool operator==(const OpTiming&) const = default;
};

/// Информация об одной операции в скомпилированном плане (для таблиц `functions` и тестов).
struct OpInfo {
    uint32_t id = 0;
    OpKind kind = OpKind::Run;
    std::string path;
    std::string stageName;
    std::string opKey;
    std::string deviceId;
    std::string backend;
    std::string variant;
    size_t part = 0;
    uint64_t every = 1;
    bool inPlaceEligible = false;
};

/// Информация о зависимости между операциями / ресурсами (для таблиц `edges` и тестов).
struct EdgeInfo {
    uint32_t fromOp = 0; // UINT32_MAX — вход из состояния до начала шага
    uint32_t toOp = 0;
    std::string resourceName;
    size_t part = 0;
    uint64_t bytes = 0;
    bool crossDomain = false;
};

/// Снимок слота данных скомпилированной программы (для таблицы `data`).
struct DataInfo {
    std::string name;
    std::string kind;
    std::string type;
    size_t part = 0;
    std::string access;
    uint64_t bytes = 0;
    std::string device;
    std::string resident;
    size_t buffers = 0;
    size_t inUse = 0;
    size_t maxBuffers = 0;
    uint64_t memBytes = 0;
    bool operator==(const DataInfo&) const = default;
};

/// Какие зарегистрированные устройства поддерживают стадию программы.
struct StageDeviceSupport {
    std::string name;
    std::vector<std::string> devices;
};

/// Информация о зарегистрированном устройстве `Runtime`.
struct DeviceInfo {
    std::string id;
    std::string backend;
    bool host = false;
    bool operator==(const DeviceInfo&) const = default;
};

/// Запись каталога реализаций `KernelRegistry`.
struct KernelInfo {
    std::string opKey;
    std::string backend;
    std::string variant;
    int64_t priority = 0;
    uint64_t requiredCaps = 0;
    bool operator==(const KernelInfo&) const = default;
};

/// Снимок зарегистрированной в `Runtime` скомпилированной программы (для таблиц и планировщика).
struct ProgramSnapshot {
    uint64_t id = 0;
    std::string name;
    size_t parts = 1;
    bool explicitPlacement = false;
    uint64_t stepCount = 0;
    double lastStepUs = 0.0;
    double hz = 0.0;
    uint64_t inPlaceReuses = 0;
    uint64_t cowFallbacks = 0;
    uint64_t crossDomainCopies = 0;
    std::vector<StageDeviceSupport> stages;
    std::vector<OpInfo> ops;
    std::vector<EdgeInfo> edges;
    std::vector<OpTiming> opTimings;
    uint64_t opTimingsStep = 0;
    std::vector<size_t> partRows;
    std::vector<DataInfo> data;
};

/// Опции компиляции `Flow`/`Function` в `Runtime`.
struct CompileOptions {
    std::string defaultDevice;
    std::string defaultVariant;
    std::unordered_map<std::string, std::string> deviceByOp;  // op name/path → device id
    std::unordered_map<std::string, std::string> variantByOp; // op name/path → variant
    bool allowInPlace = true;
};

class Runtime;

/// Скомпилированная `Function`: привязана к ресурсам, прогрета и готова к многократному вызову.
/// Не владеет буферами `Data::Table`, `Data::Uniform<T>` и пользовательских ресурсов.
class Compiled {
public:
    struct State;

    Compiled();
    ~Compiled();
    Compiled(Compiled&&) noexcept;
    Compiled& operator=(Compiled&&) noexcept;
    Compiled(const Compiled&) = delete;
    Compiled& operator=(const Compiled&) = delete;

    /// Синхронный запуск одного шага (автоматически пересобирается при смене топологии `Runtime` или правил
    /// размещения).
    void operator()();
    /// Запуск `steps` шагов подряд.
    void run(uint64_t steps);
    /// true, если состав устройств `Runtime` или применимые правила размещения изменились после компиляции.
    bool stale() const noexcept;
    /// Явная пересборка плана на текущих устройствах с сохранением счётчика шагов и статистики.
    void recompile();
    /// Освобождает внутренние ссылки на версии и кэш исполнителей до разрушения устройств/ресурсов.
    void close();

    const std::string& name() const noexcept;
    const std::vector<OpInfo>& ops() const noexcept;
    const std::vector<EdgeInfo>& edges() const noexcept;
    uint64_t inPlaceReuses() const noexcept;
    uint64_t cowFallbacks() const noexcept;
    uint64_t crossDomainCopies() const noexcept;
    uint64_t stepCount() const noexcept;
    void setResourceMaxBuffers(size_t slotIndex, size_t maxBuffers);

private:
    explicit Compiled(std::unique_ptr<State> state);
    std::unique_ptr<State> state_;
    friend class Runtime;
};

/// Однопоточный владелец зарегистрированных устройств, каталога реализаций `(opKey, backend, variant)`,
/// таблицы размещения, таблиц планов и реестра активных программ.
/// В приложении принадлежит потоку сервиса `Compute`.
class Runtime : public KernelRegistry {
public:
    Runtime() = default;
    ~Runtime() override;
    Runtime(const Runtime&) = delete;
    Runtime& operator=(const Runtime&) = delete;

    void addDevice(std::string id, std::unique_ptr<BackendExecutorAPI> executor);
    void removeDevice(std::string_view id);
    void clearDevices();
    bool hasDevice(std::string_view id) const noexcept;
    bool hasDomain(Transfer::DomainId id) const noexcept;
    BackendExecutorAPI* executorForDomain(Transfer::DomainId id) const noexcept;
    std::vector<std::string> deviceIds() const;
    std::vector<DeviceInfo> devices() const;
    std::vector<KernelInfo> kernels() const;
    BackendExecutorAPI& device(std::string_view id);
    BackendExecutorAPI& hostExecutor();
    void serveAll();
    uint64_t topologyRevision() const noexcept;

    PlacementTable& placement() noexcept { return placement_; }
    const PlacementTable& placement() const noexcept { return placement_; }
    PlanTables& planTables() noexcept { return planTables_; }
    const PlanTables& planTables() const noexcept { return planTables_; }

    std::vector<ProgramSnapshot> programs() const;
    size_t programCount() const noexcept;

    void setDetailedTimings(bool enabled) noexcept { detailedTimings_ = enabled; }
    bool detailedTimings() const noexcept { return detailedTimings_; }

    /// Доставляет последнюю опубликованную версию `Data::Uniform<T>` на host-исполнитель и возвращает значение.
    template<Data::WgslUniformCompatible T>
    T read(Data::Uniform<T>& uniform) {
        const auto latest = uniform.buffer().part(0).source().latest();
        if (!latest) return uniform.value();
        std::array<std::byte, sizeof(T)> raw{};
        if (auto* src = executorForDomain(latest->domain())) {
            src->wait();
            src->readBytes(latest->read(), raw);
        } else {
            auto& host = hostExecutor();
            auto& mem = host.memory();
            auto delivery = uniform.buffer().part(0).read(*latest, mem);
            while (delivery.completion().status() == Transfer::Completion::Status::Pending) {
                serveAll();
                mem.serve();
            }
            delivery.completion().requireReady();
            host.readBytes(delivery.read(), raw);
        }
        uniform.loadBytes(raw);
        uniform.markSynced();
        return uniform.value();
    }

    /// Единый каталог реализаций (используется и локально, и пакетами через `KernelRegistry`).
    void registerImpl(std::string opKey, ImplEntry entry) override;
    using KernelRegistry::registerImpl;

    template<class... Ts>
    struct FirstIsOptions : std::false_type {};
    template<class First, class... Rest>
    struct FirstIsOptions<First, Rest...> : std::is_same<std::remove_cvref_t<First>, CompileOptions> {};

    template<class... Resources>
        requires(!FirstIsOptions<Resources...>::value)
    Compiled compile(std::string name, const Function& fn, Resources&... resources) {
        return compileImpl(std::move(name), fn, CompileOptions{}, {ResourceTraits<Resources>::bind(resources)...});
    }

    template<class... Resources>
    Compiled compile(std::string name, const Function& fn, const CompileOptions& opts, Resources&... resources) {
        return compileImpl(std::move(name), fn, opts, {ResourceTraits<Resources>::bind(resources)...});
    }

    template<class Desc, class... Resources>
        requires(!FirstIsOptions<Resources...>::value)
    Compiled compile(std::string name, const Fn<Desc>& fn, Resources&... resources) {
        return compile(std::move(name), static_cast<Function>(fn), resources...);
    }

    template<class Desc, class... Resources>
    Compiled compile(std::string name, const Fn<Desc>& fn, const CompileOptions& opts, Resources&... resources) {
        return compile(std::move(name), static_cast<Function>(fn), opts, resources...);
    }

    template<class... Resources>
        requires(!FirstIsOptions<Resources...>::value)
    Compiled compile(std::string name, const Flow& flow, Resources&... resources) {
        return compile(std::move(name), static_cast<Function>(flow), resources...);
    }

    template<class... Resources>
    Compiled compile(std::string name, const Flow& flow, const CompileOptions& opts, Resources&... resources) {
        return compile(std::move(name), static_cast<Function>(flow), opts, resources...);
    }

    Compiled compile(std::string name, const Function& fn, std::vector<BoundResource> resources,
                     const CompileOptions& opts = {}) {
        return compileImpl(std::move(name), fn, opts, std::move(resources));
    }

    std::vector<ImplEntry> implementationsFor(const Function& fn) const;

private:
    struct DeviceEntry {
        std::string id;
        std::unique_ptr<BackendExecutorAPI> executor;
    };

    const std::string& hostDeviceId() const;

    Compiled compileImpl(std::string name, const Function& fn, const CompileOptions& opts,
                         std::vector<BoundResource> resources);
    void rebuildState(Compiled::State& state);
    void publishProgramSnapshot(ProgramSnapshot snapshot);
    void recordStepMetrics(uint64_t programId, uint64_t stepCount, double stepUs, std::span<const OpTiming> opTimings,
                           std::vector<size_t> partRows, std::vector<DataInfo> data, uint64_t inPlaceReuses,
                           uint64_t cowFallbacks, uint64_t crossDomainCopies);
    void updateProgramData(uint64_t programId, std::vector<DataInfo> data);
    void unregisterProgram(uint64_t programId);
    std::string deviceIdForDomain(Transfer::DomainId id) const;
    void syncPlanTables();

    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
    std::vector<DeviceEntry> devices_;
    std::unordered_map<std::string, std::vector<ImplEntry>> catalog_;
    uint64_t topologyRevision_ = 1;

    // Начинает пустым, чтобы автономные вызовы compile() без правил выбирали лучшую реализацию.
    PlacementTable placement_{{}, {}};
    PlanTables planTables_;
    std::map<uint64_t, ProgramSnapshot> programs_;
    uint64_t nextProgramId_ = 1;
    bool detailedTimings_ = false;
    friend class Compiled;
};

} // namespace Compute
