#ifdef DATA_GPU
#include <lattice-test/Tests.hpp>
#include <chrono>
#include <cstring>
#include <data-cpu/Cpu.hpp>
#include <data/Table.hpp>
#include <data-wgpu/Wgpu.hpp>
#include <thread>
#include <transfer-cpu/Domain.hpp>
#include <transfer-wgpu/Domain.hpp>

namespace {

struct Vel {
    // clang-format off
    struct X { using type = float; static constexpr std::string_view name = "vx"; };
    struct Y { using type = float; static constexpr std::string_view name = "vy"; };
    struct Z { using type = float; static constexpr std::string_view name = "vz"; };
    // clang-format on
    using Columns = std::tuple<X, Y, Z>;
};

struct Kind { using type = uint8_t; };
struct Mixed { using Columns = std::tuple<Vel::X, Kind>; };

class Inline final : public Transfer::ExecutorAPI {
public:
    bool post(std::function<void()> task) override {
        task();
        return true;
    }
};

} // namespace

// A field written on the CPU reaches the GPU as one buffer: one binding, columns at their offsets,
// including heterogeneous column types.
TEST(Data_parts_field_on_the_gpu, Lattice::Fixture) {
    ::Wgpu::Instance instance;
    std::unique_ptr<::Wgpu::Device> device;
    try {
        device = std::make_unique<::Wgpu::Device>(instance);
    } catch (const std::exception& error) { SKIP(error.what()); }
    const auto errors = ::Wgpu::errorCount();
    {
        Inline executor;
        Transfer::Cpu::Domain host{{1}, executor};
        Transfer::Wgpu::Domain gpu{{2}, *device, executor};
        Data::Table atoms{{.parts = 1, .capacity = 64}};
        atoms.add<Vel>();
        atoms.add<Mixed>();
        atoms.setRows(0, 64);

        auto& vel = atoms.field<Vel>(0);
        auto write = vel.write(host);
        const auto columns = Data::Cpu::write<Vel>(*write, 64);
        std::ranges::fill(columns.column<Vel::Z>(), 1.0f);
        const auto delivery = vel.read(vel.publish(std::move(*write)), gpu);

        auto& mixed = atoms.field<Mixed>(0);
        auto mixedWrite = mixed.write(host);
        const auto mixedCols = Data::Cpu::write<Mixed>(*mixedWrite, 64);
        mixedCols.column<Vel::X>()[0] = 2.0f;
        mixedCols.column<Kind>()[0] = 5;
        const auto mixedDelivery = mixed.read(mixed.publish(std::move(*mixedWrite)), gpu);

        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while ((delivery.completion().status() == Transfer::Completion::Status::Pending ||
                mixedDelivery.completion().status() == Transfer::Completion::Status::Pending) &&
               std::chrono::steady_clock::now() < deadline) {
            gpu.serve();
            std::this_thread::yield();
        }
        delivery.completion().requireReady();
        mixedDelivery.completion().requireReady();

        const auto view = Data::Wgpu::read<Vel>(delivery.read(), atoms.rows(0));
        const auto binding = Data::Wgpu::binding(0, view);
        REQUIRE((view.offset<Vel::Y>() == 64 && view.offset<Vel::Z>() == 128 && binding.size == 3 * 64 * 4 &&
                 view.headerOffset() == 3 * 64 * 4 && binding.size <= view.buffer().size()));

        const auto mixedView = Data::Wgpu::read<Mixed>(mixedDelivery.read(), atoms.rows(0));
        const auto mixedBinding = Data::Wgpu::binding(1, mixedView);
        REQUIRE((mixedView.byteOffset<Vel::X>() == 0 && mixedView.byteOffset<Kind>() == 64 * 4 &&
                 mixedView.offset<Kind>() == 64 * 4 && mixedView.dataBytes() == 64 * 5 &&
                 mixedView.headerOffset() == 64 * 5 && mixedBinding.size == 64 * 5 &&
                 mixedBinding.size <= mixedView.buffer().size()));

        atoms.close();
        while (!atoms.idle()) gpu.serve();
        gpu.close();
        host.close();
        while (gpu.drain().status() == Transfer::Completion::Status::Pending) gpu.serve();
    }
    REQUIRE((device->resources().size() == 0 && ::Wgpu::errorCount() == errors));
}

#endif
