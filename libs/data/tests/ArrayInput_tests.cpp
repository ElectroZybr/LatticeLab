#include <lattice-test/Tests.hpp>
#include <data-cpu/Cpu.hpp>
#include <data/Input.hpp>
#include <transfer-cpu/Domain.hpp>

#include <algorithm>
#include <array>
#include <deque>
#include <memory>
#include <optional>

namespace {

using Coordinate = std::array<float, 3>;
using Array = Data::Array<Coordinate>;
using Input = Data::ArrayInput<Coordinate>;
constexpr Transfer::DomainId Host{1}, Other{2};
constexpr Coordinate First{1, 2, 3}, Second{4, 5, 6}, Third{7, 8, 9};

class Queued final : public Transfer::ExecutorAPI, public Transfer::ServeAPI {
public:
    bool post(std::function<void()> task) override {
        tasks.push_back(std::move(task));
        return true;
    }
    void serve() override {
        while (!tasks.empty()) {
            auto task = std::move(tasks.front());
            tasks.pop_front();
            task();
        }
    }

private:
    std::deque<std::function<void()>> tasks;
};

class Delayed final : public Transfer::TransportAPI {
public:
    Transfer::TransportSupport inspect(const Transfer::TransferIntent& intent) const override {
        auto support = cpu.inspect(intent);
        support.delta = false;
        support.alias = false;
        return support;
    }
    Transfer::Operation start(Transfer::TransferJob job) override {
        if (pending) throw Lattice::Exception<Delayed>("Unexpected concurrent copy");
        pending = std::make_unique<Transfer::OperationSource>(std::move(job));
        ++starts;
        return pending->operation();
    }
    void finish(bool fail = false) {
        auto work = std::move(pending);
        if (fail) {
            work->fail(std::make_exception_ptr(Lattice::Exception<Delayed>("Controlled copy failure")));
        } else {
            auto& job = work->job();
            auto read = job.source().read();
            auto from = Transfer::Cpu::map(read);
            auto to = Transfer::Cpu::map(job.destination());
            for (auto range : job.ranges().ranges())
                std::copy_n(from.begin() + range.offset, range.size, to.begin() + range.offset);
            work->succeed({job.ranges().bytes(), job.ranges().bytes(), 0});
        }
        if (closed) drained.succeed();
    }
    void close() override {
        closed = true;
        cpu.close();
        if (!pending) drained.succeed();
    }
    Async::Completion drain() const override { return drained.completion(); }

    std::unique_ptr<Transfer::OperationSource> pending;
    size_t starts = 0;

private:
    Transfer::Cpu::Transport cpu;
    Async::CompletionSource drained;
    bool closed = false;
};

class ControlledDomain final : public Transfer::DomainAPI {
public:
    Transfer::StorageProviderAPI& provider() override { return memory; }
    Transfer::TransportAPI& transport() override { return copies; }
    Transfer::ExecutorAPI& executor() override { return queue; }
    void serve() override { queue.serve(); }

    Transfer::Cpu::Provider memory{Other};
    Delayed copies;
    Queued queue;
};

Transfer::Stamp publish(Array& array, Transfer::DomainAPI& domain, Coordinate value, Async::Completion produced = {}) {
    auto write = array.write(domain);
    REQUIRE(write.has_value());
    std::ranges::fill(Data::Cpu::write<Coordinate>(*write).values(), value);
    return array.publish(std::move(*write), std::move(produced)).stamp();
}

TEST(Data_arrayInputCopiesBetweenCpuDomains, Lattice::Fixture) {
    Queued queue;
    Transfer::Cpu::Domain host{Host, queue, &queue};
    Transfer::Cpu::Domain consumer{Other, queue, &queue};
    Array array{{53, 1}, 2};
    Input input{array, consumer};
    REQUIRE(!input.read());
    const auto first = publish(array, host, First);
    REQUIRE(!input.read(), "publication alone does not run the consumer's queued delivery");
    consumer.serve();
    auto old = input.read();
    REQUIRE(old && old->stamp() == first && old->storage().domain() == Other);
    REQUIRE(Data::Cpu::read<Coordinate>(*old).values().data() !=
                Data::Cpu::read<Coordinate>(*array.read()).values().data(),
            "different CPU domains use separate storage");
    REQUIRE(Data::Cpu::read<Coordinate>(*old).values()[1] == First);

    Async::CompletionSource produced;
    const auto second = publish(array, host, Second, produced.completion());
    consumer.serve();
    REQUIRE(input.read()->stamp() == first, "the last delivered version survives a pending producer");
    produced.succeed();
    REQUIRE(input.read()->stamp() == first, "completion still waits for the consumer executor");
    consumer.serve();
    auto latest = input.read();
    REQUIRE(latest && latest->stamp() == second && Data::Cpu::read<Coordinate>(*latest).values()[1] == Second);
    REQUIRE(Data::Cpu::read<Coordinate>(*old).values()[1] == First, "a new delivery cannot overwrite an old reader");
    REQUIRE(input.stats().copiedBytes == 2 * Array::layout(2).bytes);
    input.close();
    REQUIRE(!input.read() && !input.idle());
    latest.reset();
    old.reset();
    REQUIRE(input.idle());
    array.close();
    consumer.close();
    consumer.drain().requireReady();
    host.close();
    host.drain().requireReady();
}

TEST(Data_arrayInputAliasesLocalStorage, Lattice::Fixture) {
    Queued queue;
    Transfer::Cpu::Domain host{Host, queue, &queue};
    Array array{{53, 2}, 1};
    Input input{array, host};
    const auto stamp = publish(array, host, First);
    host.serve();
    auto local = array.read();
    auto delivered = input.read();
    REQUIRE(delivered && delivered->stamp() == stamp && delivered->storage().domain() == Host);
    REQUIRE(Data::Cpu::read<Coordinate>(*delivered).values().data() ==
            Data::Cpu::read<Coordinate>(*local).values().data());
    REQUIRE(input.stats().copiedBytes == 0 && input.stats().logicalBytes == 0);
    input.close();
    REQUIRE(!input.idle());
    delivered.reset();
    REQUIRE(input.idle(), "a direct Array reader is independent of Input's readers");
    array.close();
    host.close();
    host.drain().requireReady();
}

TEST(Data_arrayInputKeepsOldVersionDuringCopyAndBackpressure, Lattice::Fixture) {
    Queued queue;
    Transfer::Cpu::Domain host{Host, queue, &queue};
    ControlledDomain consumer;
    Array array{{53, 3}, 1};
    Input input{array, consumer, {.destination = {.buffers = 2}}};
    const auto first = publish(array, host, First);
    consumer.serve();
    REQUIRE(consumer.copies.pending && !input.read());
    consumer.copies.finish();
    consumer.serve();
    auto old = input.read();
    const auto second = publish(array, host, Second);
    consumer.serve();
    REQUIRE(consumer.copies.pending && input.read()->stamp() == first);
    consumer.copies.finish();
    consumer.serve();
    REQUIRE(input.read()->stamp() == second && Data::Cpu::read<Coordinate>(*input.read()).values()[0] == Second);
    const auto third = publish(array, host, Third);
    consumer.serve();
    REQUIRE(!consumer.copies.pending && consumer.copies.starts == 2, "both destination buffers are pinned");
    REQUIRE(Data::Cpu::read<Coordinate>(*old).values()[0] == First && input.read()->stamp() == second);
    old.reset();
    consumer.serve();
    REQUIRE(consumer.copies.pending && consumer.copies.starts == 3);
    consumer.copies.finish();
    consumer.serve();
    REQUIRE(input.read()->stamp() == third && Data::Cpu::read<Coordinate>(*input.read()).values()[0] == Third);
    input.close();
    REQUIRE(input.idle());
    array.close();
    consumer.copies.close();
    consumer.copies.drain().requireReady();
    host.close();
    host.drain().requireReady();
}

TEST(Data_arrayInputCloseRetainsCopyAndConsumerUntilCompletion, Lattice::Fixture) {
    Queued queue;
    Transfer::Cpu::Domain host{Host, queue, &queue};
    ControlledDomain consumer;
    Array array{{53, 4}, 1, {.buffers = 1}};
    Input input{array, consumer};
    publish(array, host, First);
    consumer.serve();
    consumer.copies.finish();
    consumer.serve();
    auto read = input.read();
    const auto span = Data::Cpu::read<Coordinate>(*read).values();
    Async::CompletionSource consumed;
    read->releaseAfter(consumed.completion());
    read.reset();
    publish(array, host, Second);
    consumer.serve();
    REQUIRE(consumer.copies.pending);
    input.close();
    REQUIRE(!input.read() && !input.idle());
    REQUIRE(!array.write(host), "closing Input cannot release the source of a physical copy");
    consumer.copies.finish();
    REQUIRE(!input.idle(), "the copy drained but consumption of an older Input reader is still pending");
    REQUIRE(span[0] == First);
    consumed.succeed();
    REQUIRE(input.idle());
    REQUIRE(array.write(host).has_value(), "physical copy completion releases the source pin");
    array.close();
    consumer.copies.close();
    consumer.copies.drain().requireReady();
    host.close();
    host.drain().requireReady();
}

TEST(Data_arrayInputReportsFailureAndChecksDeliveredSchema, Lattice::Fixture) {
    Queued queue;
    Transfer::Cpu::Domain host{Host, queue, &queue};
    ControlledDomain consumer;
    Array array{{53, 5}, 1};
    Input input{array, consumer};
    const auto first = publish(array, host, First);
    consumer.serve();
    consumer.copies.finish();
    consumer.serve();
    publish(array, host, Second);
    consumer.serve();
    consumer.copies.finish(true);
    consumer.serve();
    REQUIRE(input.error() && input.read()->stamp() == first &&
            Data::Cpu::read<Coordinate>(*input.read()).values()[0] == First);
    input.close();
    REQUIRE(input.idle());

    Data::Array<uint32_t> wrong{{53, 6}, 1};
    Data::ArrayInput<Coordinate> checked{wrong.source(), consumer};
    auto wrongWrite = wrong.write(host);
    Data::Cpu::write<uint32_t>(*wrongWrite).values()[0] = 42;
    wrong.publish(std::move(*wrongWrite));
    consumer.serve();
    consumer.copies.finish();
    consumer.serve();
    bool rejected = false;
    try {
        (void)checked.read();
    } catch (const Lattice::ExceptionBase&) { rejected = true; }
    REQUIRE(rejected, "a ready transfer is not proof of a compatible typed layout");
    checked.close();
    REQUIRE(checked.idle());
    wrong.close();
    array.close();
    consumer.copies.close();
    consumer.copies.drain().requireReady();
    host.close();
    host.drain().requireReady();
}

} // namespace
