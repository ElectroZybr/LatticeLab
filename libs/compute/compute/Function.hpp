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

/// Невладеющая привязка `Data::Publication` к `Flow`: в конце шага `Runtime` вызывает `publish()`.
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

/// Лёгкий копируемый дескриптор вычислений: либо лист (`Leaf`) с контрактом и реализациями,
/// либо составной `Flow` (последовательность вложенных `Function`). Не владеет буферами.
struct Function {
    struct Step {
        std::shared_ptr<Function> fn;
        uint32_t repeat = 1;
        uint64_t every = 1;
    };

    std::string name;
    std::string opKey;
    std::vector<ArgDesc> signature;
    std::vector<ImplEntry> impls;
    std::vector<BoundResource> bound; // явно привязанные внешние ресурсы (не владеет буферами)
    std::vector<BoundPublication> publications;
    std::vector<Step> steps; // непусто для составного `Flow`

    bool isFlow() const noexcept { return !steps.empty() || (signature.empty() && impls.empty()); }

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

/// Типизированная обёртка над `Function` для описания `Desc` с `using Signature = void(...)`.
template<class Desc>
class Fn {
public:
    explicit Fn(std::string name = {}) : fn_(std::make_shared<Function>()) {
        fn_->opKey = std::string(Lattice::typeKey<Desc>());
        fn_->name = name.empty() ? std::string(Lattice::typeName<Desc>()) : std::move(name);
        fn_->signature = SignatureTraits<typename Desc::Signature>::args();
    }

    template<class FnPtr, class... Opts>
        requires(std::is_pointer_v<FnPtr> && std::is_function_v<std::remove_pointer_t<FnPtr>>)
    Fn& impl(std::string variant, FnPtr func, Opts&&... opts) {
        using Pass = typename KernelTraits<FnPtr>::PassType;
        ImplEntry entry = BackendImplFactory<Pass>::make(std::move(variant), func, std::forward<Opts>(opts)...);
        fn_->checkSignature(entry.args, entry.variant);
        fn_->impls.push_back(std::move(entry));
        return *this;
    }

    /// Явная подсказка сигнатуры для перегруженных или шаблонных функций.
    template<class FnSig, class... Opts>
        requires std::is_function_v<FnSig>
    Fn& impl(std::string variant, std::type_identity_t<FnSig>* func, Opts&&... opts) {
        return impl<FnSig*>(std::move(variant), func, std::forward<Opts>(opts)...);
    }

    template<class FnPtr, class... Opts>
        requires(std::is_pointer_v<FnPtr> && std::is_function_v<std::remove_pointer_t<FnPtr>>)
    Fn& implPart(std::string variant, FnPtr func, Opts&&... opts) {
        using Pass = typename KernelTraits<FnPtr>::PassType;
        ImplEntry entry = BackendImplFactory<Pass>::makePart(std::move(variant), func, std::forward<Opts>(opts)...);
        fn_->checkSignature(entry.args, entry.variant);
        fn_->impls.push_back(std::move(entry));
        return *this;
    }

    template<class FnSig, class... Opts>
        requires std::is_function_v<FnSig>
    Fn& implPart(std::string variant, std::type_identity_t<FnSig>* func, Opts&&... opts) {
        return implPart<FnSig*>(std::move(variant), func, std::forward<Opts>(opts)...);
    }

    template<class Resource>
    Fn& bind(Resource& res) {
        fn_->bound.push_back(ResourceTraits<Resource>::bind(res));
        return *this;
    }

    template<class Resource>
    Fn& bind(std::shared_ptr<Resource> res) {
        if (!res) throw Lattice::Exception<Fn>("Fn::bind: null resource");
        auto bound = ResourceTraits<Resource>::bind(*res);
        bound.keepAlive = std::move(res);
        fn_->bound.push_back(std::move(bound));
        return *this;
    }

    const std::string& name() const noexcept { return fn_->name; }
    const std::string& opKey() const noexcept { return fn_->opKey; }
    std::shared_ptr<Function> ptr() const noexcept { return fn_; }
    operator Function() const { return *fn_; }

private:
    std::shared_ptr<Function> fn_;
};

template<class Desc>
Fn<Desc> fn(std::string name = {}) {
    return Fn<Desc>{std::move(name)};
}

/// Упрощённое создание локальной функции без описания `Desc`: сигнатура выводится из первой реализации.
template<class FirstFn, class... RestFns>
Function fn(std::string name, FirstFn first, RestFns... rest) {
    Function f;
    f.name = std::move(name);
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

/// Составная `Function`: обычный список вложенных `Function` без собственного композитора.
class Flow {
public:
    explicit Flow(std::string name = {}) : fn_(std::make_shared<Function>()) { fn_->name = std::move(name); }

    Flow& add(const Function& child) {
        fn_->steps.push_back({std::make_shared<Function>(child), 1, 1});
        return *this;
    }
    template<class Desc>
    Flow& add(const Fn<Desc>& child) {
        fn_->steps.push_back({child.ptr(), 1, 1});
        return *this;
    }
    Flow& add(const Flow& child) {
        fn_->steps.push_back({child.ptr(), 1, 1});
        return *this;
    }
    Flow& repeat(uint32_t count, const Function& child) {
        fn_->steps.push_back({std::make_shared<Function>(child), count, 1});
        return *this;
    }
    template<class Desc>
    Flow& repeat(uint32_t count, const Fn<Desc>& child) {
        fn_->steps.push_back({child.ptr(), count, 1});
        return *this;
    }
    Flow& repeat(uint32_t count, const Flow& child) {
        fn_->steps.push_back({child.ptr(), count, 1});
        return *this;
    }
    Flow& every(uint64_t period, const Function& child) {
        requirePeriod(period);
        fn_->steps.push_back({std::make_shared<Function>(child), 1, period});
        return *this;
    }
    template<class Desc>
    Flow& every(uint64_t period, const Fn<Desc>& child) {
        requirePeriod(period);
        fn_->steps.push_back({child.ptr(), 1, period});
        return *this;
    }
    Flow& every(uint64_t period, const Flow& child) {
        requirePeriod(period);
        fn_->steps.push_back({child.ptr(), 1, period});
        return *this;
    }
    template<class Resource>
    Flow& bind(Resource& res) {
        fn_->bound.push_back(ResourceTraits<Resource>::bind(res));
        return *this;
    }
    Flow& bind(Data::Table& table, PartitionPolicy policy) {
        fn_->bound.push_back(ResourceTraits<Data::Table>::bind(table, policy));
        return *this;
    }
    template<class Resource>
    Flow& bind(std::shared_ptr<Resource> res) {
        if (!res) throw Lattice::Exception<Flow>("Flow::bind: null resource");
        auto bound = ResourceTraits<Resource>::bind(*res);
        bound.keepAlive = std::move(res);
        fn_->bound.push_back(std::move(bound));
        return *this;
    }
    Flow& publish(Data::Publication& publication) {
        fn_->publications.push_back({.publication = &publication, .alive = publication.aliveToken()});
        return *this;
    }

    const std::string& name() const noexcept { return fn_->name; }
    std::shared_ptr<Function> ptr() const noexcept { return fn_; }
    operator Function() const { return *fn_; }

private:
    static void requirePeriod(uint64_t period) {
        if (period == 0) throw Lattice::Exception<Flow>("Flow::every period must be >= 1");
    }
    std::shared_ptr<Function> fn_;
};

inline bool hasExecutableOps(const Function& fn) noexcept {
    if (!fn.steps.empty()) {
        for (const auto& s : fn.steps)
            if (s.fn && hasExecutableOps(*s.fn)) return true;
        return false;
    }
    return !fn.signature.empty() || !fn.impls.empty();
}

} // namespace Compute
