#pragma once

#include <cstdint>
#include <cstring>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <vector>

#include <compute/Access.hpp>
#include <compute/Function.hpp>
#include <compute/Traits.hpp>
#include <data-wgpu/Field.hpp>
#include <data-wgpu/Uniform.hpp>
#include <transfer/Types.hpp>
#include <wgpu/CommandList.hpp>
#include <wgpu/Resources.hpp>
#include <wgpu/ShaderSpec.hpp>

namespace Compute {

/// Тег WGPU-бэкенда.
struct WgpuBackend { static constexpr std::string_view name = "wgpu"; };

template<class Tag>
struct UnwrapView<Data::Wgpu::FieldView<Tag>> {
    using type = Tag;
    static constexpr bool isField = true;
    static constexpr bool isUniform = false;
};

template<class T>
struct UnwrapView<Data::Wgpu::Uniform<T>> {
    using type = T;
    static constexpr bool isField = false;
    static constexpr bool isUniform = true;
};

/// Описание одной привязки внутри `WgpuPass::dispatch`.
struct WgpuDispatchArg {
    const ::Wgpu::Buffer* buffer = nullptr;
    uint64_t offset = 0;
    uint64_t size = 0;
    bool isInlineUniform = false;
    std::vector<std::byte> inlineBytes;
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

    template<class... Args>
    void dispatch(const ::Wgpu::ShaderSpec& spec, uint64_t count, const Args&... args) {
        if (count == 0) return;
        const std::vector<WgpuDispatchArg> packed{packDispatchArg(args)...};
        dispatchRaw(spec, count, packed);
    }

private:
    void dispatchRaw(const ::Wgpu::ShaderSpec& spec, uint64_t count, std::span<const WgpuDispatchArg> args);

    template<class T>
    static WgpuDispatchArg packDispatchArg(const T& arg) {
        using Raw = std::remove_cvref_t<T>;
        if constexpr (Detail::IsWrite<Raw>::value || Detail::IsReduce<Raw>::value || Detail::IsInitial<Raw>::value) {
            return packDispatchArg(arg.get());
        } else if constexpr (requires(const Raw& v) { v.buffer(); }) {
            const ::Wgpu::Buffer& buf = arg.buffer();
            uint64_t sz = buf.size();
            if constexpr (requires(const Raw& v) { v.size(); }) sz = arg.size();
            return {.buffer = &buf, .offset = 0, .size = sz};
        } else if constexpr (std::is_trivially_copyable_v<Raw> && std::is_standard_layout_v<Raw>) {
            WgpuDispatchArg out{.isInlineUniform = true};
            out.inlineBytes.resize(sizeof(Raw));
            std::memcpy(out.inlineBytes.data(), &arg, sizeof(Raw));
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

/// Внутренняя привязка одного аргумента во время вызова WGPU-реализации.
struct WgpuArgBinding {
    const ::Wgpu::Buffer* buffer = nullptr;
    ::Transfer::Layout layout{};
    Data::PartMeta meta{};
    uint64_t uniformBytes = 0;
};

namespace Detail {

template<class T>
struct IsWgpuField : std::false_type {};
template<class Tag>
struct IsWgpuField<Data::Wgpu::FieldView<Tag>> : std::true_type {};

template<class T>
struct IsWgpuUniform : std::false_type {};
template<class U>
struct IsWgpuUniform<Data::Wgpu::Uniform<U>> : std::true_type {};

template<class ViewType>
auto makeWgpuArgValue(const WgpuArgBinding& b) {
    if constexpr (IsWgpuField<ViewType>::value) {
        return ViewType{*b.buffer, b.layout, b.meta.total};
    } else if constexpr (IsWgpuUniform<ViewType>::value) {
        return ViewType{*b.buffer, b.uniformBytes ? b.uniformBytes : b.buffer->size()};
    } else {
        static_assert(sizeof(ViewType) == 0, "Unsupported WGPU view type");
    }
}

template<class Arg>
auto makeWgpuArg(const WgpuArgBinding& b) {
    using P = ParseArg<Arg>;
    if constexpr (IsWrite<typename P::Raw>::value) {
        return Write<typename P::ViewType>{makeWgpuArgValue<typename P::ViewType>(b)};
    } else if constexpr (IsReduce<typename P::Raw>::value) {
        return Reduce<typename P::ViewType, P::reduce>{makeWgpuArgValue<typename P::ViewType>(b)};
    } else if constexpr (IsInitial<typename P::Inner>::value) {
        return Initial<typename P::ViewType>{makeWgpuArgValue<typename P::ViewType>(b)};
    } else {
        return makeWgpuArgValue<typename P::ViewType>(b);
    }
}

template<class Pass, class... Args, size_t... I>
void callWgpuKernel(void (*fn)(Pass&, Args...), WgpuPass& pass, const WgpuArgBinding* bindings,
                    std::index_sequence<I...>) {
    auto tuple = std::tuple<decltype(makeWgpuArg<Args>(bindings[I]))...>(makeWgpuArg<Args>(bindings[I])...);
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
    template<class FnPtr>
    static ImplEntry make(std::string variant, FnPtr func) {
        using Traits = KernelTraits<FnPtr>;
        static_assert(std::is_same_v<typename Traits::PassType, WgpuPass>,
                      "WGPU implementation must take Compute::WgpuPass&");
        auto payload = std::make_shared<Detail::WgpuPayload>();
        payload->rawFn = reinterpret_cast<void*>(func);
        payload->invoker = &Detail::invokeWgpuTrampoline<FnPtr>;
        return {.backend = std::string(WgpuBackend::name),
                .variant = std::move(variant),
                .args = Traits::args(),
                .backendPayload = std::move(payload)};
    }
};

} // namespace Compute
