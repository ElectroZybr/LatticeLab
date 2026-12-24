#pragma once

#include <atomic>
#include <concepts>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include <data/Array.hpp>
#include <data/Buffer.hpp>
#include <data/Exchange.hpp>
#include <data/Table.hpp>
#include <data/Tensor.hpp>
#include <data/Uniform.hpp>
#include <lattice-tools/Exception.hpp>
#include <lattice-tools/TypeName.hpp>
#include <transfer/Versions.hpp>

#include "Access.hpp"
#include "ExecutorAPI.hpp"

namespace Compute {

/// Политика перераспределения строк `Data::Table` между активными частями при смене `Placement`.
enum class PartitionPolicy : uint8_t { Fixed, Rebalance };

/// Один версионный ресурс (поле таблицы, буфер `Uniform<T>`, `Array<T>`, `Exchange<Packet>` или пользовательский тип).
struct ResourceSlot {
    std::string_view typeKey;
    std::string_view name;
    Data::ResourceRole role = Data::ResourceRole::State;
    size_t parts = 0;
    std::vector<Transfer::Versions*> versions; // размер == parts (или edgeCount для Exchange)
    Data::Table* ownerTable = nullptr;
    Data::Table::FieldId tableField = 0;
    bool autoRebalance = false;
    Data::Buffer* ownerBuffer = nullptr;
    void* ownerObject = nullptr;
    bool isUniform = false;
    bool isArray = false;
    bool isTensor = false;
    size_t (*arraySize)(const void*) = nullptr;
    uint64_t uniformBytes = 0;
    void (*syncHost)(void*, BackendExecutorAPI&) = nullptr;
    void (*markSynced)(void*) = nullptr;
    // Поля для `Data::Exchange<Packet>`:
    bool isExchange = false;
    std::vector<Data::ExchangeEdge> exchangeEdges;
    std::vector<uint64_t*> exchangeActualBytes;
    std::vector<std::vector<uint32_t>> outgoingByPart;
    std::vector<std::vector<uint32_t>> incomingByPart;
};

/// Привязанный ресурс на стороне `Compiled`: хранит токен живости владельца.
struct BoundResource {
    uint64_t id = 0;
    std::shared_ptr<const std::atomic<bool>> alive;
    std::shared_ptr<void> keepAlive;
    std::vector<ResourceSlot> slots;

    bool isAlive() const noexcept { return alive && alive->load(std::memory_order_acquire); }
};

namespace Detail {
template<class T>
struct IsDataUniform : std::false_type {};
template<class U>
struct IsDataUniform<Data::Uniform<U>> : std::true_type {};

template<class T>
struct IsDataExchange : std::false_type {};
template<class P>
struct IsDataExchange<Data::Exchange<P>> : std::true_type {};

template<class T>
struct IsDataTensor : std::false_type {};
template<class U, size_t R>
struct IsDataTensor<Data::Tensor<U, R>> : std::true_type {};
} // namespace Detail

/// Открытый неинтрузивный контракт данных: какие `Transfer::Versions` лежат внутри ресурса `T`.
template<class T>
struct ResourceTraits;

/// Открытый контракт отображения байтов версии в типизированный вид `Backend`.
template<class T, class Backend>
struct ViewTraits;

/// Специализация для нешаблонной `Data::Table` (каждое поле таблицы — отдельный слот).
template<>
struct ResourceTraits<Data::Table> {
    static BoundResource bind(Data::Table& table, PartitionPolicy policy = PartitionPolicy::Fixed) {
        BoundResource bound{.id = table.id(), .alive = table.aliveToken()};
        bound.slots.push_back({.typeKey = Lattice::typeKey<Data::Table>(),
                               .name = "Data::Table",
                               .parts = table.count(),
                               .ownerTable = &table,
                               .autoRebalance = (policy == PartitionPolicy::Rebalance)});
        return bound;
    }
};

/// Специализация для `Data::Array<T>` (1-частный типизированный массив с `relayout` и host-staging).
template<class T>
struct ResourceTraits<Data::Array<T>> {
    static void sync(void* ptr, BackendExecutorAPI& host) {
        auto& array = *static_cast<Data::Array<T>*>(ptr);
        if (!array.dirty()) return;
        const uint64_t rev = array.hostRevision();
        const auto snap = array.snapshot();
        if (!snap || snap->empty()) return;
        if (array.size() != snap->size()) array.relayout(snap->size());
        auto write = array.write(host.memory());
        if (!write) {
            host.serve();
            write = array.write(host.memory());
        }
        if (!write)
            throw Lattice::Exception<Data::Array<T>>("no free buffer to publish array '{}'", Lattice::typeName<T>());
        host.writeBytes(*write, std::as_bytes(std::span(*snap)));
        array.publish(std::move(*write));
        array.markSynced(rev);
    }

    static size_t count(const void* ptr) noexcept { return static_cast<const Data::Array<T>*>(ptr)->size(); }

    static BoundResource bind(Data::Array<T>& array) {
        ResourceSlot slot{.typeKey = Lattice::typeKey<Data::Array<T>>(),
                          .name = Lattice::typeName<T>(),
                          .role = Data::ResourceRole::State,
                          .parts = 1,
                          .versions = {&array.versions()},
                          .ownerObject = &array,
                          .isArray = true,
                          .arraySize = &count,
                          .syncHost = &sync};
        return {.id = array.id(), .alive = array.aliveToken(), .slots = {std::move(slot)}};
    }
};

/// Специализация для `Data::Buffer`.
template<>
struct ResourceTraits<Data::Buffer> {
    static BoundResource bind(Data::Buffer& buffer) {
        ResourceSlot slot{.typeKey = Lattice::typeKey<Data::Buffer>(),
                          .name = "Data::Buffer",
                          .role = buffer.role(),
                          .parts = buffer.parts(),
                          .ownerBuffer = &buffer,
                          .ownerObject = &buffer};
        slot.versions.reserve(buffer.parts());
        for (size_t p = 0; p < buffer.parts(); ++p) slot.versions.push_back(&buffer.part(p));
        return {.id = buffer.id(), .alive = buffer.aliveToken(), .slots = {std::move(slot)}};
    }
};

/// Специализация для `Data::Uniform<T>`.
template<class T>
struct ResourceTraits<Data::Uniform<T>> {
    static void sync(void* ptr, BackendExecutorAPI& host) {
        auto& uniform = *static_cast<Data::Uniform<T>*>(ptr);
        if (!uniform.dirty()) return;
        const uint64_t rev = uniform.hostRevision();
        const T snap = uniform.snapshot();
        auto write = uniform.buffer().part(0).write(host.memory());
        if (!write) {
            host.serve();
            write = uniform.buffer().part(0).write(host.memory());
        }
        if (!write)
            throw Lattice::Exception<Data::Uniform<T>>("no free buffer to publish uniform '{}'",
                                                       Lattice::typeName<T>());
        host.writeBytes(*write, std::as_bytes(std::span{&snap, 1}));
        uniform.buffer().part(0).publish(std::move(*write));
        uniform.markSynced(rev);
    }

    static void markSynced(void* ptr) noexcept { static_cast<Data::Uniform<T>*>(ptr)->markSynced(); }

    static BoundResource bind(Data::Uniform<T>& uniform) {
        ResourceSlot slot{.typeKey = Lattice::typeKey<T>(),
                          .name = Lattice::typeName<T>(),
                          .role = uniform.buffer().role(),
                          .parts = 1,
                          .versions = {&uniform.buffer().part(0)},
                          .ownerBuffer = &uniform.buffer(),
                          .ownerObject = &uniform,
                          .isUniform = true,
                          .uniformBytes = sizeof(T),
                          .syncHost = &sync,
                          .markSynced = &markSynced};
        return {.id = uniform.id(), .alive = uniform.aliveToken(), .slots = {std::move(slot)}};
    }
};

/// Специализация для `Data::Exchange<Packet>`.
template<class Packet>
struct ResourceTraits<Data::Exchange<Packet>> {
    static BoundResource bind(Data::Exchange<Packet>& ex) {
        ResourceSlot slot{.typeKey = Lattice::typeKey<Packet>(),
                          .name = Lattice::typeName<Packet>(),
                          .role = Data::ResourceRole::Transient,
                          .parts = ex.partCount(),
                          .ownerObject = &ex,
                          .isExchange = true,
                          .exchangeEdges = ex.edges()};
        slot.versions.reserve(ex.edgeCount());
        slot.exchangeActualBytes.reserve(ex.edgeCount());
        for (size_t e = 0; e < ex.edgeCount(); ++e) {
            slot.versions.push_back(&ex.version(e));
            slot.exchangeActualBytes.push_back(ex.actualBytesPtr(e));
        }
        slot.outgoingByPart.resize(ex.partCount());
        slot.incomingByPart.resize(ex.partCount());
        for (size_t p = 0; p < ex.partCount(); ++p) {
            const auto out = ex.outgoingEdges(p);
            slot.outgoingByPart[p].assign(out.begin(), out.end());
            const auto in = ex.incomingEdges(p);
            slot.incomingByPart[p].assign(in.begin(), in.end());
        }
        return {.id = ex.id(), .alive = ex.aliveToken(), .slots = {std::move(slot)}};
    }
};

/// Специализация для `Data::Tensor<T, Rank>`.
template<class T, size_t Rank>
struct ResourceTraits<Data::Tensor<T, Rank>> {
    static size_t count(const void* ptr) noexcept { return static_cast<const Data::Tensor<T, Rank>*>(ptr)->elements(); }

    static BoundResource bind(Data::Tensor<T, Rank>& tensor) {
        auto b = ResourceTraits<Data::Buffer>::bind(tensor.buffer());
        b.slots[0].typeKey = Lattice::typeKey<Data::Tensor<T, Rank>>();
        b.slots[0].name = Lattice::typeName<T>();
        b.slots[0].ownerObject = &tensor;
        b.slots[0].isTensor = true;
        b.slots[0].arraySize = &count;
        return b;
    }
};

/// Автоматическая специализация для любого однобуферного типа с `Data::Buffer& buffer()`
/// (`Data::CSR`, `Data::SendLists`, пользовательский `Grid2D` и др.).
template<class T>
    requires(!std::is_same_v<T, Data::Buffer> && !std::is_same_v<T, Data::Table> && !Detail::IsDataUniform<T>::value &&
             !Detail::IsDataExchange<T>::value && !Detail::IsDataTensor<T>::value &&
             requires(T& obj) {
                 { obj.buffer() } -> std::same_as<Data::Buffer&>;
             })
struct ResourceTraits<T> {
    static BoundResource bind(T& obj) {
        auto b = ResourceTraits<Data::Buffer>::bind(obj.buffer());
        b.slots[0].typeKey = Lattice::typeKey<T>();
        b.slots[0].name = Lattice::typeName<T>();
        b.slots[0].ownerObject = &obj;
        return b;
    }
};

} // namespace Compute
