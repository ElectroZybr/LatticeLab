#pragma once

#include <cstdint>
#include <string_view>
#include <type_traits>
#include <vector>

#include <lattice-tools/TypeName.hpp>

namespace Compute {

enum class AccessMode : uint8_t { Read, ReadWrite, Write, Reduce };
enum class Scope : uint8_t { Local, Initial, All, Outgoing, Incoming };
enum class ReduceOp : uint8_t { None, Sum, Min, Max };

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

/// Область чтения: все части ресурса.
template<class T>
struct All {
    using ValueType = T;
};

/// Канал обмена: исходящие пакеты части `p → *` по рёбрам `Data::Exchange`.
template<class T>
struct Outgoing {
    using ValueType = T;
};

/// Канал обмена: входящие пакеты части `* → q` по рёбрам `Data::Exchange`.
template<class T>
struct Incoming {
    using ValueType = T;
};

/// Режим записи с нуля (прежняя версия не читается и не копируется).
template<class T>
struct Write {
    using ValueType = T;
    T value;

    explicit Write(T v) : value(std::move(v)) {}
    operator T&() noexcept { return value; }
    operator const T&() const noexcept { return value; }
    T* operator->() noexcept { return &value; }
    const T* operator->() const noexcept { return &value; }
    T& get() noexcept { return value; }
    const T& get() const noexcept { return value; }

    // Прокси для `Data::Cpu::Field` / `Data::Wgpu::Field`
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
    template<class Column>
    auto column()
        requires requires(T& v) { v.template column<Column>(); }
    {
        return value.template column<Column>();
    }
    template<size_t I>
    auto column()
        requires requires(T& v) { v.template column<I>(); }
    {
        return value.template column<I>();
    }
    auto column()
        requires requires(T& v) { v.column(); }
    {
        return value.column();
    }
    auto column(size_t index)
        requires requires(T& v) { v.column(index); }
    {
        return value.column(index);
    }
    auto columns()
        requires requires(T& v) { v.columns(); }
    {
        return value.columns();
    }
};

/// Режим ассоциативно-коммутативной редукции (рантайм инициализирует буфер нейтральным элементом).
template<class T, ReduceOp Op>
struct Reduce {
    using ValueType = T;
    static constexpr ReduceOp op = Op;
    T value;

    explicit Reduce(T v) : value(std::move(v)) {}
    operator T&() noexcept { return value; }
    operator const T&() const noexcept { return value; }
    T* operator->() noexcept { return &value; }
    const T* operator->() const noexcept { return &value; }
    T& get() noexcept { return value; }
    const T& get() const noexcept { return value; }

    auto rows() const
        requires requires(const T& v) { v.rows(); }
    {
        return value.rows();
    }
    auto capacity() const
        requires requires(const T& v) { v.capacity(); }
    {
        return value.capacity();
    }
    template<class Column>
    auto column()
        requires requires(T& v) { v.template column<Column>(); }
    {
        return value.template column<Column>();
    }
    auto column()
        requires requires(T& v) { v.column(); }
    {
        return value.column();
    }
    auto column(size_t index)
        requires requires(T& v) { v.column(index); }
    {
        return value.column(index);
    }
    auto columns()
        requires requires(T& v) { v.columns(); }
    {
        return value.columns();
    }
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
    std::string_view typeKey;
    std::string_view typeName;

    friend bool operator==(const ArgDesc& a, const ArgDesc& b) noexcept {
        return a.access == b.access && a.scope == b.scope && a.reduce == b.reduce && a.typeKey == b.typeKey;
    }
};

/// Точка расширения: снимает бэкенд-обёртку вида (`Data::Cpu::Field<Tag>`, `Data::Wgpu::Field<Tag>`,
/// `Data::Wgpu::Uniform<T>`) до логического типа ресурса.
template<class T>
struct UnwrapView {
    using type = T;
    static constexpr bool isField = false;
    static constexpr bool isUniform = false;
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
    static_assert(!IsWrite<Inner>::value && !IsReduce<Inner>::value, "nested Write/Reduce wrappers are not allowed");
    static_assert(!(computeAccess() == AccessMode::ReadWrite &&
                    (IsInitial<Inner>::value || IsAll<Inner>::value || IsIncoming<Inner>::value)),
                  "Initial/All/Incoming wrappers are read-only; use 'const ...&'");
    static_assert(!(computeAccess() == AccessMode::Read && IsOutgoing<Inner>::value),
                  "Outgoing<T> is write-only; use Write<Outgoing<T>>");

    using Scoped = UnwrapScope<Inner>;
    using ViewType = typename Scoped::type;
    using LogicalType = typename UnwrapView<ViewType>::type;
    static constexpr AccessMode access = computeAccess();
    static constexpr Scope scope = Scoped::scope;
    static constexpr ReduceOp reduce = computeReduce();

    static ArgDesc desc() {
        return {.access = access,
                .scope = scope,
                .reduce = reduce,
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
