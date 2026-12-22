#pragma once

#include <cstdint>
#include <optional>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include <lattice-tools/TypeName.hpp>

namespace Compute {

enum class AccessMode : uint8_t { Read, ReadWrite, Write, Reduce };
enum class Scope : uint8_t { Local, Initial, All, Outgoing, Incoming };
enum class ReduceOp : uint8_t { None, Sum, Min, Max };
enum class ReduceType : uint8_t { Unsupported, Float32 };

/// Область чтения: версия на входе в `Function` (прежний `Parallel::StepStart`).
template<class T>
struct Initial {
    using ValueType = T;
    T value;

    Initial() = default;
    explicit Initial(T v) : value(std::move(v)) {}
    operator const T&() const noexcept { return value; }
    const T* operator->() const noexcept { return &value; }
    const T& get() const noexcept { return value; }

    auto rows() const
        requires requires(const T& v) { v.rows(); }
    {
        return value.rows();
    }
    auto ownedRows() const
        requires requires(const T& v) { v.ownedRows(); }
    {
        return value.ownedRows();
    }
    auto totalRows() const
        requires requires(const T& v) { v.totalRows(); }
    {
        return value.totalRows();
    }
    auto capacity() const
        requires requires(const T& v) { v.capacity(); }
    {
        return value.capacity();
    }
    const auto& buffer() const
        requires requires(const T& v) { v.buffer(); }
    {
        return value.buffer();
    }
    template<class Column>
    auto column() const
        requires requires(const T& v) { v.template column<Column>(); }
    {
        return value.template column<Column>();
    }
    template<size_t I>
    auto column() const
        requires requires(const T& v) { v.template column<I>(); }
    {
        return value.template column<I>();
    }
    auto column() const
        requires requires(const T& v) { v.column(); }
    {
        return value.column();
    }
    auto column(size_t index) const
        requires requires(const T& v) { v.column(index); }
    {
        return value.column(index);
    }
    auto columns() const
        requires requires(const T& v) { v.columns(); }
    {
        return value.columns();
    }
};

/// Область чтения: все части ресурса (индексная коллекция видов частей).
template<class T>
class All {
public:
    using ValueType = T;
    All() = default;
    explicit All(std::vector<T> parts) : parts_(std::move(parts)) {}

    size_t size() const noexcept { return parts_.size(); }
    bool empty() const noexcept { return parts_.empty(); }
    const T& operator[](size_t part) const { return parts_.at(part); }
    auto begin() const noexcept { return parts_.begin(); }
    auto end() const noexcept { return parts_.end(); }

private:
    std::vector<T> parts_;
};

/// Метаданные одного ребра обмена `Data::Exchange` внутри `Outgoing<T>` / `Incoming<T>`.
struct EdgeMeta {
    uint32_t edgeId = 0;
    uint32_t from = 0;
    uint32_t to = 0;
    uint32_t tag = 0;
};

/// Канал обмена: исходящие пакеты части `p → *` по рёбрам `Data::Exchange`.
template<class T>
class Outgoing {
public:
    using ValueType = T;
    Outgoing() = default;
    Outgoing(std::vector<T> packets, std::vector<EdgeMeta> edges)
        : packets_(std::move(packets)), edges_(std::move(edges)) {}

    size_t size() const noexcept { return packets_.size(); }
    bool empty() const noexcept { return packets_.empty(); }
    T& operator[](size_t i) { return packets_.at(i); }
    const T& operator[](size_t i) const { return packets_.at(i); }
    const EdgeMeta& edge(size_t i) const { return edges_.at(i); }
    auto begin() noexcept { return packets_.begin(); }
    auto end() noexcept { return packets_.end(); }
    auto begin() const noexcept { return packets_.begin(); }
    auto end() const noexcept { return packets_.end(); }

private:
    std::vector<T> packets_;
    std::vector<EdgeMeta> edges_;
};

/// Канал обмена: входящие пакеты части `* → q` по рёбрам `Data::Exchange`.
template<class T>
class Incoming {
public:
    using ValueType = T;
    Incoming() = default;
    Incoming(std::vector<T> packets, std::vector<EdgeMeta> edges)
        : packets_(std::move(packets)), edges_(std::move(edges)) {}

    size_t size() const noexcept { return packets_.size(); }
    bool empty() const noexcept { return packets_.empty(); }
    const T& operator[](size_t i) const { return packets_.at(i); }
    const EdgeMeta& edge(size_t i) const { return edges_.at(i); }
    auto begin() const noexcept { return packets_.begin(); }
    auto end() const noexcept { return packets_.end(); }

private:
    std::vector<T> packets_;
    std::vector<EdgeMeta> edges_;
};

namespace Detail {

/// Общая база прокси-доступа для `Write<T>` и `Reduce<T, Op>`.
/// Поддерживает и хранение вида по значению (`std::optional<T>`), и прямую ссылку на внешний объект (`T*`).
template<class T>
struct AccessProxyBase {
    using ValueType = T;
    std::optional<T> value;
    T* target = nullptr;

    explicit AccessProxyBase(T v) : value(std::move(v)) {}
    explicit AccessProxyBase(T* ptr) noexcept : target(ptr) {}

    T& get() noexcept { return target ? *target : *value; }
    const T& get() const noexcept { return target ? *target : *value; }

    operator T&() noexcept { return get(); }
    operator const T&() const noexcept { return get(); }
    T* operator->() noexcept { return &get(); }
    const T* operator->() const noexcept { return &get(); }
    T& operator*() noexcept { return get(); }
    const T& operator*() const noexcept { return get(); }

    // Прокси для `Data::Cpu::Field` / `Data::Wgpu::Field`
    auto rows() const
        requires requires(const T& v) { v.rows(); }
    {
        return get().rows();
    }
    auto ownedRows() const
        requires requires(const T& v) { v.ownedRows(); }
    {
        return get().ownedRows();
    }
    auto totalRows() const
        requires requires(const T& v) { v.totalRows(); }
    {
        return get().totalRows();
    }
    auto capacity() const
        requires requires(const T& v) { v.capacity(); }
    {
        return get().capacity();
    }
    template<class Meta>
    void setMeta(Meta meta)
        requires requires(T& v, Meta m) { v.setMeta(m); }
    {
        get().setMeta(meta);
    }
    void setTotalRows(size_t total)
        requires requires(T& v, size_t n) { v.setTotalRows(n); }
    {
        get().setTotalRows(total);
    }
    template<class Column>
    auto column()
        requires requires(T& v) { v.template column<Column>(); }
    {
        return get().template column<Column>();
    }
    template<size_t I>
    auto column()
        requires requires(T& v) { v.template column<I>(); }
    {
        return get().template column<I>();
    }
    auto column()
        requires requires(T& v) { v.column(); }
    {
        return get().column();
    }
    auto column(size_t index)
        requires requires(T& v) { v.column(index); }
    {
        return get().column(index);
    }
    auto columns()
        requires requires(T& v) { v.columns(); }
    {
        return get().columns();
    }

    // Прокси для `Outgoing<T>` / контейнерных видов
    auto size() const
        requires requires(const T& v) { v.size(); }
    {
        return get().size();
    }
    auto empty() const
        requires requires(const T& v) { v.empty(); }
    {
        return get().empty();
    }
    decltype(auto) operator[](size_t i)
        requires requires(T& v, size_t idx) { v[idx]; }
    {
        return get()[i];
    }
    decltype(auto) operator[](size_t i) const
        requires requires(const T& v, size_t idx) { v[idx]; }
    {
        return get()[i];
    }
    const auto& edge(size_t i) const
        requires requires(const T& v, size_t idx) { v.edge(idx); }
    {
        return get().edge(i);
    }
    auto begin()
        requires requires(T& v) { v.begin(); }
    {
        return get().begin();
    }
    auto end()
        requires requires(T& v) { v.end(); }
    {
        return get().end();
    }
};

} // namespace Detail

/// Режим записи с нуля (прежняя версия не читается и не копируется).
template<class T>
struct Write : Detail::AccessProxyBase<T> {
    using Detail::AccessProxyBase<T>::AccessProxyBase;
};

/// Режим ассоциативно-коммутативной редукции (рантайм инициализирует буфер нейтральным элементом).
template<class T, ReduceOp Op>
struct Reduce : Detail::AccessProxyBase<T> {
    static constexpr ReduceOp op = Op;
    using Detail::AccessProxyBase<T>::AccessProxyBase;
};

template<class T>
using Sum = Reduce<T, ReduceOp::Sum>;
template<class T>
using Min = Reduce<T, ReduceOp::Min>;
template<class T>
using Max = Reduce<T, ReduceOp::Max>;

/// Каноническое описание одного аргумента сигнатуры (используется при runtime-сверке через границу `.so`).
struct ArgDesc {
    AccessMode access = AccessMode::Read;
    Scope scope = Scope::Local;
    ReduceOp reduce = ReduceOp::None;
    ReduceType reduceType = ReduceType::Unsupported;
    std::string_view typeKey;
    std::string_view typeName;

    friend bool operator==(const ArgDesc& a, const ArgDesc& b) noexcept {
        return a.access == b.access && a.scope == b.scope && a.reduce == b.reduce && a.typeKey == b.typeKey;
    }
};

namespace Detail {

template<class T>
struct IsWrite : std::false_type {};
template<class T>
struct IsWrite<Write<T>> : std::true_type {};

template<class T>
struct IsReduce : std::false_type {};
template<class T, ReduceOp Op>
struct IsReduce<Reduce<T, Op>> : std::true_type {};

template<class T>
struct IsInitial : std::false_type {};
template<class T>
struct IsInitial<Initial<T>> : std::true_type {};

template<class T>
struct IsAll : std::false_type {};
template<class T>
struct IsAll<All<T>> : std::true_type {};

template<class T>
struct IsOutgoing : std::false_type {};
template<class T>
struct IsOutgoing<Outgoing<T>> : std::true_type {};

template<class T>
struct IsIncoming : std::false_type {};
template<class T>
struct IsIncoming<Incoming<T>> : std::true_type {};

template<class T>
constexpr bool IsScopeWrapper = IsInitial<T>::value || IsAll<T>::value || IsOutgoing<T>::value || IsIncoming<T>::value;

template<class T>
struct UnwrapScope {
    using type = T;
    static constexpr Scope scope = Scope::Local;
};
template<class T>
struct UnwrapScope<Initial<T>> {
    using type = T;
    static constexpr Scope scope = Scope::Initial;
};
template<class T>
struct UnwrapScope<All<T>> {
    using type = T;
    static constexpr Scope scope = Scope::All;
};
template<class T>
struct UnwrapScope<Outgoing<T>> {
    using type = T;
    static constexpr Scope scope = Scope::Outgoing;
};
template<class T>
struct UnwrapScope<Incoming<T>> {
    using type = T;
    static constexpr Scope scope = Scope::Incoming;
};

template<class T>
consteval ReduceType podReduceType() {
    using Raw = std::remove_cvref_t<T>;
    if constexpr (std::is_void_v<Raw>)
        return ReduceType::Unsupported;
    else if constexpr (std::is_same_v<Raw, float>)
        return ReduceType::Float32;
    else if constexpr (std::is_arithmetic_v<Raw>)
        return ReduceType::Unsupported;
    else if constexpr (std::is_trivially_copyable_v<Raw> && std::is_standard_layout_v<Raw> && sizeof(Raw) >= 4 &&
                       sizeof(Raw) % 4 == 0)
        return ReduceType::Float32;
    else
        return ReduceType::Unsupported;
}

template<class View>
struct ResolveResource {
    using type = View;
};
template<class View>
    requires requires { typename View::Resource; }
struct ResolveResource<View> {
    using type = typename View::Resource;
};

template<class View>
consteval ReduceType inferReduceType() {
    if constexpr (requires { typename View::ReduceValue; })
        return podReduceType<typename View::ReduceValue>();
    else if constexpr (requires { typename View::Resource; })
        return ReduceType::Unsupported;
    else
        return podReduceType<View>();
}

template<class Arg>
struct ParseArg {
    using Raw = std::remove_cvref_t<Arg>;
    static constexpr bool isRef = std::is_lvalue_reference_v<Arg>;
    static constexpr bool isConstRef = isRef && std::is_const_v<std::remove_reference_t<Arg>>;

    static_assert(!(IsWrite<Raw>::value && isRef), "Write<T> must be passed by value, without '&'");
    static_assert(!(IsReduce<Raw>::value && isRef), "Sum/Min/Max<T> must be passed by value, without '&'");
    static_assert(IsWrite<Raw>::value || IsReduce<Raw>::value || isRef,
                  "Read/ReadWrite resource arguments must be passed by reference ('const T&' or 'T&')");
    static_assert(!std::is_rvalue_reference_v<Arg>, "rvalue references are not allowed in Compute signatures");

    static consteval AccessMode computeAccess() {
        if constexpr (IsWrite<Raw>::value)
            return AccessMode::Write;
        else if constexpr (IsReduce<Raw>::value)
            return AccessMode::Reduce;
        else if constexpr (isConstRef)
            return AccessMode::Read;
        else
            return AccessMode::ReadWrite;
    }
    static consteval ReduceOp computeReduce() {
        if constexpr (IsReduce<Raw>::value)
            return Raw::op;
        else
            return ReduceOp::None;
    }
    static auto unwrapInner() {
        if constexpr (IsWrite<Raw>::value)
            return std::type_identity<typename Raw::ValueType>{};
        else if constexpr (IsReduce<Raw>::value)
            return std::type_identity<typename Raw::ValueType>{};
        else
            return std::type_identity<Raw>{};
    }

    using Inner = typename decltype(unwrapInner())::type;
    static_assert(!std::is_const_v<Inner>, "Write/Reduce target type must not be const");
    static_assert(!IsWrite<Inner>::value && !IsReduce<Inner>::value, "nested Write/Reduce wrappers are not allowed");

    static constexpr AccessMode access = computeAccess();
    using Scoped = UnwrapScope<Inner>;
    using ViewType = typename Scoped::type;
    static_assert(!IsScopeWrapper<ViewType>, "nested Initial/All/Outgoing/Incoming wrappers are not allowed");
    static_assert(!(IsWrite<ViewType>::value || IsReduce<ViewType>::value),
                  "Write/Reduce cannot be nested inside a scope wrapper");
    static_assert(!((IsInitial<Inner>::value || IsAll<Inner>::value || IsIncoming<Inner>::value) &&
                    access != AccessMode::Read),
                  "Initial/All/Incoming wrappers are read-only; use 'const ...&'");
    static_assert(!(IsOutgoing<Inner>::value && access != AccessMode::Write),
                  "Outgoing<T> is write-only; use Write<Outgoing<T>>");

    using LogicalType = typename ResolveResource<std::remove_cvref_t<ViewType>>::type;
    static constexpr Scope scope = Scoped::scope;
    static constexpr ReduceOp reduce = computeReduce();
    static constexpr ReduceType reduceType = inferReduceType<std::remove_cvref_t<ViewType>>();

    static ArgDesc desc() {
        return {.access = access,
                .scope = scope,
                .reduce = reduce,
                .reduceType = reduceType,
                .typeKey = Lattice::typeKey<LogicalType>(),
                .typeName = Lattice::typeName<LogicalType>()};
    }
};

} // namespace Detail

template<class Sig>
struct SignatureTraits;

template<class... Args>
struct SignatureTraits<void(Args...)> {
    static constexpr size_t arity = sizeof...(Args);

    static std::vector<ArgDesc> args() { return {Detail::ParseArg<Args>::desc()...}; }
};

/// Извлекает каноническую сигнатуру из свободной функции `void(Pass&, Args...)`.
template<class FnPtr>
struct KernelTraits;

template<class Pass, class... Args>
struct KernelTraits<void (*)(Pass&, Args...)> {
    using PassType = std::remove_cvref_t<Pass>;
    using Signature = void(Args...);
    static std::vector<ArgDesc> args() { return SignatureTraits<Signature>::args(); }
};

} // namespace Compute
