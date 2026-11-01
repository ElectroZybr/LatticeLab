#pragma once

#include <array>
#include <memory>
#include <tuple>
#include <type_traits>
#include <async/Completion.hpp>
#include <wgpu/Kernel.hpp>

#include "ArrayView.hpp"

namespace Data::Wgpu {

/// Привязка вида массива на GPU.
template<class T>
::Wgpu::Binding binding(uint32_t index, const ArrayView<T>& view) {
    return {.binding = index, .buffer = &view.buffer(), .size = view.size_bytes()};
}

/// Ядро над версиями: входы — привязки 0…n−1, выход — n. Входы отдаются (std::move) и держатся
/// до конца работы GPU, выход публикуется, когда GPU закончит; забираются входы уже после записи
/// запуска, так что count можно считать по ним в том же вызове.
template<class Write, class... Reads>
::Transfer::Snapshot run(::Wgpu::Kernel& kernel, uint64_t count, Write& write, Reads&&... reads) {
    static_assert((!std::is_lvalue_reference_v<Reads> && ...), "inputs are given away: std::move(read)");
    ::Wgpu::CommandList commands{kernel.device()};
    uint32_t index = 0;
    const std::array bindings{binding(index++, reads.view())..., binding(index, write.view())};
    kernel.record(commands, count, bindings);
    commands.keepAlive(std::make_shared<const std::tuple<std::decay_t<Reads>...>>(std::move(reads)...));
    commands.submit();
    auto produced = std::make_shared<Async::CompletionSource>();
    auto snapshot = write.publish(::Transfer::Changes::full(), produced->completion());
    kernel.device().onSubmittedWorkDone([produced](std::exception_ptr error) {
        if (error)
            produced->fail(error);
        else
            produced->succeed();
    });
    return snapshot;
}

}
