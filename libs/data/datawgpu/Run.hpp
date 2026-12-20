#pragma once

#include <array>
#include <memory>
#include <tuple>
#include <type_traits>

#include <async/Completion.hpp>
#include <transfer/Versions.hpp>
#include <transferwgpu/Storage.hpp>
#include <wgpu/Kernel.hpp>

namespace Data::Wgpu {

/// Ядро над версиями: входы — привязки 0…n−1, выход — n. Входы отдаются (std::move) и держатся
/// до конца работы GPU, выход публикуется, когда GPU закончит; забираются входы уже после записи
/// запуска, так что count можно считать по ним в том же вызове.
template<class... Reads>
::Transfer::Snapshot run(::Wgpu::Kernel& kernel, uint64_t count, ::Transfer::Versions& output,
                         ::Transfer::WriteLease write, Reads&&... reads) {
    static_assert((!std::is_lvalue_reference_v<Reads> && ...), "inputs are given away: std::move(read)");
    ::Wgpu::CommandList commands{kernel.device()};
    uint32_t index = 0;
    const auto bind = [&](auto& lease) {
        return ::Wgpu::Binding{
            .binding = index++, .buffer = &::Transfer::Wgpu::buffer(lease), .size = lease.storage().layout().bytes};
    };
    const std::array bindings{bind(reads)..., bind(write)};
    kernel.record(commands, count, bindings);
    commands.keepAlive(std::make_shared<const std::tuple<std::decay_t<Reads>...>>(std::move(reads)...));
    commands.submit();
    auto produced = std::make_shared<Async::CompletionSource>();
    auto snapshot = output.publish(std::move(write), produced->completion());
    kernel.device().onSubmittedWorkDone([produced](std::exception_ptr error) {
        if (error)
            produced->fail(error);
        else
            produced->succeed();
    });
    return snapshot;
}

} // namespace Data::Wgpu
