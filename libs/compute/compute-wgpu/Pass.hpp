#pragma once

#include <array>
#include <cstdint>
#include <cstring>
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
#include <data-wgpu/CSR.hpp>
#include <data-wgpu/Field.hpp>
#include <data-wgpu/Halo.hpp>
#include <data-wgpu/Tensor.hpp>
#include <data-wgpu/Uniform.hpp>
#include <transfer/Types.hpp>
#include <wgpu/CommandList.hpp>
#include <wgpu/Resources.hpp>
#include <wgpu/ShaderSpec.hpp>

namespace Compute {

/// Тег WGPU-бэкенда.
struct WgpuBackend { static constexpr std::string_view name = "wgpu"; };

template<class Tag>
struct UnwrapView<Data::Wgpu::Field<Tag>> {
    using type = std::remove_const_t<Tag>;
    static constexpr bool isField = true;
    static constexpr bool isUniform = false;
    static constexpr ReduceType reduceType =
        (Data::Field<type>::uniform && std::is_same_v<typename Data::Field<type>::ValueType, float>)
            ? ReduceType::Float32
            : ReduceType::Unsupported;
};
template<class T>
struct UnwrapView<Data::Wgpu::Uniform<T>> {
    using type = T;
    static constexpr bool isField = false;
    static constexpr bool isUniform = true;
    static constexpr ReduceType reduceType = UnwrapView<T>::reduceType;
};
template<>
struct UnwrapView<Data::Wgpu::SendLists> {
    using type = Data::SendLists;
    static constexpr bool isField = false;
    static constexpr bool isUniform = false;
    static constexpr ReduceType reduceType = ReduceType::Unsupported;
};
template<class Tag>
struct UnwrapView<Data::Wgpu::FieldPacket<Tag>> {
    using type = Data::FieldPacket<Tag>;
    static constexpr bool isField = false;
    static constexpr bool isUniform = false;
    static constexpr ReduceType reduceType = ReduceType::Unsupported;
};
template<class T, size_t Rank>
struct UnwrapView<Data::Wgpu::Tensor<T, Rank>> {
    using type = Data::Tensor<std::remove_const_t<T>, Rank>;
    static constexpr bool isField = false;
    static constexpr bool isUniform = false;
    static constexpr ReduceType reduceType =
        std::is_same_v<std::remove_const_t<T>, float> ? ReduceType::Float32 : ReduceType::Unsupported;
};
template<class Index, class Value>
struct UnwrapView<Data::Wgpu::CSR<Index, Value>> {
    using type = Data::CSR<Index, std::remove_const_t<Value>>;
    static constexpr bool isField = false;
    static constexpr bool isUniform = false;
    static constexpr ReduceType reduceType = ReduceType::Unsupported;
};

/// Описание одной привязки внутри `WgpuPass::dispatch`.
struct WgpuDispatchArg {
    const ::Wgpu::Buffer* buffer = nullptr;
    uint64_t offset = 0;
    uint64_t size = 0;
    bool isInlineUniform = false;
    std::array<std::byte, 64> inlineSmall{};
    uint32_t inlineSize = 0;
    std::vector<std::byte> inlineLarge;

    std::span<const std::byte> inlineData() const noexcept {
        if (!inlineLarge.empty()) return inlineLarge;
        return {inlineSmall.data(), inlineSize};
    }
};

class WgpuExecutor;

/// Контекст исполнения WGPU-реализации: поддерживает явный размер сетки `count`,
/// автоматическое выделение слотов в кольцевом uniform-буфере (dynamic offset) и кэш пайплайнов.
class WgpuPass {
public:
    using Backend = WgpuBackend;

    WgpuPass(WgpuExecutor& executor, ::Wgpu::CommandList& commands, size_t part, Data::PartMeta meta) noexcept
        : executor_(executor), commands_(commands), part_(part), meta_(meta) {}

    size_t part() const noexcept { return part_; }
    size_t rows() const noexcept { return meta_.owned; }
    size_t ownedRows() const noexcept { return meta_.owned; }
    size_t totalRows() const noexcept { return meta_.total; }
    Data::PartMeta meta() const noexcept { return meta_; }

    void clearBuffer(const ::Wgpu::Buffer& buffer, uint64_t offset, uint64_t size) {
        wgpuCommandEncoderClearBuffer(commands_.encoder(), buffer.native(), offset, size);
    }

    template<class... Args>
    void dispatch(const ::Wgpu::ShaderSpec& spec, uint64_t count, const Args&... args) {
        if (count == 0) return;
        constexpr size_t N = sizeof...(Args);
        std::array<WgpuDispatchArg, N == 0 ? 1 : N> packed{packDispatchArg(args)...};
        dispatchRaw(spec, count, {packed.data(), N});
    }

private:
    void dispatchRaw(const ::Wgpu::ShaderSpec& spec, uint64_t count, std::span<const WgpuDispatchArg> args);

    template<class T>
    static WgpuDispatchArg packDispatchArg(const T& arg) {
        using Raw = std::remove_cvref_t<T>;
        if constexpr (Detail::IsWrite<Raw>::value || Detail::IsReduce<Raw>::value || Detail::IsInitial<Raw>::value) {
            return packDispatchArg(arg.get());
        } else if constexpr (std::is_same_v<Raw, ::Wgpu::Buffer>) {
            return {.buffer = &arg, .offset = 0, .size = arg.size()};
        } else if constexpr (requires(const Raw& v) { v.buffer(); }) {
            const ::Wgpu::Buffer& buf = arg.buffer();
            uint64_t sz = buf.size();
            if constexpr (requires(const Raw& v) { v.size_bytes(); })
                sz = arg.size_bytes();
            else if constexpr (requires(const Raw& v) { v.dataBytes(); })
                sz = arg.dataBytes();
            else if constexpr (requires(const Raw& v) { v.size(); })
                sz = arg.size();
            return {.buffer = &buf, .offset = 0, .size = sz};
        } else if constexpr (std::is_trivially_copyable_v<Raw> && std::is_standard_layout_v<Raw>) {
            WgpuDispatchArg out{.isInlineUniform = true};
            if constexpr (sizeof(Raw) <= out.inlineSmall.size()) {
                out.inlineSize = uint32_t(sizeof(Raw));
                std::memcpy(out.inlineSmall.data(), &arg, sizeof(Raw));
            } else {
                out.inlineLarge.resize(sizeof(Raw));
                std::memcpy(out.inlineLarge.data(), &arg, sizeof(Raw));
            }
            return out;
        } else {
            static_assert(sizeof(Raw) == 0, "Unsupported argument type in WgpuPass::dispatch");
        }
    }

    WgpuExecutor& executor_;
    ::Wgpu::CommandList& commands_;
    size_t part_;
    Data::PartMeta meta_;
};

/// Одна часть для WGPU-аргументов `All<T>`.
struct WgpuPartBinding {
    const ::Wgpu::Buffer* buffer = nullptr;
    ::Transfer::Layout layout{};
    Data::PartMeta meta{};
};

/// Одно направленное ребро обмена для WGPU-аргументов `Outgoing<T>` / `Incoming<T>`.
struct WgpuEdgeBinding {
    uint32_t edgeId = 0;
    uint32_t from = 0;
    uint32_t to = 0;
    uint32_t tag = 0;
    const ::Wgpu::Buffer* buffer = nullptr;
    uint64_t bytes = 0;
    uint64_t* actualBytes = nullptr;
};

/// Внутренняя привязка одного аргумента во время вызова WGPU-реализации.
struct WgpuArgBinding {
    const ::Wgpu::Buffer* buffer = nullptr;
    ::Transfer::Layout layout{};
    size_t resourcePart = 0;
    Data::PartMeta meta{};
    Data::PartMeta* outMeta = nullptr;
    uint64_t uniformBytes = 0;
    void* userObj = nullptr;
    std::span<const WgpuPartBinding> allParts;
    std::span<const WgpuEdgeBinding> edgeBindings;
};

template<>
struct ViewTraits<Data::Wgpu::SendLists, WgpuBackend> {
    static Data::Wgpu::SendLists make(const WgpuArgBinding& b, size_t /*part*/, void* userObj) {
        auto* lists = static_cast<Data::SendLists*>(userObj);
        return {*b.buffer, lists->slices(b.resourcePart)};
    }
};
template<class Tag>
struct ViewTraits<Data::Wgpu::FieldPacket<Tag>, WgpuBackend> {
    static Data::Wgpu::FieldPacket<Tag> make(const WgpuEdgeBinding& eb) {
        return {*eb.buffer, eb.bytes, eb.actualBytes};
    }
};
template<class T, size_t Rank>
struct ViewTraits<Data::Wgpu::Tensor<T, Rank>, WgpuBackend> {
    static Data::Wgpu::Tensor<T, Rank> make(const WgpuArgBinding& b, size_t /*part*/, void* userObj) {
        auto* tensor = static_cast<Data::Tensor<std::remove_const_t<T>, Rank>*>(userObj);
        return {*b.buffer, tensor->dims()};
    }
};
template<class Index, class Value>
struct ViewTraits<Data::Wgpu::CSR<Index, Value>, WgpuBackend> {
    static Data::Wgpu::CSR<Index, Value> make(const WgpuArgBinding& b, size_t /*part*/, void* userObj) {
        auto* csr = static_cast<Data::CSR<Index, std::remove_const_t<Value>>*>(userObj);
        return {*b.buffer, csr->maxRows(), csr->maxNnz()};
    }
};

namespace Detail {

template<class T>
struct IsWgpuField : std::false_type {};
template<class Tag>
struct IsWgpuField<Data::Wgpu::Field<Tag>> : std::true_type {};

template<class T>
struct IsWgpuUniform : std::false_type {};
template<class U>
struct IsWgpuUniform<Data::Wgpu::Uniform<U>> : std::true_type {};

template<class ViewType>
auto makeWgpuArgValue(const WgpuArgBinding& b, size_t part) {
    if constexpr (IsWgpuField<ViewType>::value) {
        return ViewType{*b.buffer, b.layout, b.meta};
    } else if constexpr (IsWgpuUniform<ViewType>::value) {
        return ViewType{*b.buffer, b.uniformBytes ? b.uniformBytes : b.buffer->size()};
    } else if constexpr (requires { ViewTraits<ViewType, WgpuBackend>::make(b, part, b.userObj); }) {
        return ViewTraits<ViewType, WgpuBackend>::make(b, part, b.userObj);
    } else {
        static_assert(sizeof(ViewType) == 0, "Unsupported WGPU view type");
    }
}

template<class Arg>
auto makeWgpuArg(const WgpuArgBinding& b, size_t part) {
    using P = ParseArg<Arg>;
    using ViewType = typename P::ViewType;
    if constexpr (IsOutgoing<typename P::Inner>::value) {
        std::vector<ViewType> packets;
        std::vector<EdgeMeta> edges;
        packets.reserve(b.edgeBindings.size());
        edges.reserve(b.edgeBindings.size());
        for (const auto& eb : b.edgeBindings) {
            packets.push_back(ViewTraits<ViewType, WgpuBackend>::make(eb));
            edges.push_back({eb.edgeId, eb.from, eb.to, eb.tag});
        }
        return Outgoing<ViewType>{std::move(packets), std::move(edges)};
    } else if constexpr (IsIncoming<typename P::Inner>::value) {
        std::vector<ViewType> packets;
        std::vector<EdgeMeta> edges;
        packets.reserve(b.edgeBindings.size());
        edges.reserve(b.edgeBindings.size());
        for (const auto& eb : b.edgeBindings) {
            packets.push_back(ViewTraits<ViewType, WgpuBackend>::make(eb));
            edges.push_back({eb.edgeId, eb.from, eb.to, eb.tag});
        }
        return Incoming<ViewType>{std::move(packets), std::move(edges)};
    } else if constexpr (IsAll<typename P::Inner>::value) {
        std::vector<ViewType> views;
        views.reserve(b.allParts.size());
        for (size_t p = 0; p < b.allParts.size(); ++p) {
            const auto& pb = b.allParts[p];
            WgpuArgBinding partBinding{.buffer = pb.buffer,
                                       .layout = pb.layout,
                                       .resourcePart = p,
                                       .meta = pb.meta,
                                       .uniformBytes = pb.layout.bytes,
                                       .userObj = b.userObj};
            views.push_back(makeWgpuArgValue<ViewType>(partBinding, p));
        }
        return All<ViewType>{std::move(views)};
    } else if constexpr (IsWrite<typename P::Raw>::value || IsReduce<typename P::Raw>::value) {
        return makeWgpuArgValue<ViewType>(b, part);
    } else if constexpr (IsInitial<typename P::Inner>::value) {
        return Initial<ViewType>{makeWgpuArgValue<ViewType>(b, part)};
    } else {
        return makeWgpuArgValue<ViewType>(b, part);
    }
}

template<class T>
void syncBackWgpuMeta(const T& arg, Data::PartMeta* outMeta) {
    if (!outMeta) return;
    if constexpr (IsWgpuField<std::remove_cvref_t<T>>::value) { *outMeta = arg.meta(); }
}

template<class Pass, class... Args, size_t... I>
void callWgpuKernel(void (*fn)(Pass&, Args...), WgpuPass& pass, const WgpuArgBinding* bindings,
                    std::index_sequence<I...>) {
    auto tuple = std::tuple<decltype(makeWgpuArg<Args>(bindings[I], pass.part()))...>(
        makeWgpuArg<Args>(bindings[I], pass.part())...);
    std::apply(
        [&](auto&... unpacked) {
            fn(pass, [&]() -> decltype(auto) {
                using P = ParseArg<Args>;
                using Raw = typename P::Raw;
                if constexpr (IsWrite<Raw>::value) {
                    return Write<typename P::Inner>{&unpacked};
                } else if constexpr (IsReduce<Raw>::value) {
                    return Reduce<typename P::Inner, P::reduce>{&unpacked};
                } else {
                    return (unpacked);
                }
            }()...);
            (syncBackWgpuMeta(unpacked, bindings[I].outMeta), ...);
        },
        tuple);
}

template<class FnPtr, class... Args>
void invokeWgpuFromTuple(FnPtr fn, WgpuPass& pass, const WgpuArgBinding* bindings, std::tuple<Args...>*) {
    callWgpuKernel(fn, pass, bindings, std::index_sequence_for<Args...>{});
}

struct WgpuPayload {
    using Invoker = void (*)(void* fnPtr, WgpuPass& pass, const WgpuArgBinding* args);
    void* rawFn = nullptr;
    Invoker invoker = nullptr;
    std::vector<const ::Wgpu::ShaderSpec*> warmupSpecs;
};

template<class FnPtr>
void invokeWgpuTrampoline(void* fnPtr, WgpuPass& pass, const WgpuArgBinding* args) {
    auto typed = reinterpret_cast<FnPtr>(fnPtr);
    using Traits = KernelTraits<FnPtr>;
    invokeWgpuFromTuple(typed, pass, args, static_cast<typename ArgTuple<typename Traits::Signature>::type*>(nullptr));
}

} // namespace Detail

template<>
struct BackendImplFactory<WgpuPass> {
    template<class FnPtr, class... Specs>
        requires(std::is_same_v<std::remove_cvref_t<Specs>, const ::Wgpu::ShaderSpec*> && ...)
    static ImplEntry make(std::string variant, FnPtr func, Specs... warmupSpecs) {
        using Traits = KernelTraits<FnPtr>;
        static_assert(std::is_same_v<typename Traits::PassType, WgpuPass>,
                      "WGPU implementation must take Compute::WgpuPass&");
        auto payload = std::make_shared<Detail::WgpuPayload>();
        payload->rawFn = reinterpret_cast<void*>(func);
        payload->invoker = &Detail::invokeWgpuTrampoline<FnPtr>;
        (payload->warmupSpecs.push_back(warmupSpecs), ...);
        return {.backend = std::string(WgpuBackend::name),
                .variant = std::move(variant),
                .args = Traits::args(),
                .backendPayload = std::move(payload)};
    }
};

} // namespace Compute
