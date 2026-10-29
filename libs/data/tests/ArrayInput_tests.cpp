#include <lattice-test/Tests.hpp>
#include <data/ArrayInput.hpp>
#include <transfercpu/Domain.hpp>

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

class Queued final : public Transfer::ExecutorAPI, public Transfer::ProgressAPI {
public:
    bool post(std::function<void()> task) override {
        tasks.push_back(std::move(task));
        return true;
    }
    void progress() override {
        while (!tasks.empty()) {
            auto task = std::move(tasks.front());
            tasks.pop_front();
            task();
        }
    }

private:
    std::deque<std::function<void()>> tasks;
};

// Deterministic physical completion, independent of queued delivery. Production
// supplies its domain/transport; ArrayInput does not know how either copies bytes.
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
    Transfer::Completion drain() const override { return drained.completion(); }

    std::unique_ptr<Transfer::OperationSource> pending;
    size_t starts = 0;

private:
    Transfer::Cpu::Transport cpu;
    Transfer::CompletionSource drained;
    bool closed = false;
};

class ControlledDomain final : public Transfer::DomainAPI {
public:
    Transfer::StorageProviderAPI& provider() override { return memory; }
    Transfer::TransportAPI& transport() override { return copies; }
    Transfer::ExecutorAPI& executor() override { return queue; }
    void progress() override { queue.progress(); }

    Transfer::Cpu::Provider memory{Other};
    Delayed copies;
    Queued queue;
};

Transfer::Stamp publish(Array& array, Coordinate value, Transfer::Completion produced = {}) {
    auto write = array.tryWrite();
    REQUIRE(write.has_value());
    std::ranges::fill(write->values(), value);
    return write->publish({}, std::move(produced)).stamp();
}

TEST(Data_arrayInputCopiesBetweenCpuDomains, Lattice::Fixture) {
    Transfer::Cpu::Provider host{Host};
    Queued queue;
    Transfer::Cpu::Domain consumer{Other, queue, &queue};
    Array array{{53, 1}, host, 2};
    Input input{array, consumer};
    REQUIRE(!input.tryRead());
    const auto first = publish(array, First);
    REQUIRE(!input.tryRead(), "publication alone does not run the consumer's queued delivery");
    consumer.progress();
    auto old = input.tryRead();
    REQUIRE(old && old->stamp() == first && old->domain() == Other);
    REQUIRE(old->values().data() != array.tryRead()->values().data(), "different CPU domains use separate storage");
    REQUIRE(old->values()[1] == First);

    Transfer::CompletionSource produced;
    const auto second = publish(array, Second, produced.completion());
    consumer.progress();
    REQUIRE(input.tryRead()->stamp() == first, "the last delivered version survives a pending producer");
    produced.succeed();
    REQUIRE(input.tryRead()->stamp() == first, "completion still waits for the consumer executor");
    consumer.progress();
    auto latest = input.tryRead();
    REQUIRE(latest && latest->stamp() == second && latest->values()[1] == Second);
    REQUIRE(old->values()[1] == First, "a new delivery cannot overwrite an old reader");
    REQUIRE(input.stats().copiedBytes == 2 * Array::layout(2).bytes);
    input.close();
    REQUIRE(!input.tryRead() && !input.idle());
    latest.reset();
    old.reset();
    REQUIRE(input.idle());
    consumer.close();
    consumer.drain().requireReady();
}

TEST(Data_arrayInputAliasesLocalStorage, Lattice::Fixture) {
    Queued queue;
    Transfer::Cpu::Domain host{Host, queue, &queue};
    Array array{{53, 2}, host.provider(), 1};
    Input input{array, host};
    const auto stamp = publish(array, First);
    host.progress();
    auto local = array.tryRead();
    auto delivered = input.tryRead();
    REQUIRE(delivered && delivered->stamp() == stamp && delivered->domain() == Host);
    REQUIRE(delivered->values().data() == local->values().data());
    REQUIRE(input.stats().copiedBytes == 0 && input.stats().logicalBytes == 0);
    input.close();
    REQUIRE(!input.idle());
    delivered.reset();
    REQUIRE(input.idle(), "a direct Array reader is independent of Input's readers");
    host.close();
    host.drain().requireReady();
}

TEST(Data_arrayInputKeepsOldVersionDuringCopyAndBackpressure, Lattice::Fixture) {
    Transfer::Cpu::Provider host{Host};
    ControlledDomain consumer;
    Array array{{53, 3}, host, 1};
    Input input{array, consumer, {.destination = {.buffers = 2}}};
    const auto first = publish(array, First);
    consumer.progress();
    REQUIRE(consumer.copies.pending && !input.tryRead());
    consumer.copies.finish();
    consumer.progress();
    auto old = input.tryRead();
    const auto second = publish(array, Second);
    consumer.progress();
    REQUIRE(consumer.copies.pending && input.tryRead()->stamp() == first);
    consumer.copies.finish();
    consumer.progress();
    REQUIRE(input.tryRead()->stamp() == second && input.tryRead()->values()[0] == Second);
    const auto third = publish(array, Third);
    consumer.progress();
    REQUIRE(!consumer.copies.pending && consumer.copies.starts == 2, "both destination buffers are pinned");
    REQUIRE(old->values()[0] == First && input.tryRead()->stamp() == second);
    old.reset();
    consumer.progress();
    REQUIRE(consumer.copies.pending && consumer.copies.starts == 3);
    consumer.copies.finish();
    consumer.progress();
    REQUIRE(input.tryRead()->stamp() == third && input.tryRead()->values()[0] == Third);
    input.close();
    REQUIRE(input.idle());
    consumer.copies.close();
    consumer.copies.drain().requireReady();
}

TEST(Data_arrayInputCloseRetainsCopyAndConsumerUntilCompletion, Lattice::Fixture) {
    Transfer::Cpu::Provider host{Host};
    ControlledDomain consumer;
    Array array{{53, 4}, host, 1, {.buffers = 1}};
    Input input{array, consumer};
    publish(array, First);
    consumer.progress();
    consumer.copies.finish();
    consumer.progress();
    auto read = input.tryRead();
    const auto span = read->values();
    Transfer::CompletionSource consumed;
    read->releaseAfter(consumed.completion());
    read.reset();
    publish(array, Second);
    consumer.progress();
    REQUIRE(consumer.copies.pending);
    input.close();
    REQUIRE(!input.tryRead() && !input.idle());
    REQUIRE(!array.tryWrite(), "closing Input cannot release the source of a physical copy");
    consumer.copies.finish();
    REQUIRE(!input.idle(), "the copy drained but consumption of an older Input reader is still pending");
    REQUIRE(span[0] == First);
    consumed.succeed();
    REQUIRE(input.idle());
    REQUIRE(array.tryWrite().has_value(), "physical copy completion releases the source pin");
    consumer.copies.close();
    consumer.copies.drain().requireReady();
}

TEST(Data_arrayInputReportsFailureAndChecksDeliveredSchema, Lattice::Fixture) {
    Transfer::Cpu::Provider host{Host};
    ControlledDomain consumer;
    Array array{{53, 5}, host, 1};
    Input input{array, consumer};
    const auto first = publish(array, First);
    consumer.progress();
    consumer.copies.finish();
    consumer.progress();
    publish(array, Second);
    consumer.progress();
    consumer.copies.finish(true);
    consumer.progress();
    REQUIRE(input.error() && input.tryRead()->stamp() == first && input.tryRead()->values()[0] == First);
    input.close();
    REQUIRE(input.idle());

    Data::Array<uint32_t> wrong{{53, 6}, host, 1};
    Data::ArrayInput<Coordinate> checked{wrong.source(), consumer};
    auto wrongWrite = wrong.tryWrite();
    wrongWrite->values()[0] = 42;
    wrongWrite->publish();
    consumer.progress();
    consumer.copies.finish();
    consumer.progress();
    bool rejected = false;
    try {
        (void)checked.tryRead();
    } catch (const Lattice::ExceptionBase&) { rejected = true; }
    REQUIRE(rejected, "a ready transfer is not proof of a compatible typed layout");
    checked.close();
    REQUIRE(checked.idle());
    consumer.copies.close();
    consumer.copies.drain().requireReady();
}

}
