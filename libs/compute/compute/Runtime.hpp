#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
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
#include "ExecutorAPI.hpp"
#include "Function.hpp"
#include "Traits.hpp"

namespace Compute {

/// Информация об одной операции в скомпилированном плане (для таблиц `ops` и тестов).
struct OpInfo {
    uint32_t id = 0;
    std::string path;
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
    bool crossDomain = false;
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

    /// Синхронный запуск одного шага (автоматически пересобирается при смене топологии `Runtime`).
    void operator()();
    /// Запуск `steps` шагов подряд.
    void run(uint64_t steps);
    /// true, если состав устройств `Runtime` изменился после последней компиляции.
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

private:
    explicit Compiled(std::unique_ptr<State> state);
    std::unique_ptr<State> state_;
    friend class Runtime;
};

/// Единый владелец зарегистрированных устройств, каталога реализаций `(opKey, backend, variant)`
/// и скомпилированных программ.
class Runtime {
public:
    Runtime() = default;
    ~Runtime();
    Runtime(const Runtime&) = delete;
    Runtime& operator=(const Runtime&) = delete;

    void addDevice(std::string id, std::unique_ptr<BackendExecutorAPI> executor);
    void removeDevice(std::string_view id);
    bool hasDevice(std::string_view id) const noexcept;
    bool hasDomain(Transfer::DomainId id) const noexcept;
    std::vector<std::string> deviceIds() const;
    BackendExecutorAPI& device(std::string_view id);
    BackendExecutorAPI& hostExecutor();
    Transfer::DomainAPI& hostDomain();
    void serveAll();
    uint64_t topologyRevision() const noexcept { return topologyRevision_; }

    /// Доставляет последнюю опубликованную версию `Data::Uniform<T>` на host-исполнитель и возвращает значение.
    template<Data::WgslUniformCompatible T>
    T read(Data::Uniform<T>& uniform) {
        auto& host = hostExecutor();
        auto& mem = host.memory();
        const auto latest = uniform.buffer().part(0).source().latest();
        if (!latest) return uniform.value();
        auto delivery = uniform.buffer().part(0).read(*latest, mem);
        while (delivery.completion().status() == Transfer::Completion::Status::Pending) {
            serveAll();
            mem.serve();
        }
        delivery.completion().requireReady();
        std::array<std::byte, sizeof(T)> raw{};
        host.readBytes(delivery.read(), raw);
        uniform.loadBytes(raw);
        uniform.markSynced();
        return uniform.value();
    }

    /// Единый каталог реализаций (используется и сторонними плагинами, и удалёнными воркерами).
    void registerImpl(std::string opKey, ImplEntry entry);

    template<class Desc, class FnPtr, class... Opts>
        requires(std::is_pointer_v<FnPtr> && std::is_function_v<std::remove_pointer_t<FnPtr>>)
    void registerImpl(std::string variant, FnPtr func, Opts&&... opts) {
        using Pass = typename KernelTraits<FnPtr>::PassType;
        ImplEntry entry = BackendImplFactory<Pass>::make(std::move(variant), func, std::forward<Opts>(opts)...);
        const auto expected = SignatureTraits<typename Desc::Signature>::args();
        if (entry.args != expected)
            throw Lattice::Exception<Runtime>("registerImpl<{}>('{}'): signature mismatch", Lattice::typeName<Desc>(),
                                              entry.variant);
        registerImpl(std::string(Lattice::typeKey<Desc>()), std::move(entry));
    }

    template<class Desc, class FnSig, class... Opts>
        requires std::is_function_v<FnSig>
    void registerImpl(std::string variant, std::type_identity_t<FnSig>* func, Opts&&... opts) {
        registerImpl<Desc, FnSig*>(std::move(variant), func, std::forward<Opts>(opts)...);
    }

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

    std::vector<ImplEntry> implementationsFor(const Function& fn) const;

private:
    struct DeviceEntry {
        std::string id;
        std::unique_ptr<BackendExecutorAPI> executor;
    };

    Compiled compileImpl(std::string name, const Function& fn, const CompileOptions& opts,
                         std::vector<BoundResource> resources);
    void rebuildState(Compiled::State& state);

    std::shared_ptr<std::atomic<bool>> alive_ = std::make_shared<std::atomic<bool>>(true);
    std::vector<DeviceEntry> devices_;
    std::unordered_map<std::string, std::vector<ImplEntry>> catalog_;
    uint64_t topologyRevision_ = 1;
    friend class Compiled;
};

} // namespace Compute
