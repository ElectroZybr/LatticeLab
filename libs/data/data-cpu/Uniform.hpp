#pragma once

#include <cstring>
#include <span>

#include <data/Uniform.hpp>
#include <lattice-tools/Exception.hpp>
#include <lattice-tools/TypeName.hpp>
#include <transfer/Domain.hpp>
#include <transfer-cpu/Storage.hpp>

namespace Data::Cpu {

/// Лениво публикует новую версию `Uniform<T>` в `hostDomain`, если значение менялось.
template<WgslUniformCompatible T>
void sync(Uniform<T>& uniform, Transfer::DomainAPI& hostDomain) {
    if (!uniform.dirty()) return;
    auto write = uniform.buffer().part(0).write(hostDomain);
    if (!write) throw Lattice::Exception<Uniform<T>>("no free buffer to publish uniform '{}'", Lattice::typeName<T>());
    auto bytes = Transfer::Cpu::map(*write);
    const auto src = uniform.bytes();
    std::memset(bytes.data(), 0, bytes.size());
    std::memcpy(bytes.data(), src.data(), src.size());
    uniform.buffer().part(0).publish(std::move(*write));
    uniform.markSynced();
}

/// Доставляет последнюю опубликованную версию `Uniform<T>` в `hostDomain` и возвращает значение.
template<WgslUniformCompatible T>
T read(Uniform<T>& uniform, Transfer::DomainAPI& hostDomain) {
    const auto latest = uniform.buffer().part(0).source().latest();
    if (!latest) return uniform.value();
    auto delivery = uniform.buffer().part(0).read(*latest, hostDomain);
    delivery.completion().requireReady();
    uniform.loadBytes(Transfer::Cpu::map(delivery.read()));
    return uniform.value();
}

} // namespace Data::Cpu
