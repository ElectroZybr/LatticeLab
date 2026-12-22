#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#include <compute/Access.hpp>
#include <compute/Function.hpp>
#include <compute/Traits.hpp>
#include <data-cpu/CSR.hpp>
#include <data-cpu/Field.hpp>
#include <data-cpu/Halo.hpp>
#include <data-cpu/Tensor.hpp>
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
    using type = std::remove_const_t<Tag>;
    static constexpr bool isField = true;
    static constexpr bool isUniform = false;
    static constexpr ReduceType reduceType =
        (Data::Field<type>::uniform && std::is_same_v<typename Data::Field<type>::ValueType, float>)
            ? ReduceType::Float32
            : ReduceType::Unsupported;
};
template<>
struct UnwrapView<Data::Cpu::SendLists> {
    using type = Data::SendLists;
    static constexpr bool isField = false;
    static constexpr bool isUniform = false;
    static constexpr ReduceType reduceType = ReduceType::Unsupported;
};
template<class Tag>
struct UnwrapView<Data::Cpu::FieldPacket<Tag>> {
    using type = Data::FieldPacket<Tag>;
    static constexpr bool isField = false;
    static constexpr bool isUniform = false;
    static constexpr ReduceType reduceType = ReduceType::Unsupported;
};
template<class T, size_t Rank>
struct UnwrapView<Data::Cpu::Tensor<T, Rank>> {
    using type = Data::Tensor<std::remove_const_t<T>, Rank>;
    static constexpr bool isField = false;
    static constexpr bool isUniform = false;
    static constexpr ReduceType reduceType =
        std::is_same_v<std::remove_const_t<T>, float> ? ReduceType::Float32 : ReduceType::Unsupported;
};
template<class Index, class Value>
struct UnwrapView<Data::Cpu::CSR<Index, Value>> {
    using type = Data::CSR<Index, std::remove_const_t<Value>>;
    static constexpr bool isField = false;
    static constexpr bool isUniform = false;
    static constexpr ReduceType reduceType = ReduceType::Unsupported;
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

/// Одна часть для CPU-аргументов `All<T>`.
struct CpuPartBinding {
    std::byte* data = nullptr;
    size_t bytes = 0;
    Data::PartMeta meta{};
};

/// Одно направленное ребро обмена для CPU-аргументов `Outgoing<T>` / `Incoming<T>`.
struct CpuEdgeBinding {
    uint32_t edgeId = 0;
    uint32_t from = 0;
    uint32_t to = 0;
    uint32_t tag = 0;
    std::byte* data = nullptr;
    size_t bytes = 0;
    uint64_t* actualBytes = nullptr;
};

/// Внутренняя привязка одного аргумента во время вызова CPU-реализации.
struct CpuArgBinding {
    std::byte* data = nullptr;
    size_t bytes = 0;
    size_t resourcePart = 0;
    Data::PartMeta meta{};
    Data::PartMeta* outMeta = nullptr;
    std::span<const CpuPartBinding> allParts;
    std::span<const CpuEdgeBinding> edgeBindings;
};

// Встроенные специализации `ViewTraits` для видов `libs/data`.
template<>
struct ViewTraits<Data::Cpu::SendLists, CpuBackend> {
    static Data::Cpu::SendLists make(const CpuArgBinding& b, size_t /*part*/, void* userObj) {
        auto* lists = static_cast<Data::SendLists*>(userObj);
        return {reinterpret_cast<const uint32_t*>(b.data), lists->maxIndices(), lists->slices(b.resourcePart)};
    }
};
template<class Tag>
struct ViewTraits<Data::Cpu::FieldPacket<Tag>, CpuBackend> {
    static Data::Cpu::FieldPacket<Tag> make(const CpuEdgeBinding& eb) { return {eb.data, eb.bytes, eb.actualBytes}; }
};
template<class T, size_t Rank>
struct ViewTraits<Data::Cpu::Tensor<T, Rank>, CpuBackend> {
    static Data::Cpu::Tensor<T, Rank> make(const CpuArgBinding& b, size_t /*part*/, void* userObj) {
        auto* tensor = static_cast<Data::Tensor<std::remove_const_t<T>, Rank>*>(userObj);
        return {b.data, b.bytes, tensor->dims()};
    }
};
template<class Index, class Value>
struct ViewTraits<Data::Cpu::CSR<Index, Value>, CpuBackend> {
    static Data::Cpu::CSR<Index, Value> make(const CpuArgBinding& b, size_t /*part*/, void* userObj) {
        auto* csr = static_cast<Data::CSR<Index, std::remove_const_t<Value>>*>(userObj);
        return {b.data, b.bytes, csr->maxRows(), csr->maxNnz()};
    }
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
        return *reinterpret_cast<ViewType*>(b.data);
    } else {
        static_assert(sizeof(ViewType) == 0, "No ViewTraits<T, CpuBackend> specialization for this type");
    }
}

template<class ViewType>
constexpr bool isCpuPodUniform() noexcept {
    return !IsCpuField<ViewType>::value && !requires(const CpuArgBinding& b, size_t p, void* u) {
        ViewTraits<ViewType, CpuBackend>::make(b, p, u);
    } && std::is_trivially_copyable_v<ViewType> && std::is_standard_layout_v<ViewType>;
}

// Возвращает сам целевой объект (или `T*` для POD-uniform) — обёртки `Write`/`Reduce`
// создаются с `target = &unpacked`, чтобы `syncBackCpuMeta` читал обновлённый `PartMeta`.
template<class Arg>
decltype(auto) makeCpuArg(const CpuArgBinding& b, size_t part, void* userObj) {
    using P = ParseArg<Arg>;
    using ViewType = typename P::ViewType;
    if constexpr (IsOutgoing<typename P::Inner>::value) {
        std::vector<ViewType> packets;
        std::vector<EdgeMeta> edges;
        packets.reserve(b.edgeBindings.size());
        edges.reserve(b.edgeBindings.size());
        for (const auto& eb : b.edgeBindings) {
            packets.push_back(ViewTraits<ViewType, CpuBackend>::make(eb));
            edges.push_back({eb.edgeId, eb.from, eb.to, eb.tag});
        }
        return Outgoing<ViewType>{std::move(packets), std::move(edges)};
    } else if constexpr (IsIncoming<typename P::Inner>::value) {
        std::vector<ViewType> packets;
        std::vector<EdgeMeta> edges;
        packets.reserve(b.edgeBindings.size());
        edges.reserve(b.edgeBindings.size());
        for (const auto& eb : b.edgeBindings) {
            packets.push_back(ViewTraits<ViewType, CpuBackend>::make(eb));
            edges.push_back({eb.edgeId, eb.from, eb.to, eb.tag});
        }
        return Incoming<ViewType>{std::move(packets), std::move(edges)};
    } else if constexpr (IsAll<typename P::Inner>::value) {
        std::vector<ViewType> views;
        views.reserve(b.allParts.size());
        for (size_t p = 0; p < b.allParts.size(); ++p) {
            const auto& pb = b.allParts[p];
            CpuArgBinding partBinding{.data = pb.data, .bytes = pb.bytes, .resourcePart = p, .meta = pb.meta};
            views.push_back(makeCpuArgValue<ViewType, ViewType>(partBinding, p, userObj));
        }
        return All<ViewType>{std::move(views)};
    } else if constexpr (IsWrite<typename P::Raw>::value || IsReduce<typename P::Raw>::value) {
        if constexpr (isCpuPodUniform<ViewType>())
            return reinterpret_cast<ViewType*>(b.data);
        else
            return makeCpuArgValue<ViewType, typename P::Inner>(b, part, userObj);
    } else if constexpr (IsInitial<typename P::Inner>::value) {
        return Initial<ViewType>{makeCpuArgValue<ViewType, typename P::Inner>(b, part, userObj)};
    } else if constexpr (P::access == AccessMode::ReadWrite && isCpuPodUniform<ViewType>()) {
        return *reinterpret_cast<ViewType*>(b.data);
    } else {
        return makeCpuArgValue<ViewType, typename P::Inner>(b, part, userObj);
    }
}

template<class T>
void syncBackCpuMeta(const T& arg, Data::PartMeta* outMeta) {
    if (!outMeta) return;
    if constexpr (IsCpuField<std::remove_cvref_t<T>>::value) { *outMeta = arg.meta(); }
}

template<class Pass, class... Args, size_t... I>
void callCpuKernel(void (*fn)(Pass&, Args...), CpuPass& pass, const CpuArgBinding* bindings, void* const* userObjs,
                   std::index_sequence<I...>) {
    auto tuple = std::tuple<decltype(makeCpuArg<Args>(bindings[I], pass.part(), userObjs[I]))...>(
        makeCpuArg<Args>(bindings[I], pass.part(), userObjs[I])...);
    std::apply(
        [&](auto&... unpacked) {
            fn(pass, [&]() -> decltype(auto) {
                using P = ParseArg<Args>;
                using Raw = typename P::Raw;
                if constexpr (IsWrite<Raw>::value) {
                    if constexpr (!IsOutgoing<typename P::Inner>::value && isCpuPodUniform<typename P::ViewType>())
                        return Write<typename P::ViewType>{unpacked};
                    else
                        return Write<typename P::Inner>{&unpacked};
                } else if constexpr (IsReduce<Raw>::value) {
                    if constexpr (!IsOutgoing<typename P::Inner>::value && isCpuPodUniform<typename P::ViewType>())
                        return Reduce<typename P::ViewType, P::reduce>{unpacked};
                    else
                        return Reduce<typename P::Inner, P::reduce>{&unpacked};
                } else {
                    return (unpacked);
                }
            }()...);
            (syncBackCpuMeta(unpacked, bindings[I].outMeta), ...);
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
    auto args = Traits::args();
    if (mode == CpuExecMode::Rows) {
        for (const auto& a : args) {
            if (a.scope == Scope::Outgoing || a.scope == Scope::Incoming) {
                mode = CpuExecMode::Part;
                break;
            }
        }
    }
    auto payload = std::make_shared<CpuPayload>();
    payload->rawFn = reinterpret_cast<void*>(fn);
    payload->invoker = &invokeCpuTrampoline<FnPtr>;
    payload->mode = mode;
    const int prio = cpuVariantPriority(variant, requiredCaps);
    return {.backend = std::string(CpuBackend::name),
            .variant = std::move(variant),
            .requiredCaps = static_cast<uint64_t>(requiredCaps),
            .priority = prio,
            .args = std::move(args),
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
