#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>

#include <compute/Access.hpp>
#include <compute/Function.hpp>
#include <compute/Traits.hpp>
#include <data-cpu/Field.hpp>
#include <tasks/Team.hpp>

#include "platform/Platform.hpp"

namespace Compute {

/// Тег CPU-бэкенда.
struct CpuBackend { static constexpr std::string_view name = "cpu"; };

/// Режим исполнения CPU-реализации.
enum class CpuExecMode : uint8_t {
    Rows, // рантайм режет часть на `[pass.begin(), pass.end())` через `Tasks::Team`
    Part, // рантайм вызывает один раз на часть и передаёт `pass.team()`
};

template<class Tag>
struct UnwrapView<Data::Cpu::Field<Tag>> {
    using type = Tag;
    static constexpr bool isField = true;
    static constexpr bool isUniform = false;
};

/// Контекст исполнения CPU-реализации. Поддерживает построчный (`begin()`/`end()`) и почастный
/// (`team()`) режимы для произвольных алгоритмов.
class CpuPass {
public:
    using Backend = CpuBackend;

    CpuPass(size_t part, size_t begin, size_t end, Data::PartMeta meta, const Tasks::Team* team = nullptr) noexcept
        : part_(part), begin_(begin), end_(end), meta_(meta), team_(team) {}

    size_t part() const noexcept { return part_; }
    size_t begin() const noexcept { return begin_; }
    size_t end() const noexcept { return end_; }
    size_t rows() const noexcept { return meta_.owned; }
    size_t ownedRows() const noexcept { return meta_.owned; }
    size_t totalRows() const noexcept { return meta_.total; }
    Data::PartMeta meta() const noexcept { return meta_; }
    const Tasks::Team& team() const noexcept { return *team_; }

private:
    size_t part_;
    size_t begin_;
    size_t end_;
    Data::PartMeta meta_;
    const Tasks::Team* team_;
};

/// Внутренняя привязка одного аргумента во время вызова CPU-реализации.
struct CpuArgBinding {
    std::byte* data = nullptr;
    size_t bytes = 0;
    Data::PartMeta meta{};
};

namespace Detail {

template<class T>
struct IsCpuField : std::false_type {};
template<class Tag>
struct IsCpuField<Data::Cpu::Field<Tag>> : std::true_type {};

template<class ViewType, class Inner>
decltype(auto) makeCpuArgValue(const CpuArgBinding& b, size_t part, void* userObj) {
    if constexpr (IsCpuField<ViewType>::value) {
        return ViewType{b.data, b.bytes, b.meta};
    } else if constexpr (requires { ViewTraits<ViewType, CpuBackend>::make(b, part, userObj); }) {
        return ViewTraits<ViewType, CpuBackend>::make(b, part, userObj);
    } else if constexpr (std::is_trivially_copyable_v<ViewType> && std::is_standard_layout_v<ViewType>) {
        // Uniform<T>: прямая ссылка на байты версии в CPU-домене
        return *reinterpret_cast<const ViewType*>(b.data);
    } else {
        static_assert(sizeof(ViewType) == 0, "No ViewTraits<T, CpuBackend> specialization for this type");
    }
}

template<class Arg>
decltype(auto) makeCpuArg(const CpuArgBinding& b, size_t part, void* userObj) {
    using P = ParseArg<Arg>;
    if constexpr (IsWrite<typename P::Raw>::value) {
        return Write<typename P::ViewType>{makeCpuArgValue<typename P::ViewType, typename P::Inner>(b, part, userObj)};
    } else if constexpr (IsReduce<typename P::Raw>::value) {
        return Reduce<typename P::ViewType, P::reduce>{
            makeCpuArgValue<typename P::ViewType, typename P::Inner>(b, part, userObj)};
    } else if constexpr (IsInitial<typename P::Inner>::value) {
        return Initial<typename P::ViewType>{
            makeCpuArgValue<typename P::ViewType, typename P::Inner>(b, part, userObj)};
    } else {
        return makeCpuArgValue<typename P::ViewType, typename P::Inner>(b, part, userObj);
    }
}

template<class Pass, class... Args, size_t... I>
void callCpuKernel(void (*fn)(Pass&, Args...), CpuPass& pass, const CpuArgBinding* bindings, void* const* userObjs,
                   std::index_sequence<I...>) {
    auto tuple = std::tuple<decltype(makeCpuArg<Args>(bindings[I], pass.part(), userObjs[I]))...>(
        makeCpuArg<Args>(bindings[I], pass.part(), userObjs[I])...);
    std::apply(
        [&](auto&... unpacked) {
            fn(pass, [&]() -> decltype(auto) {
                using Raw = typename ParseArg<Args>::Raw;
                if constexpr (IsWrite<Raw>::value || IsReduce<Raw>::value) {
                    return std::move(unpacked);
                } else {
                    return (unpacked);
                }
            }()...);
        },
        tuple);
}

template<class FnPtr, class... Args>
void invokeCpuFromTuple(FnPtr fn, CpuPass& pass, const CpuArgBinding* args, void* const* userObjs,
                        std::tuple<Args...>*) {
    callCpuKernel(fn, pass, args, userObjs, std::index_sequence_for<Args...>{});
}

struct CpuPayload {
    using Invoker = void (*)(void* fnPtr, CpuPass& pass, const CpuArgBinding* args, void* const* userObjs);
    void* rawFn = nullptr;
    Invoker invoker = nullptr;
    CpuExecMode mode = CpuExecMode::Rows;
};

template<class FnPtr>
void invokeCpuTrampoline(void* fnPtr, CpuPass& pass, const CpuArgBinding* args, void* const* userObjs) {
    auto typed = reinterpret_cast<FnPtr>(fnPtr);
    using Traits = KernelTraits<FnPtr>;
    invokeCpuFromTuple(typed, pass, args, userObjs,
                       static_cast<typename ArgTuple<typename Traits::Signature>::type*>(nullptr));
}

inline int cpuVariantPriority(std::string_view variant, CpuCaps requiredCaps) noexcept {
    int score = 0;
    if (hasCap(requiredCaps, CpuCaps::AVX512))
        score += 30;
    else if (hasCap(requiredCaps, CpuCaps::AVX2))
        score += 20;
    else if (hasCap(requiredCaps, CpuCaps::NEON))
        score += 15;
    if (variant == "scalar") score -= 1;
    return score;
}

template<class FnPtr>
ImplEntry makeCpuImplEntry(std::string variant, FnPtr fn, CpuCaps requiredCaps, CpuExecMode mode) {
    using Traits = KernelTraits<FnPtr>;
    static_assert(std::is_same_v<typename Traits::PassType, CpuPass>, "CPU implementation must take Compute::CpuPass&");
    auto payload = std::make_shared<CpuPayload>();
    payload->rawFn = reinterpret_cast<void*>(fn);
    payload->invoker = &invokeCpuTrampoline<FnPtr>;
    payload->mode = mode;
    const int prio = cpuVariantPriority(variant, requiredCaps);
    return {.backend = std::string(CpuBackend::name),
            .variant = std::move(variant),
            .requiredCaps = static_cast<uint64_t>(requiredCaps),
            .priority = prio,
            .args = Traits::args(),
            .backendPayload = std::move(payload)};
}

} // namespace Detail

template<>
struct BackendImplFactory<CpuPass> {
    template<class FnPtr>
    static ImplEntry make(std::string variant, FnPtr fn, CpuCaps requiredCaps = CpuCaps::None,
                          CpuExecMode mode = CpuExecMode::Rows) {
        return Detail::makeCpuImplEntry(std::move(variant), fn, requiredCaps, mode);
    }
    template<class FnPtr>
    static ImplEntry makePart(std::string variant, FnPtr fn, CpuCaps requiredCaps = CpuCaps::None) {
        return Detail::makeCpuImplEntry(std::move(variant), fn, requiredCaps, CpuExecMode::Part);
    }
};

} // namespace Compute
