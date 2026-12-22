#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include <data/Buffer.hpp>
#include <data/Table.hpp>
#include <data/Uniform.hpp>
#include <lattice-tools/Exception.hpp>
#include <lattice-tools/TypeName.hpp>
#include <transfer/Versions.hpp>

#include "Access.hpp"
#include "ExecutorAPI.hpp"

namespace Compute {

/// Один версионный ресурс (например, поле таблицы, буфер `Uniform<T>` или пользовательского `Grid2D`).
struct ResourceSlot {
    std::string_view typeKey;
    std::string_view name;
    Data::ResourceRole role = Data::ResourceRole::State;
    size_t parts = 0;
    std::vector<Transfer::Versions*> versions; // размер == parts
    std::vector<Data::PartMeta>* partMeta = nullptr;
    Data::Table* ownerTable = nullptr;
    Data::Table::FieldId tableField = 0;
    Data::Buffer* ownerBuffer = nullptr;
    bool isUniform = false;
    uint64_t uniformBytes = 0;
    void (*syncUniform)(void*, BackendExecutorAPI&) = nullptr;
    void* uniformObject = nullptr;
};

/// Привязанный ресурс на стороне `Compiled`: хранит токен живости владельца.
struct BoundResource {
    uint64_t id = 0;
    std::shared_ptr<const std::atomic<bool>> alive;
    std::vector<ResourceSlot> slots;

    bool isAlive() const noexcept { return alive && alive->load(std::memory_order_acquire); }
};

/// Открытый неинтрузивный контракт данных: какие `Transfer::Versions` лежат внутри ресурса `T`.
template<class T>
struct ResourceTraits;

/// Открытый контракт отображения байтов версии в типизированный вид `Backend`.
template<class T, class Backend>
struct ViewTraits;

/// Специализация для нешаблонной `Data::Table` (каждое поле таблицы — отдельный слот).
template<>
struct ResourceTraits<Data::Table> {
    static BoundResource bind(Data::Table& table) {
        BoundResource bound{.id = table.id(), .alive = table.aliveToken()};
        // Для `Data::Table` слоты разрешаются лениво по `typeKey` аргумента в момент `compile(...)`.
        // Храним ссылку на таблицу через первый служебный слот для `findByTypeKey`.
        bound.slots.push_back({.typeKey = Lattice::typeKey<Data::Table>(),
                               .name = "Data::Table",
                               .parts = table.count(),
                               .ownerTable = &table});
        return bound;
    }
};

/// Специализация для `Data::Buffer` (пользовательские примитивы вроде `Grid2D` делегируют сюда).
template<>
struct ResourceTraits<Data::Buffer> {
    static BoundResource bind(Data::Buffer& buffer) {
        ResourceSlot slot{.typeKey = Lattice::typeKey<Data::Buffer>(),
                          .name = "Data::Buffer",
                          .role = buffer.role(),
                          .parts = buffer.parts(),
                          .ownerBuffer = &buffer};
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
        auto write = uniform.buffer().part(0).write(host.memory());
        if (!write)
            throw Lattice::Exception<Data::Uniform<T>>("no free buffer to publish uniform '{}'",
                                                       Lattice::typeName<T>());
        host.writeBytes(*write, uniform.bytes());
        uniform.buffer().part(0).publish(std::move(*write));
        uniform.markSynced();
    }

    static BoundResource bind(Data::Uniform<T>& uniform) {
        ResourceSlot slot{.typeKey = Lattice::typeKey<T>(),
                          .name = Lattice::typeName<T>(),
                          .role = uniform.buffer().role(),
                          .parts = 1,
                          .versions = {&uniform.buffer().part(0)},
                          .ownerBuffer = &uniform.buffer(),
                          .isUniform = true,
                          .uniformBytes = sizeof(T),
                          .syncUniform = &sync,
                          .uniformObject = &uniform};
        return {.id = uniform.id(), .alive = uniform.aliveToken(), .slots = {std::move(slot)}};
    }
};

} // namespace Compute
