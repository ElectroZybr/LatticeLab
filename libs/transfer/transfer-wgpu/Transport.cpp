#include "Transport.hpp"
#include "Storage.hpp"
#include <chrono>
#include <transfer-cpu/Storage.hpp>
#include <wgpu/CommandList.hpp>
#include <lattice-tools/Exception.hpp>
#include <algorithm>
#include <array>
#include <atomic>
#include <thread>

namespace Transfer::Wgpu {
using Error = Lattice::Exception<Transport>;
namespace {
using Usage = ::Wgpu::BufferUsage;
bool on(const Storage* storage, ::Wgpu::Device& device, Usage usage) {
    return storage && &storage->device() == &device && ::Wgpu::has(storage->buffer().usage(), usage);
}
RangeSet expanded(const TransferJob& job) {
    std::vector<ByteRange> ranges;
    for (auto range : job.ranges().ranges()) {
        const auto begin = range.offset & ~std::uint64_t{3};
        const auto end = paddedBytes(range.offset + range.size);
        ranges.push_back({begin, end - begin});
    }
    return RangeSet{paddedBytes(job.source().layout().bytes), ranges};
}
}
namespace Detail {
struct Flight {
    Flight(TransferJob job, RangeSet ranges) : work(std::move(job)), ranges(std::move(ranges)) {}
    OperationSource work;
    RangeSet ranges;
    TransferStats stats;
    std::unique_ptr<::Wgpu::Buffer> stage;
    std::uint64_t upload{};
    bool armed{}, readback{};
    std::exception_ptr error;
    // A readback in pieces: each goes over the bus while the host copies the one before.
    bool pieces{}, ended{};
    std::uint64_t issued{};
    std::size_t reading{};
    std::vector<std::unique_ptr<::Wgpu::Buffer>> idle, busy;
};

// Detects calls from two threads at once: the device owner context must serialize them.
// Reentry from the same thread (a completion callback starting new work) is allowed.
struct Serial {
    std::atomic<std::thread::id> owner{};
    int depth{};
};

class Entry {
public:
    explicit Entry(Serial& serial) : serial_(serial) {
        auto expected = std::thread::id{};
        const auto self = std::this_thread::get_id();
        if (!serial_.owner.compare_exchange_strong(expected, self) && expected != self)
            throw Error("GPU transport called from two threads at once; use the device owner context");
        ++serial_.depth;
    }
    ~Entry() {
        if (--serial_.depth == 0) serial_.owner.store({});
    }
    Entry(const Entry&) = delete;
    Entry& operator=(const Entry&) = delete;

private:
    Serial& serial_;
};

inline std::uint64_t elapsedNanoseconds(std::chrono::steady_clock::time_point started) {
    return std::uint64_t(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - started).count());
}

struct TransportState : std::enable_shared_from_this<TransportState> {
    TransportState(::Wgpu::Device& device, Limits limits) : device(device), limits(limits) {
        if (!limits.inFlight) throw Error("GPU transport requires a nonzero in-flight limit");
        active.reserve(limits.inFlight);
        free.reserve(limits.inFlight);
    }
    ::Wgpu::Device& device;
    Limits limits;
    std::vector<std::shared_ptr<Flight>> active;
    std::vector<std::unique_ptr<::Wgpu::Buffer>> free;
    std::uint64_t allocated{}, uploads{}, allocations{}, reuses{};
    std::size_t buffers{};
    bool closed{}, starved{};
    CompletionSource drained;
    std::shared_ptr<CompletionSource> freed; // admission waiters, resolved by the next finish
    Serial serial;
    // Retain native work even if the public transport is destroyed before drain.
    std::shared_ptr<TransportState> keepAlive;

    void makeRoom(std::uint64_t required) {
        if (required > limits.stagingBytes) throw Error("Transfer exceeds the staging byte limit");
        while (!free.empty() && required > limits.stagingBytes - allocated - uploads) {
            allocated -= free.back()->size();
            --buffers;
            free.pop_back();
        }
        if (required > limits.stagingBytes - allocated - uploads) {
            starved = true;
            throw Error("GPU staging budget is occupied by in-flight work");
        }
    }
    std::unique_ptr<::Wgpu::Buffer> acquireStage(std::uint64_t bytes) {
        auto found = std::find_if(free.begin(), free.end(), [=](const auto& b) { return b->size() >= bytes; });
        if (found != free.end()) {
            auto result = std::move(*found);
            free.erase(found);
            ++reuses;
            return result;
        }
        // Old smaller idle buffers are not accumulated across changing packet sizes.
        while (!free.empty()) {
            allocated -= free.back()->size();
            --buffers;
            free.pop_back();
        }
        makeRoom(bytes);
        auto result = std::make_unique<::Wgpu::Buffer>(
            device, ::Wgpu::BufferDesc{.size = static_cast<std::size_t>(bytes),
                                       .usage = Usage::MapRead | Usage::CopyDestination,
                                       .label = "Transfer/readback"});
        allocated += bytes;
        ++buffers;
        ++allocations;
        return result;
    }
    void release(std::unique_ptr<::Wgpu::Buffer> stage) {
        if (closed) {
            allocated -= stage->size();
            --buffers;
        } else
            free.push_back(std::move(stage));
    }
    void finish(const std::shared_ptr<Flight>& flight, std::exception_ptr error) {
        flight->ended = true;
        if (flight->error) error = flight->error;
        if (flight->stage) release(std::move(flight->stage));
        for (auto& stage : flight->idle) release(std::move(stage));
        flight->idle.clear();
        uploads -= flight->upload;
        flight->upload = 0;
        std::erase(active, flight);
        starved = false;
        const auto waiters = std::exchange(freed, nullptr);
        if (flight->work.cancelRequested() && !error)
            error = std::make_exception_ptr(Error("GPU operation cancelled after physical completion"));
        if (error)
            flight->work.fail(error, flight->stats);
        else
            flight->work.succeed(flight->stats);
        if (waiters) waiters->succeed();
        if (closed && active.empty()) drained.succeed();
        if (active.empty()) keepAlive.reset();
    }
    Completion admission() {
        if (closed || active.empty() || (active.size() < limits.inFlight && !starved)) return {};
        if (!freed) freed = std::make_shared<CompletionSource>();
        return freed->completion();
    }
    std::uint64_t chunkBytes() const { return limits.chunkBytes & ~std::uint64_t{3}; }
    // Another staging buffer for a piece, when the budget has room for it; none is no error.
    std::unique_ptr<::Wgpu::Buffer> spareStage(std::uint64_t bytes) {
        const bool room = std::ranges::any_of(free, [=](const auto& b) { return b->size() >= bytes; }) ||
                          (bytes <= limits.stagingBytes && bytes <= limits.stagingBytes - allocated - uploads);
        return room ? acquireStage(bytes) : nullptr;
    }
    // The ranges cut to [begin, begin + size) of their packed bytes: where each part starts in
    // the range, in the pieces, and how long it is.
    template<class Part>
    static void partsOf(const RangeSet& ranges, std::uint64_t begin, std::uint64_t size, Part part) {
        std::uint64_t packed = 0;
        for (auto range : ranges.ranges()) {
            const auto from = std::max(packed, begin);
            const auto to = std::min(packed + range.size, begin + size);
            if (from < to) part(range, from - packed, from - begin, to - from);
            packed += range.size;
        }
    }
    void issuePiece(const std::shared_ptr<Flight>& flight, std::unique_ptr<::Wgpu::Buffer> stage) {
        const auto begin = flight->issued;
        const auto size = std::min(chunkBytes(), flight->ranges.bytes() - begin);
        auto* raw = stage.get();
        flight->busy.push_back(std::move(stage));
        ::Wgpu::CommandList commands{device};
        const auto& source = dynamic_cast<const Storage&>(flight->work.job().source().storage());
        partsOf(flight->ranges, begin, size, [&](ByteRange range, auto inRange, auto inPiece, auto count) {
            commands.copyBuffer(source.buffer(), range.offset + inRange, *raw, inPiece, count);
        });
        commands.submit();
        flight->issued += size;
        ++flight->reading;
        device.mapReadAsync(
            *raw, size,
            [flight, begin, size](std::span<const std::byte> mapped) {
                const auto started = std::chrono::steady_clock::now();
                auto destination = Cpu::map(flight->work.job().destination());
                const auto logical = flight->work.job().source().layout().bytes;
                partsOf(flight->ranges, begin, size, [&](ByteRange range, auto inRange, auto inPiece, auto count) {
                    const auto end = range.offset + inRange + count;
                    const auto kept = end > logical ? count - std::min(count, end - logical) : count;
                    std::copy_n(mapped.begin() + inPiece, kept,
                                destination.begin() + flight->work.job().place(range) + inRange);
                });
                flight->stats.hostCopyNanoseconds += elapsedNanoseconds(started);
            },
            [self = shared_from_this(), flight, raw](std::exception_ptr error) {
                if (error && !flight->error) flight->error = error;
                --flight->reading;
                const auto at = std::ranges::find_if(flight->busy, [=](const auto& b) { return b.get() == raw; });
                flight->idle.push_back(std::move(*at));
                flight->busy.erase(at);
                self->pump(flight);
            });
    }
    void pump(const std::shared_ptr<Flight>& flight) {
        constexpr std::size_t Window = 4;
        if (flight->ended) return;
        try {
            while (!flight->error && !flight->work.cancelRequested() && flight->issued < flight->ranges.bytes() &&
                   flight->reading < Window) {
                std::unique_ptr<::Wgpu::Buffer> stage;
                if (!flight->idle.empty()) {
                    stage = std::move(flight->idle.back());
                    flight->idle.pop_back();
                } else
                    stage = spareStage(chunkBytes());
                if (!stage) break;
                issuePiece(flight, std::move(stage));
            }
        } catch (...) { flight->error = std::current_exception(); }
        if (flight->reading) return;
        if (flight->error || flight->work.cancelRequested() || flight->issued == flight->ranges.bytes())
            finish(flight, {});
    }
    void arm(const std::shared_ptr<Flight>& flight) {
        flight->armed = true;
        try {
            auto self = shared_from_this();
            if (flight->pieces && !flight->error)
                pump(flight);
            else if (flight->readback && !flight->error) {
                device.mapReadAsync(
                    *flight->stage, flight->ranges.bytes(),
                    [flight](std::span<const std::byte> mapped) {
                        const auto started = std::chrono::steady_clock::now();
                        auto destination = Cpu::map(flight->work.job().destination());
                        const auto logical = flight->work.job().source().layout().bytes;
                        std::uint64_t packed = 0;
                        for (auto range : flight->ranges.ranges()) {
                            const auto count = std::min(range.size, logical - range.offset);
                            std::copy_n(mapped.begin() + packed, count,
                                        destination.begin() + flight->work.job().place(range));
                            packed += range.size;
                        }
                        flight->stats.hostCopyNanoseconds = elapsedNanoseconds(started);
                    },
                    [self, flight](std::exception_ptr error) { self->finish(flight, error); });
            } else
                device.onSubmittedWorkDone([self, flight](std::exception_ptr error) { self->finish(flight, error); });
        } catch (...) {
            flight->armed = false;
            throw;
        }
    }
    void close() {
        closed = true;
        for (auto& buffer : free) {
            allocated -= buffer->size();
            --buffers;
        }
        free.clear();
        if (active.empty()) drained.succeed();
    }
};
}
Transport::Transport(::Wgpu::Device& device, Limits limits)
    : state_(std::make_shared<Detail::TransportState>(device, limits)) {}
Transport::~Transport() { state_->close(); }
TransportSupport Transport::inspect(const TransferIntent& intent) const {
    auto& state = *state_;
    Detail::Entry entry{state.serial};
    auto* sourceGpu = dynamic_cast<const Storage*>(&intent.source.storage());
    auto* sourceCpu = dynamic_cast<const Cpu::Storage*>(&intent.source.storage());
    auto* targetGpu = dynamic_cast<const Provider*>(&intent.destination);
    auto* targetCpu = dynamic_cast<const Cpu::Provider*>(&intent.destination);
    const bool gpuTarget =
        targetGpu && &targetGpu->device() == &state.device && ::Wgpu::has(targetGpu->usage(), Usage::CopyDestination);
    const bool gpuSource = on(sourceGpu, state.device, Usage::CopySource);
    const bool alias = targetGpu && &targetGpu->device() == &state.device &&
                       targetGpu->acceptsAlias(intent.source.storage(), intent.requirements);
    const bool canCopy = (sourceCpu && gpuTarget) || (gpuSource && (gpuTarget || targetCpu));
    if (state.closed || intent.requirements || (!canCopy && !alias))
        return {.rejection = "Unsupported GPU direction/device/usage/requirements or closed transport"};
    // Buffer copies move whole 4-byte words: projection parts must start and end on them.
    if (intent.projection)
        for (const auto part : intent.projection->parts())
            if (part.offset % 4 || part.size % 4) return {.rejection = "GPU projection parts must be 4-byte aligned"};
    return {.full = canCopy, .delta = canCopy, .alias = alias && !intent.projection, .rejection = {}};
}
Operation Transport::start(TransferJob job) {
    auto state = state_;
    Detail::Entry entry{state->serial};
    if (state->closed || state->active.size() == state->limits.inFlight)
        throw Error("GPU transport is closed or its in-flight limit is occupied");
    job.source().produced().requireReady();
    if (job.base()) job.base()->produced().requireReady();
    auto* fromGpu = dynamic_cast<const Storage*>(&job.source().storage());
    auto* fromCpu = dynamic_cast<const Cpu::Storage*>(&job.source().storage());
    auto* toGpu = dynamic_cast<Storage*>(&job.destination().storage());
    auto* toCpu = dynamic_cast<Cpu::Storage*>(&job.destination().storage());
    if (!((fromCpu && on(toGpu, state->device, Usage::CopyDestination)) ||
          (on(fromGpu, state->device, Usage::CopySource) &&
           (toCpu || on(toGpu, state->device, Usage::CopyDestination)))))
        throw Error("Incompatible actual GPU transfer resources");
    const Storage* baseGpu = nullptr;
    if (job.base()) {
        if (toGpu) {
            baseGpu = dynamic_cast<const Storage*>(&job.base()->storage());
            if (!on(baseGpu, state->device, Usage::CopySource)) throw Error("Invalid GPU delta base");
        } else if (!dynamic_cast<const Cpu::Storage*>(&job.base()->storage()))
            throw Error("Invalid CPU delta base");
    }
    auto ranges = expanded(job);
    auto flight = std::make_shared<Detail::Flight>(std::move(job), std::move(ranges));
    auto operation = flight->work.operation();
    auto& transfer = flight->work.job();
    const auto logical = transfer.source().layout().bytes;
    // The destination holds the source, or its projection packed: its base is copied whole.
    const auto prepared = transfer.destination().storage().layout().bytes;
    const auto physical = paddedBytes(prepared);
    flight->stats.logicalBytes = transfer.ranges().bytes();
    flight->stats.copiedBytes = flight->ranges.bytes();
    flight->readback = fromGpu && toCpu && flight->ranges.bytes();
    flight->pieces = flight->readback && state->chunkBytes() && flight->ranges.bytes() > state->chunkBytes();
    if (flight->pieces)
        flight->idle.push_back(state->acquireStage(state->chunkBytes()));
    else if (flight->readback)
        flight->stage = state->acquireStage(flight->ranges.bytes());
    if (fromCpu) {
        state->makeRoom(flight->ranges.bytes());
        flight->upload = flight->ranges.bytes();
        state->uploads += flight->upload;
    }
    state->active.push_back(flight);
    state->keepAlive = state;
    bool submitted = false;
    try {
        if (toCpu && transfer.base()) {
            auto base = transfer.base()->read();
            std::ranges::copy(Cpu::map(base), Cpu::map(transfer.destination()).begin());
            flight->stats.preparedBytes = prepared;
        }
        if (!logical || (toCpu && flight->ranges.ranges().empty())) {
            state->finish(flight, {});
            return operation;
        }
        if (fromCpu) {
            // Queue writes happen before the NEXT submit: submit the GPU base copy
            // separately so it cannot overwrite the following CPU patches.
            if (baseGpu) {
                ::Wgpu::CommandList base{state->device};
                base.copyBuffer(baseGpu->buffer(), 0, toGpu->buffer(), 0, physical);
                base.submit();
                submitted = true;
                flight->stats.preparedBytes = physical;
            }
            auto read = transfer.source().read();
            const auto bytes = Cpu::map(read);
            const auto started = std::chrono::steady_clock::now();
            const auto chunk = state->limits.chunkBytes & ~std::uint64_t{3};
            std::uint64_t unsubmitted = 0;
            const auto write = [&](std::uint64_t at, std::span<const std::byte> data) {
                while (!data.empty()) {
                    const auto count = chunk ? std::min<std::uint64_t>(chunk - unsubmitted, data.size()) : data.size();
                    state->device.writeBuffer(toGpu->buffer(), at, data.first(count));
                    at += count;
                    data = data.subspan(count);
                    unsubmitted += count;
                    if (unsubmitted == chunk) {
                        state->device.submitWrites();
                        submitted = true;
                        unsubmitted = 0;
                    }
                }
            };
            for (auto range : flight->ranges.ranges()) {
                const auto end = range.offset + range.size;
                const auto whole = std::min(end, logical & ~std::uint64_t{3});
                const auto at = transfer.place(range);
                if (whole > range.offset) write(at, bytes.subspan(range.offset, whole - range.offset));
                if (end > logical) {
                    std::array<std::byte, 4> tail{};
                    const auto begin = end - 4;
                    std::copy(bytes.begin() + begin, bytes.end(), tail.begin());
                    write(at + (begin - range.offset), tail);
                }
            }
            flight->stats.hostCopyNanoseconds = Detail::elapsedNanoseconds(started);
            state->device.submitWrites();
            submitted = true;
        } else if (!flight->pieces) {
            ::Wgpu::CommandList commands{state->device};
            if (baseGpu) {
                commands.copyBuffer(baseGpu->buffer(), 0, toGpu->buffer(), 0, physical);
                flight->stats.preparedBytes = physical;
            }
            std::uint64_t packed = 0;
            for (auto range : flight->ranges.ranges()) {
                commands.copyBuffer(fromGpu->buffer(), range.offset, toGpu ? toGpu->buffer() : *flight->stage,
                                    toGpu ? transfer.place(range) : packed, range.size);
                packed += range.size;
            }
            commands.submit();
            submitted = true;
        }
        state->arm(flight);
    } catch (...) {
        flight->error = std::current_exception();
        if (submitted) {
            // Keep all pins after a partially submitted failure; progress retries
            // fence registration if allocation of callback state itself failed.
            try {
                state->arm(flight);
            } catch (...) {}
        } else
            state->finish(flight, flight->error);
    }
    return operation;
}
void Transport::serve() {
    auto state = state_;
    Detail::Entry entry{state->serial};
    state->device.serve();
    const auto pending = state->active;
    for (const auto& flight : pending)
        if (!flight->armed) {
            try {
                state->arm(flight);
            } catch (...) { flight->error = std::current_exception(); }
        }
}
void Transport::close() {
    Detail::Entry entry{state_->serial};
    state_->close();
}
Completion Transport::admission() const {
    Detail::Entry entry{state_->serial};
    return state_->admission();
}
Completion Transport::drain() const {
    Detail::Entry entry{state_->serial};
    if (!state_->closed) throw Error("Close GPU transport before drain");
    return state_->drained.completion();
}
Stats Transport::stats() const {
    Detail::Entry entry{state_->serial};
    return {state_->active.size(), state_->buffers, state_->allocated + state_->uploads, state_->allocations,
            state_->reuses};
}
}
