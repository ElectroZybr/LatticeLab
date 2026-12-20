#ifdef DATA_GPU
#include <lattice-test/Tests.hpp>
#include <chrono>
#include <cstring>
#include <data/TableAdapter.hpp>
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

// The same TableAdapter reads back versions written natively on the GPU and publishes edits
// that the GPU domain receives again via Transfer::Versions.
TEST(Data_table_adapter_reads_and_edits_gpu_field, Lattice::Fixture) {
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
        const auto velId = atoms.add<Vel>({.buffers = 2});
        atoms.setRows(0, 8);
        auto& vel = atoms.field<Vel>(0);
        const auto& schema = atoms.schema(velId);
        {
            std::vector<std::byte> staging(schema.bytes(), std::byte{0});
            const Data::ColumnsView<std::byte> cpu{staging, schema};
            cpu.setRows(8);
            for (size_t i = 0; i < 8; ++i) cpu.column<float>(2)[i] = float(i) + 1.5f;
            auto write = vel.write(gpu);
            REQUIRE(bool(write));
            device->writeBuffer(Transfer::Wgpu::buffer(*write), 0, staging);
            device->flush();
            vel.publish(std::move(*write));
        }

        int written = 0;
        Data::TableAdapter adapter{atoms, host, [&] { ++written; }, [&] { gpu.serve(); }};
        const auto rows = adapter.readRows({.firstRow = 2, .rowCount = 3});
        REQUIRE(rows.size() == 3);
        REQUIRE(rows[0].get<Lattice::Array>()[2].get<double>() == 3.5);
        REQUIRE(rows[2].get<Lattice::Array>()[2].get<double>() == 5.5);

        adapter.set(2, 3, Lattice::Value{19.25});
        REQUIRE(written == 1);
        REQUIRE(adapter.cell(2, 3).get<double>() == 19.25);

        const auto delivery = vel.read(*vel.source().latest(), gpu);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (delivery.completion().status() == Transfer::Completion::Status::Pending &&
               std::chrono::steady_clock::now() < deadline) {
            gpu.serve();
            std::this_thread::yield();
        }
        delivery.completion().requireReady();
        const auto gpuView = Data::Wgpu::read<Vel>(delivery.read(), 8);
        auto& gpuBuf = const_cast<::Wgpu::Buffer&>(gpuView.buffer());
        const auto back =
            device->readBuffer(gpuBuf, gpuView.offset<Vel::Z>() * sizeof(float) + 3 * sizeof(float), sizeof(float));
        float vz = 0.0f;
        std::memcpy(&vz, back.data(), sizeof(float));
        REQUIRE(vz == 19.25f);

        atoms.close();
        while (!atoms.idle()) gpu.serve();
        gpu.close();
        host.close();
        while (gpu.drain().status() == Transfer::Completion::Status::Pending) gpu.serve();
    }
    REQUIRE((device->resources().size() == 0 && ::Wgpu::errorCount() == errors));
}
#endif
