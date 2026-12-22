#include <lattice-test/Tests.hpp>
#include <array>
#include <atomic>
#include <chrono>
#include <data/Array.hpp>
#include <data/Cpu.hpp>
#include <deque>
#include <geometry/Mesh.hpp>
#include <parallelcpu/Execute.hpp>
#include <stdexcept>
#include <thread>
#include <transfer/Input.hpp>
#include <transfer/Replica.hpp>
#include <transfercpu/Domain.hpp>

namespace {
using Array = Data::Array<float>;
using Parallel::Access;
using Parallel::Dependency;
using Parallel::Region;
using Parallel::Cpu::Status;

class Inline final : public Transfer::ExecutorAPI {
public:
    bool post(std::function<void()> task) override {
        task();
        return true;
    }
};

template<class F>
void rejects(F&& action) {
    bool failed = false;
    try {
        action();
    } catch (const std::exception&) { failed = true; }
    REQUIRE(failed);
}
Transfer::Snapshot fill(Array& data, Transfer::DomainAPI& domain, float value, Async::Completion done = {}) {
    auto write = data.write(domain);
    REQUIRE(write.has_value());
    std::ranges::fill(Data::Cpu::write<float>(*write).values(), value);
    return data.publish(std::move(*write), std::move(done));
}
Access outputAccess(Array& output) {
    return Access::write(output.source().dataset(), output.layout().schema, Region::whole(output.size()));
}
struct Sum {
    std::span<const float> a, b;
    std::span<float> c;
    void operator()(size_t begin, size_t end) const {
        for (size_t i = begin; i < end; ++i) c[i] = a[i] + b[i];
    }
};
struct BindSum {
    size_t size;
    Sum operator()(std::span<const Transfer::ReadLease> inputs, Transfer::WriteLease& output) const {
        if (inputs.size() != 2) throw std::runtime_error("sum needs two inputs");
        auto a = Data::Cpu::read<float>(inputs[0]).values();
        auto b = Data::Cpu::read<float>(inputs[1]).values();
        auto c = Data::Cpu::write<float>(output).values();
        if (a.size() != size || b.size() != size || c.size() != size) throw std::runtime_error("sum shape mismatch");
        return {a, b, c};
    }
};

TEST(Parallel_regionsMappingAndConflicts, Lattice::Fixture) {
    const Transfer::DatasetId id{72, 1};
    auto left = Access::write(id, 1, Region::range(10, 0, 5));
    auto right = Access::write(id, 1, Region::range(10, 5, 5));
    std::array writers{left, right};
    Parallel::validateConcurrentWrites(writers);
    REQUIRE(!left.conflicts(right));
    REQUIRE(left.conflicts(Access::write(id, 1, Region::range(10, 4, 1))));
    REQUIRE(left.conflicts(Access::write(id, 1, Region::unknown(10))));
    REQUIRE(left.conflicts(Access::write(id, 2, Region::range(10, 5, 5))));
    REQUIRE(!left.conflicts(Access::write({72, 2}, 1, Region::whole(10))));
    REQUIRE(!left.conflicts(Access::write(id, 1, Region::range(10, 5, 0))));
    rejects([&] {
        std::array bad{left, left};
        Parallel::validateConcurrentWrites(bad);
    });
    rejects([] { Region::range(10, 11, 0); });
    rejects([] { Region::range(10, 5, UINT64_MAX); });
    auto bytes = Data::ArrayView<float>::byteRange(10, 5, 5);
    REQUIRE((bytes == Transfer::ByteRange{20, 20}));
    REQUIRE((Data::ArrayView<float>::byteRange(10, 10, 0) == Transfer::ByteRange{40, 0}));
    rejects([] { Data::ArrayView<float>::byteRange(10, 9, 2); });
    rejects([] { Data::ArrayView<float>::byteRange(SIZE_MAX, 0, 0); });
}

TEST(Parallel_exactAccessUsesExistingReplicaAndRejectsLatest, Lattice::Fixture) {
    Inline executor;
    Transfer::Cpu::Domain host{{1}, executor};
    Array data{Transfer::uniqueDataset(), 8};
    auto first = fill(data, host, 1);
    Dependency exact{first, Region::whole(8)};
    auto next = fill(data, host, 2);
    Transfer::Replica replica{data.source().dataset(), host.provider().domain()};
    REQUIRE(replica.publish(first) == Transfer::Replica::Result::Published);
    auto read = replica.read();
    exact.access().validate(*read);
    auto rw = Access::readWrite(first, Region::range(8, 2, 3));
    rw.validate(*read);
    REQUIRE(rw.conflicts(exact.access()));
    REQUIRE(!exact.access().conflicts(Access::read(first, Region::whole(8))));
    replica.publish(next);
    rejects([&] { exact.access().validate(*replica.read()); });
    rejects([&] { exact.acquire(next); });
    REQUIRE(Data::Cpu::read<float>(*read).values()[0] == 1);
}

TEST(Parallel_sumWaitsForInputsAndPublishesAfterAllParts, Lattice::Fixture) {
    Inline executor;
    Transfer::Cpu::Domain host{{1}, executor};
    Array a{Transfer::uniqueDataset(), 1025}, b{Transfer::uniqueDataset(), 1025},
        c{Transfer::uniqueDataset(), 1025, {.buffers = 3}};
    auto old = fill(c, host, -1);
    Async::CompletionSource producer;
    std::array inputs{Dependency{fill(a, host, 2, producer.completion()), Region::whole(a.size())},
                      Dependency{fill(b, host, 3), Region::whole(b.size())}};
    Tasks::Pool pool{4};
    bool bound = false;
    auto binder = [&](auto reads, auto& write) {
        bound = true;
        return BindSum{c.size()}(reads, write);
    };
    auto run = [&] { return Parallel::Cpu::execute(pool, 4, c.versions(), host, outputAccess(c), inputs, binder); };
    REQUIRE(run().status == Status::WaitingInputs && !bound);
    REQUIRE(c.read()->stamp() == old.stamp());
    producer.succeed();
    std::atomic<size_t> visited{0};
    auto result =
        Parallel::Cpu::execute(pool, 4, c.versions(), host, outputAccess(c), inputs, [&](auto reads, auto& write) {
            auto kernel = BindSum{c.size()}(reads, write);
            return [&, kernel](size_t begin, size_t end) {
                if (c.source().latest()->stamp() != old.stamp())
                    throw std::runtime_error("premature output publication");
                kernel(begin, end);
                visited.fetch_add(end - begin);
            };
        });
    REQUIRE(result.status == Status::Published && visited == c.size());
    REQUIRE(c.read()->stamp() == result.snapshot->stamp());
    for (auto v : Data::Cpu::read<float>(*c.read()).values()) REQUIRE(v == 5);
    auto oldRead = old.read();
    REQUIRE(Data::Cpu::read<float>(oldRead).values()[0] == -1);
    std::array inPlace{Dependency{*result.snapshot, Region::whole(c.size())}, inputs[0]};
    auto replaced = Parallel::Cpu::execute(pool, 4, c.versions(), host, outputAccess(c), inPlace, BindSum{c.size()});
    REQUIRE(replaced.status == Status::Published);
    for (auto v : Data::Cpu::read<float>(*c.read()).values()) REQUIRE(v == 7);
    auto previous = result.snapshot->read();
    REQUIRE(Data::Cpu::read<float>(previous).values()[0] == 5);
}

TEST(Parallel_failedProducerOrWorkerNeverReplacesOutput, Lattice::Fixture) {
    Inline executor;
    Transfer::Cpu::Domain host{{1}, executor};
    Array a{Transfer::uniqueDataset(), 1025}, b{Transfer::uniqueDataset(), 1025}, c{Transfer::uniqueDataset(), 1025};
    auto old = fill(c, host, 9);
    Async::CompletionSource bad, waiting;
    std::array pending{Dependency{fill(a, host, 1, waiting.completion()), Region::whole(a.size())},
                       Dependency{fill(b, host, 2, bad.completion()), Region::whole(b.size())}};
    bad.fail(std::make_exception_ptr(std::runtime_error("producer failed")));
    Tasks::Pool pool{4};
    rejects([&] { Parallel::Cpu::execute(pool, 4, c.versions(), host, outputAccess(c), pending, BindSum{c.size()}); });
    REQUIRE(c.read()->stamp() == old.stamp());
    waiting.succeed();
    std::array ready{Dependency{fill(a, host, 1), Region::whole(a.size())}};
    std::atomic<int> running{0};
    rejects([&] {
        Parallel::Cpu::execute(pool, 4, c.versions(), host, outputAccess(c), ready, [&](auto, auto& output) {
            auto values = Data::Cpu::write<float>(output).values();
            return [&, values](size_t begin, size_t end) {
                ++running;
                for (size_t i = begin; i < end; ++i) values[i] = 100;
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                --running;
                if (begin == 0) throw std::runtime_error("kernel failed");
            };
        });
    });
    REQUIRE(running == 0, "no part runs once the failure reaches the caller");
    REQUIRE((c.read()->stamp() == old.stamp() && Data::Cpu::read<float>(*c.read()).values()[0] == 9));
    REQUIRE(c.write(host).has_value(), "abandoned private output returns to the existing pool");
}

TEST(Parallel_outputBackpressureAndEmptyOperation, Lattice::Fixture) {
    Inline executor;
    Transfer::Cpu::Domain host{{1}, executor};
    Array c{Transfer::uniqueDataset(), 0, {.buffers = 1}};
    auto held = c.write(host);
    Tasks::Pool pool{1};
    bool ran = false;
    auto bind = [&](auto, auto& output) {
        REQUIRE(Data::Cpu::write<float>(output).size() == 0);
        return [&](size_t, size_t) { ran = true; };
    };
    REQUIRE(Parallel::Cpu::execute(pool, 1, c.versions(), host, outputAccess(c), {}, bind).status ==
            Status::Backpressure);
    held.reset();
    REQUIRE(Parallel::Cpu::execute(pool, 1, c.versions(), host, outputAccess(c), {}, bind).status == Status::Published);
    REQUIRE(Data::Cpu::read<float>(*c.read()).values().empty() && !ran);
    rejects([&] {
        Parallel::Cpu::execute(pool, 1, c.versions(), host, Access::write({7, 1}, c.layout().schema, Region::whole(0)),
                               {}, bind);
    });
}

class Deferred final : public Transfer::ExecutorAPI, public Transfer::ServeAPI {
public:
    bool post(std::function<void()> work) override {
        queue.push_back(std::move(work));
        return true;
    }
    void serve() override {
        while (!queue.empty()) {
            auto work = std::move(queue.front());
            queue.pop_front();
            work();
        }
    }

private:
    std::deque<std::function<void()>> queue;
};
TEST(Parallel_exactDependencyAcceptsDelayedCpuDelivery, Lattice::Fixture) {
    Inline executor;
    Transfer::Cpu::Domain host{{1}, executor};
    Array a{Transfer::uniqueDataset(), 17}, b{Transfer::uniqueDataset(), 17}, c{Transfer::uniqueDataset(), 17};
    Deferred queue;
    Transfer::Cpu::Domain domain{{2}, queue, &queue};
    Transfer::Input delivered{a.source(), domain};
    Async::CompletionSource producer;
    auto first = fill(a, host, 4, producer.completion());
    Dependency exact{first, Region::whole(a.size())};
    REQUIRE(!delivered.read());
    producer.succeed();
    REQUIRE(!delivered.read());
    domain.serve();
    auto read = delivered.read();
    REQUIRE(read && read->storage().domain() == domain.provider().domain());
    auto accepted = exact.acquire(read->snapshot());
    REQUIRE(accepted && accepted->stamp() == first.stamp());
    Tasks::Pool pool{2};
    {
        std::array inputs{Dependency{read->snapshot(), Region::whole(a.size())},
                          Dependency{fill(b, host, 6), Region::whole(b.size())}};
        REQUIRE(
            Parallel::Cpu::execute(pool, 2, c.versions(), host, outputAccess(c), inputs, BindSum{c.size()}).status ==
            Status::Published);
        REQUIRE(Data::Cpu::read<float>(*c.read()).values()[16] == 10);
        fill(a, host, 20);
        domain.serve();
        rejects([&] { exact.acquire(delivered.read()->snapshot()); });
    }
    read.reset();
    accepted.reset();
    delivered.close();
    REQUIRE(delivered.idle());
    domain.close();
    domain.drain().requireReady();
}
} // namespace

namespace {
TEST(Parallel_domainMeshUsesTheSameExecutionContract, Lattice::Fixture) {
    using Vertex = std::array<float, 3>;
    using Mesh = Geometry::Mesh<Vertex>;
    using Format = Geometry::MeshFormat<Vertex>;
    Transfer::Cpu::Provider host{{1}};
    Mesh input{Transfer::uniqueDataset(), host, 3, 3}, output{Transfer::uniqueDataset(), host, 3, 3};
    auto first = input.write(3, 3);
    auto initial = first->view();
    for (size_t i = 0; i < 3; ++i) {
        initial.vertices()[i] = {float(i), 2, 3};
        initial.indices()[i] = uint32_t(i);
    }
    auto snapshot = first->publish();
    std::array dependencies{Dependency{snapshot, Region::whole(3)}};
    auto declaration = Access::write(output.source().dataset(), Format::schema(), Region::whole(3));
    struct Translate {
        Geometry::MeshView<const Vertex, const uint32_t> input;
        Geometry::MeshView<Vertex> output;
        void operator()(size_t begin, size_t end) const {
            for (size_t i = begin; i < end; ++i) {
                output.vertices()[i] = input.vertices()[i];
                output.vertices()[i][0] += 10;
            }
        }
        void validate() const { output.validateIndices(); }
    };
    Tasks::Pool pool{2};
    auto binder = [&](auto reads, Transfer::WriteLease& write) {
        auto source =
            Geometry::MeshView<const Vertex, const uint32_t>::fromBytes(Transfer::Cpu::map(reads[0]), Format::schema());
        source.validateIndices();
        auto bytes = Transfer::Cpu::map(write);
        const auto header = Format::header(3, 3, 3, 3, source.topology());
        std::memset(bytes.data(), 0, bytes.size());
        std::memcpy(bytes.data(), &header, sizeof(header));
        auto target = Geometry::MeshView<Vertex>::fromBytes(bytes, Format::schema());
        std::ranges::copy(source.indices(), target.indices().begin());
        return Translate{source, target};
    };
    auto result = Parallel::Cpu::execute(pool, 2, output.source(), declaration, dependencies, binder);
    REQUIRE(result.status == Status::Published);
    auto read = output.read();
    REQUIRE(read->view().vertices()[2][0] == 12 && read->view().indices()[2] == 2);
    const auto old = read->stamp();
    rejects([&] {
        Parallel::Cpu::execute(pool, 2, output.source(), declaration, dependencies, [&](auto reads, auto& write) {
            auto bound = binder(reads, write);
            bound.output.indices()[0] = 3;
            return bound;
        });
    });
    REQUIRE(output.read()->stamp() == old, "failed domain validation never publishes invalid geometry");
}

TEST(Parallel_opaqueInputDoesNotGainImplicitCpuAccess, Lattice::Fixture) {
    class Opaque final : public Transfer::StorageAPI {
    public:
        explicit Opaque(Transfer::Layout layout) : StorageAPI({99}, layout) {}
    };
    Inline executor;
    Transfer::Cpu::Domain host{{1}, executor};
    Array b{Transfer::uniqueDataset(), 8}, c{Transfer::uniqueDataset(), 8};
    Transfer::Source device{Transfer::uniqueDataset()};
    Async::CompletionSource produced;
    auto remote = device.publish(Transfer::WriteLease{std::make_unique<Opaque>(Array::layout(8))},
                                 Transfer::Changes::full(), produced.completion());
    std::array inputs{Dependency{remote, Region::whole(8)}, Dependency{fill(b, host, 2), Region::whole(8)}};
    Tasks::Pool pool{1};
    REQUIRE(Parallel::Cpu::execute(pool, 1, c.versions(), host, outputAccess(c), inputs, BindSum{8}).status ==
            Status::WaitingInputs);
    produced.succeed();
    rejects([&] { Parallel::Cpu::execute(pool, 1, c.versions(), host, outputAccess(c), inputs, BindSum{8}); });
    REQUIRE(!c.read(), "native backend access must be established explicitly, no hidden readback");
}
} // namespace

namespace {
TEST(Parallel_executorRejectsUnsupportedOrInvalidOutputBeforePublication, Lattice::Fixture) {
    Inline executor;
    Transfer::Cpu::Domain host{{1}, executor};
    Array output{Transfer::uniqueDataset(), 8};
    auto previous = fill(output, host, 1);
    Tasks::Pool pool{1};
    auto bind = [](auto, auto& write) {
        auto values = Data::Cpu::write<float>(write).values();
        return [values](size_t begin, size_t end) {
            for (size_t i = begin; i < end; ++i) values[i] = 2;
        };
    };
    const auto id = output.source().dataset();
    const auto schema = output.layout().schema;
    rejects([&] {
        Parallel::Cpu::execute(pool, 1, output.versions(), host, Access::write(id, schema, Region::range(8, 0, 4)), {},
                               bind);
    });
    rejects([&] {
        Parallel::Cpu::execute(pool, 1, output.versions(), host, Access::write(id, schema, Region::unknown(8)), {},
                               bind);
    });
    rejects([&] {
        Parallel::Cpu::execute(pool, 1, output.versions(), host, Access::write(id, schema + 1, Region::whole(8)), {},
                               bind);
    });
    rejects([&] {
        Parallel::Cpu::execute(pool, 1, output.versions(), host, Access::readWrite(previous, Region::whole(8)), {},
                               bind);
    });
    REQUIRE(output.read()->stamp() == previous.stamp());
    output.close();
    rejects([&] { Parallel::Cpu::execute(pool, 1, output.versions(), host, outputAccess(output), {}, bind); });
}
} // namespace
