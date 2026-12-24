#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#include <data/Publication.hpp>
#include <lattice-tools/Exception.hpp>
#include <lattice-tools/TypeName.hpp>

#include "Access.hpp"
#include "Traits.hpp"

namespace Compute {

class Runtime;

/// Невладеющая привязка `Data::Publication` к `Function`: в конце шага `Runtime` вызывает `publish()`.
struct BoundPublication {
    Data::Publication* publication = nullptr;
    std::shared_ptr<const std::atomic<bool>> alive;

    bool isAlive() const noexcept { return publication && alive && alive->load(std::memory_order_acquire); }
};

/// Единая type-erased запись реализации ядра (подходит и для локальных `fn.impl`, и для каталога `Runtime`).
struct ImplEntry {
    std::string backend;       // "cpu", "wgpu", "cuda", ...
    std::string variant;       // "scalar", "avx2", "wgpu", ...
    uint64_t requiredCaps = 0; // битовая маска возможностей устройства (например, `CpuCaps`)
    int priority = 0;          // приоритет автовыбора среди совместимых вариантов
    std::vector<ArgDesc> args;

    // Конкретный бэкенд (CPU / WGPU / CUDA / ...) сам хранит типобезопасный trampoline.
    std::shared_ptr<void> backendPayload;
};

namespace Detail {

template<class Sig>
struct ArgTuple;
template<class... Args>
struct ArgTuple<void(Args...)> {
    using type = std::tuple<Args...>;
};

} // namespace Detail

/// Точка расширения для бэкендов (`Compute.cpu`, `Compute.wgpu`, ...): специализация возвращает `ImplEntry`.
template<class Pass>
struct BackendImplFactory;

/// Условие срабатывания триггерного шага (листовой или составной `Function`) в своей фазе.
struct Trigger {
    enum class Kind : uint8_t { Always, Every, OnChange };

    Kind kind = Kind::Always;
    uint64_t period = 1;

    static constexpr Trigger always() noexcept { return {}; }
    static Trigger every(uint64_t n) {
        if (n == 0) throw Lattice::Exception<Trigger>("Trigger::every period must be >= 1");
        return {.kind = Kind::Every, .period = n};
    }
    static constexpr Trigger onChange() noexcept { return {.kind = Kind::OnChange}; }

    bool isConditional() const noexcept { return kind != Kind::Always; }
    bool operator==(const Trigger&) const = default;
};

/// Единый копируемый дескриптор вычислений: либо лист (контракт и реализации ядра),
/// либо составная функция (список вложенных `Function` с повторами и триггерами). Не владеет буферами.
struct Function {
    struct Step {
        std::shared_ptr<Function> fn;
        uint32_t repeat = 1;
        Trigger trigger{};
    };

    std::string name;
    std::string opKey;
    std::vector<ArgDesc> signature;
    std::vector<ImplEntry> impls;
    std::vector<BoundResource> bound; // явно привязанные внешние ресурсы (не владеет буферами)
    std::vector<BoundPublication> publications;
    std::vector<Step> steps; // непусто для составной функции

    explicit Function(std::string name = {}) : name(std::move(name)) {}

    bool isLeaf() const noexcept { return !signature.empty() || !impls.empty(); }
    bool isComposite() const noexcept { return !steps.empty() || !isLeaf(); }

    bool hasExecutableOps() const noexcept {
        if (!steps.empty()) {
            for (const auto& s : steps)
                if (s.fn && s.fn->hasExecutableOps()) return true;
            return false;
        }
        return isLeaf();
    }

    template<class FnPtr, class... Opts>
        requires(std::is_pointer_v<FnPtr> && std::is_function_v<std::remove_pointer_t<FnPtr>>)
    Function& impl(std::string variant, FnPtr func, Opts&&... opts) {
        if (!steps.empty()) throw Lattice::Exception<Function>("{}: cannot attach impl to composite Function", name);
        using Pass = typename KernelTraits<FnPtr>::PassType;
        ImplEntry entry = BackendImplFactory<Pass>::make(std::move(variant), func, std::forward<Opts>(opts)...);
        checkSignature(entry.args, entry.variant);
        impls.push_back(std::move(entry));
        return *this;
    }

    /// Явная подсказка сигнатуры для перегруженных или шаблонных функций.
    template<class FnSig, class... Opts>
        requires std::is_function_v<FnSig>
    Function& impl(std::string variant, std::type_identity_t<FnSig>* func, Opts&&... opts) {
        return impl<FnSig*>(std::move(variant), func, std::forward<Opts>(opts)...);
    }

    template<class FnPtr, class... Opts>
        requires(std::is_pointer_v<FnPtr> && std::is_function_v<std::remove_pointer_t<FnPtr>>)
    Function& implPart(std::string variant, FnPtr func, Opts&&... opts) {
        if (!steps.empty()) throw Lattice::Exception<Function>("{}: cannot attach impl to composite Function", name);
        using Pass = typename KernelTraits<FnPtr>::PassType;
        ImplEntry entry = BackendImplFactory<Pass>::makePart(std::move(variant), func, std::forward<Opts>(opts)...);
        checkSignature(entry.args, entry.variant);
        impls.push_back(std::move(entry));
        return *this;
    }

    template<class FnSig, class... Opts>
        requires std::is_function_v<FnSig>
    Function& implPart(std::string variant, std::type_identity_t<FnSig>* func, Opts&&... opts) {
        return implPart<FnSig*>(std::move(variant), func, std::forward<Opts>(opts)...);
    }

    Function& add(Function child) {
        if (isLeaf()) throw Lattice::Exception<Function>("{}: cannot add child steps to leaf Function", name);
        steps.push_back({std::make_shared<Function>(std::move(child)), 1, Trigger::always()});
        return *this;
    }

    Function& repeat(uint32_t count, Function child) {
        if (isLeaf()) throw Lattice::Exception<Function>("{}: cannot add child steps to leaf Function", name);
        steps.push_back({std::make_shared<Function>(std::move(child)), count, Trigger::always()});
        return *this;
    }

    Function& when(Trigger trigger, Function child) {
        if (isLeaf()) throw Lattice::Exception<Function>("{}: cannot add child steps to leaf Function", name);
        steps.push_back({std::make_shared<Function>(std::move(child)), 1, trigger});
        return *this;
    }

    Function& every(uint64_t period, Function child) { return when(Trigger::every(period), std::move(child)); }
    Function& whenChanged(Function child) { return when(Trigger::onChange(), std::move(child)); }

    template<class Resource>
    Function& bind(Resource& res) {
        bound.push_back(ResourceTraits<Resource>::bind(res));
        return *this;
    }

    Function& bind(Data::Table& table, PartitionPolicy policy) {
        bound.push_back(ResourceTraits<Data::Table>::bind(table, policy));
        return *this;
    }

    template<class Resource>
    Function& bind(std::shared_ptr<Resource> res) {
        if (!res) throw Lattice::Exception<Function>("Function::bind: null resource");
        auto b = ResourceTraits<Resource>::bind(*res);
        b.keepAlive = std::move(res);
        bound.push_back(std::move(b));
        return *this;
    }

    Function& publish(Data::Publication& publication) {
        publications.push_back({.publication = &publication, .alive = publication.aliveToken()});
        return *this;
    }

    void checkSignature(const std::vector<ArgDesc>& candidate, std::string_view variant) const {
        if (signature.empty()) return;
        if (candidate.size() != signature.size())
            throw Lattice::Exception<Function>("{}: variant '{}' has {} args, expected {}", name, variant,
                                               candidate.size(), signature.size());
        for (size_t i = 0; i < signature.size(); ++i) {
            if (!(candidate[i] == signature[i]))
                throw Lattice::Exception<Function>("{}: variant '{}' arg {} mismatches signature ('{}' vs '{}')", name,
                                                   variant, i, candidate[i].typeName, signature[i].typeName);
        }
    }
};

/// Создание листовой `Function` по описанию `Desc` с `using Signature = void(...)`.
template<class Desc>
Function fn(std::string name = {}) {
    Function f(name.empty() ? std::string(Lattice::typeName<Desc>()) : std::move(name));
    f.opKey = std::string(Lattice::typeKey<Desc>());
    f.signature = SignatureTraits<typename Desc::Signature>::args();
    return f;
}

/// Упрощённое создание локальной функции без описания `Desc`: сигнатура выводится из первой реализации.
template<class FirstFn, class... RestFns>
Function fn(std::string name, FirstFn first, RestFns... rest) {
    Function f(std::move(name));
    f.opKey = f.name;
    auto addOne = [&](auto func) {
        using Pass = typename KernelTraits<decltype(func)>::PassType;
        ImplEntry entry = BackendImplFactory<Pass>::make(std::string(Pass::Backend::name), func);
        if (f.signature.empty())
            f.signature = entry.args;
        else
            f.checkSignature(entry.args, entry.variant);
        f.impls.push_back(std::move(entry));
    };
    addOne(first);
    (addOne(rest), ...);
    return f;
}

} // namespace Compute
