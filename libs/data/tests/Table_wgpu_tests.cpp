#ifdef DATA_GPU
#include <lattice-test/Tests.hpp>
#include <chrono>
#include <datawgpu/FieldView.hpp>
#include <thread>
#include <transfercpu/Domain.hpp>
#include <transferwgpu/Domain.hpp>

namespace {

struct Vel {
    // clang-format off
    struct X { using type = float; static constexpr std::string_view name = "vx"; };
    struct Y { using type = float; static constexpr std::string_view name = "vy"; };
    struct Z { using type = float; static constexpr std::string_view name = "vz"; };
    // clang-format on
    using Columns = std::tuple<X, Y, Z>;
};

class Inline final : public Transfer::ExecutorAPI {
public:
    bool post(std::function<void()> task) override {
        task();
        return true;
    }
};

}

// A field written on the CPU reaches the GPU as one buffer: one binding, columns at their offsets.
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
        atoms.setRows(0, 64);
        auto& vel = atoms.field<Vel>(0);
        auto write = vel.write(host);
        const auto columns = Data::Cpu::write<Vel>(*write, 64);
        std::ranges::fill(columns.column<Vel::Z>(), 1.0f);
        const auto delivery = vel.read(vel.publish(std::move(*write)), gpu);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (delivery.completion().status() == Transfer::Completion::Status::Pending &&
               std::chrono::steady_clock::now() < deadline) {
            gpu.serve();
            std::this_thread::yield();
        }
        delivery.completion().requireReady();
        const auto view = Data::Wgpu::read<Vel>(delivery.read(), atoms.rows(0));
        const auto binding = Data::Wgpu::binding(0, view);
        REQUIRE((view.offset<Vel::Y>() == 64 && view.offset<Vel::Z>() == 128 && binding.size == 3 * 64 * 4 &&
                 binding.size <= view.buffer().size()));
        atoms.close();
        while (!atoms.idle()) gpu.serve();
        gpu.close();
        host.close();
        while (gpu.drain().status() == Transfer::Completion::Status::Pending) gpu.serve();
    }
    REQUIRE((device->resources().size() == 0 && ::Wgpu::errorCount() == errors));
}
#endif
