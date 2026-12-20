#include <Lattice/Composition.hpp>
#include <algorithm>
#include <atomic>
#include <boundariescpu/BoundaryPublisher.hpp>
#include <boundariescpu/Domain.hpp>
#include <boundariescpu/Stages.hpp>
#include <boundariescpu/WallLaws.hpp>
#include <boundarieswgpu/Stages.hpp>
#include <classicmd/AtomData.hpp>
#include <classicmd/Atoms.hpp>
#include <classicmd/FillRegion.hpp>
#include <cstring>
#include <data/Publication.hpp>
#include <data/TableAdapter.hpp>
#include <expected>
#include <forcefieldscpu/Stages.hpp>
#include <forcefieldswgpu/Stages.hpp>
#include <geometry/ShapeSource.hpp>
#include <integrators/Stages.hpp>
#include <integratorswgpu/Stages.hpp>
#include <machine/CpuDevice.hpp>
#include <machinewgpu/GpuDevice.hpp>
#include <mutex>
#include <optional>
#include <parallel/ProgramTables.hpp>
#include <parallelwgpu/Program.hpp>
#include <particledynamics/IntegratorAPI.hpp>
#include <particledynamics/ParticleSource.hpp>
#include <set>
#include <stdexcept>
#include <tasks/Loop.hpp>
#include <tasks/Queue.hpp>
#include <tasks/Team.hpp>
#include <transferwgpu/Storage.hpp>
#include <type_traits>

extern "C" constinit const Lattice::Package lattice_package{
    .id = "ClassicMD",
    .name = "Classical Molecular Dynamics",
    .description = "Classical molecular dynamics simulation: atoms, vessel boundaries, force fields, integrators",
    .author = "ElectroZybr",
    .license = "GPL-3.0-only",
    .homepage = "https://latticelab.dev",
    .version = {1, 0, 0},
    .dependencies = {{.id = "Nodes", .min = {1, 0, 0}}},
    .autoStart = false,
};

namespace {

// Временно, до генераторов: общее число атомов; число частей — по слотам устройств (1 часть на устройство).
constexpr size_t AtomCount = 1000;

using Boundaries::Cpu::Domain;
using Boundaries::Cpu::WallLaws;
using Lattice::ObjectBuild;
using Lattice::Pipeline;
using Lattice::PipelineAPI;
using Lattice::Ref;
using Queue = ObjectBuild<Tasks::Queue>;

Machine::GpuDevice* tryMountGpu(Lattice::NodeBuild& node) {
    try {
        return node.mount<Machine::GpuDevice>().get();
    } catch (...) { return nullptr; }
}

Lattice::ParamResult refusal(const std::string& message) {
    return Lattice::reject(Lattice::ParamError::Invalid, message);
}
Lattice::ParamResult refusal(Geometry::ShapeError& error) {
    return Lattice::reject(Lattice::ParamError::Invalid, error.message, error.begin, error.end,
                           std::move(error.expected));
}

// A setter method as a param setter: its refusal (std::expected) becomes the param's.
template<class T, class R, class V>
auto checked(R (T::*set)(V)) {
    using Param =
        std::conditional_t<std::same_as<std::remove_cvref_t<V>, std::string_view>, std::string, std::remove_cvref_t<V>>;
    return [set](T& self, const Param& value) -> Lattice::ParamResult {
        if constexpr (std::is_void_v<R>) {
            (self.*set)(value);
            return {};
        } else {
            auto result = (self.*set)(value);
            return result ? Lattice::ParamResult{} : refusal(result.error());
        }
    };
}

// A stage of the step: a node whose object is the model, its kernels on CPU and optional GPU below it.
template<class Model, class CpuKernel, class GpuKernel, class... Args>
auto composeStage(Lattice::NodeBuild stage, const Ref<ClassicMD::Atoms>& atoms, const Ref<Tasks::Queue>& commands,
                  Machine::GpuDevice* gpu, Args&&... args) {
    auto model = stage.construct<Model, Parallel::StageModelAPI, Parallel::Part>(std::forward<Args>(args)...);
    model.executeOn(commands);
    stage.emplace<CpuKernel, Parallel::Cpu::KernelAPI>("cpu", model, atoms);
    if (gpu) stage.emplace<GpuKernel, Parallel::Wgpu::KernelAPI>("gpu", model, atoms, gpu->device());
    return model;
}

// The scheme on the slot of the step wraps the body of the step: its first half, the body the
// context gives (the scheme does not know what it wraps), its second half.
template<class First, class FirstCpu, class FirstGpu, class Second, class SecondCpu, class SecondGpu>
auto composeIntegrator(Lattice::NodeBuild& slot, std::string_view first, std::string_view second) {
    auto scheme = slot.construct<Integrators::Scheme, ParticleDynamics::IntegratorAPI>();
    const auto commands = slot.require<Tasks::Queue>("commands");
    const auto atoms = slot.require<ClassicMD::Atoms>("atoms");
    Machine::GpuDevice* gpu = tryMountGpu(slot);
    scheme.executeOn(commands);
    // Lennard-Jones of the step needs a short one.
    scheme->dt = ForceFields::Pairs::StableStep;
    scheme.param("dt", &Integrators::Scheme::dt).range(1e-6f, 0.1f);
    composeStage<First, FirstCpu, FirstGpu>(slot.branch(first), atoms, commands, gpu, scheme->dt);
    slot.emplace<Parallel::Body, Parallel::Part>("body", slot.mount<Parallel::Sequence>());
    composeStage<Second, SecondCpu, SecondGpu>(slot.branch(second), atoms, commands, gpu, scheme->dt);
    return scheme;
}

auto composeVerlet(Lattice::NodeBuild& slot) {
    return composeIntegrator<Integrators::VerletPredict, Integrators::Cpu::VerletPredict,
                             Integrators::Wgpu::VerletPredict, Integrators::VerletCorrect,
                             Integrators::Cpu::VerletCorrect, Integrators::Wgpu::VerletCorrect>(slot, "predict",
                                                                                                "correct");
}

auto composeKdk(Lattice::NodeBuild& slot) {
    return composeIntegrator<Integrators::KdkKickDrift, Integrators::Cpu::KdkKickDrift, Integrators::Wgpu::KdkKickDrift,
                             Integrators::KdkKick, Integrators::Cpu::KdkKick, Integrators::Wgpu::KdkKick>(slot, "drift",
                                                                                                          "kick");
}

// The threads of the CPU device every stage of the step splits its rows over: how many
// (0 — all of the device) and the fewest rows worth a thread of their own.
auto composeThreads(Lattice::NodeBuild& root, Machine::CpuDevice& host, const Queue& commands) {
    auto threads = root.emplace<Tasks::Team>("threads", host.pool());
    threads.executeOn(commands);
    threads.param("workers", &Tasks::Team::workers).range(0u, uint32_t(host.pool().threads())).unit("count");
    threads.param("grain", &Tasks::Team::grain).range(1u, 1u << 24).unit("count");
    return threads;
}

// The region: the vessel's shape, its box follows from it; the laws of its walls below it.
auto composeSpace(Lattice::NodeBuild region, const Queue& commands) {
    auto space = region.construct<Domain>();
    space.executeOn(commands);
    space.param("shape", &Domain::shape).setter(checked(&Domain::setShapeText));
    auto laws = region.emplace<WallLaws>("laws", space);
    laws.executeOn(commands);
    laws.param("law", &WallLaws::law)
        .setter(checked(&WallLaws::setLaw))
        .choices({WallLaws::LawNames[0], WallLaws::LawNames[1], WallLaws::LawNames[2]});
    laws.param("restitution", &WallLaws::restitution)
        .setter(checked(&WallLaws::setRestitution))
        .range(0.0f, 1.0f)
        .unit("ratio");
    laws.param("stiffness", &WallLaws::stiffness).setter(checked(&WallLaws::setStiffness)).range(1e-3f, 1e6f);
    laws.param("range", &WallLaws::range).setter(checked(&WallLaws::setRange)).range(1e-3f, 10.0f);
    laws.param("exponent", &WallLaws::exponent).setter(checked(&WallLaws::setExponent)).range(1.0f, 12.0f);
    return std::pair{std::move(space), std::move(laws)};
}

// The body of the step, a subprogram the scheme wraps: boundary conditions, then forces, in
// tree order.
auto composeInteractions(Lattice::NodeBuild interactions, const ObjectBuild<ClassicMD::Atoms>& atoms,
                         const ObjectBuild<Domain>& space, const ObjectBuild<WallLaws>& laws, const Queue& commands,
                         Machine::GpuDevice* gpu) {
    auto boundary = interactions.branch("boundary");
    composeStage<Boundaries::Wrap, Boundaries::Cpu::Wrap, Boundaries::Wgpu::Wrap>(boundary.branch("wrap"), atoms.ref(),
                                                                                  commands.ref(), gpu, space->space());
    composeStage<Boundaries::WallConstraint, Boundaries::Cpu::WallConstraint, Boundaries::Wgpu::WallConstraint>(
        boundary.branch("walls"), atoms.ref(), commands.ref(), gpu, laws);
    auto forces = interactions.branch("forces");
    composeStage<Boundaries::WallForce, Boundaries::Cpu::WallForce, Boundaries::Wgpu::WallForce>(
        forces.branch("walls"), atoms.ref(), commands.ref(), gpu, laws);
    // Lennard-Jones between atoms: the well depth, the size of an atom, how far a pair feels.
    auto pairs = composeStage<ForceFields::Pairs, ForceFields::Cpu::Pairs, ForceFields::Wgpu::Pairs>(
        forces.branch("lj"), atoms.ref(), commands.ref(), gpu, space->space());
    pairs.param("epsilon", pairs->potential.epsilon).range(0.0f, 1e3f);
    pairs.param("sigma", pairs->potential.sigma).range(1e-3f, 10.0f);
    pairs.param("cutoff", pairs->potential.cutoff).range(1e-3f, 30.0f);
    return interactions.construct<Parallel::Sequence>();
}

// The step is the program of its stages: the scheme (any IntegratorAPI a package implements,
// one fills the slot itself) around the interactions, then publication — a barrier, the point
// where readers (rendering) get particles and boundaries in the memory of the CPU device.
auto composeStep(Lattice::NodeBuild step, Machine::CpuDevice& host, Machine::GpuDevice* gpu,
                 const ObjectBuild<ClassicMD::Atoms>& atoms, const ObjectBuild<ClassicMD::AtomData>& data,
                 const ObjectBuild<Domain>& space, const ObjectBuild<WallLaws>& laws,
                 const ObjectBuild<Tasks::Team>& threads, const Queue& commands) {
    auto body = composeInteractions(step.branch("interactions"), atoms, space, laws, commands, gpu);
    step.focus<Parallel::Sequence>().set(body.ref());
    step.addSlot<ParticleDynamics::IntegratorAPI>("integrator");
    auto publish = step.branch("publish");
    auto& memory = host.memory().provider();
    auto particles =
        publish
            .emplace<ParticleDynamics::ParticleSource<ClassicMD::DataId>, ParticleDynamics::ParticleSourceAPI,
                     Data::PublishedSource, PipelineAPI>("particles", atoms, host.memory(), &data->table())
            .share();
    particles.executeOn(commands);
    publish
        .emplace<Boundaries::Cpu::BoundaryPublisher, Boundaries::BoundarySourceAPI, Geometry::ShapeSourceAPI,
                 PipelineAPI>("boundaries", space, memory)
        .share()
        .executeOn(commands);
    publish.construct<Pipeline, PipelineAPI>();

    std::vector<std::string> allowedDevices{"cpu0"};
    if (gpu) allowedDevices.emplace_back("gpu0");
    auto placement = step.emplace<Parallel::PlacementTable>("placement", std::move(allowedDevices));
    placement.executeOn(commands);
    placement.table();

    auto programTable = step.emplace<Parallel::ProgramTable>("program");
    programTable.executeOn(commands);
    programTable.table();

    std::optional<Parallel::Hybrid::GpuTarget> gpuTarget;
    if (gpu) gpuTarget.emplace(Parallel::Hybrid::GpuTarget{gpu->device(), gpu->memory()});

    auto program = step.construct<Parallel::Hybrid::Program, PipelineAPI, Parallel::SchedulableAPI>(
                           atoms->parts(), host.memory(), threads, std::move(gpuTarget), placement.operator->(),
                           programTable.operator->())
                       .share();
    program->setRebalancer([atomsPtr = atoms.operator->(), &hostMemory = host.memory(),
                            gpuDevice = gpu ? &gpu->device() : nullptr,
                            slots = atoms->parts().count()](std::span<const Parallel::PlacementRule> rules,
                                                            std::span<const std::string> stageNames) {
        std::vector<uint32_t> targetParts{0u};
        const auto signatureOf = [&](size_t part) {
            std::vector<std::string> sig;
            sig.reserve(stageNames.size());
            for (const auto& st : stageNames)
                if (st != "publish") sig.push_back(Parallel::resolvePlacement(rules, st, part, "cpu0"));
            return sig;
        };
        const auto baseSig = signatureOf(0);
        for (size_t part = 1; part < slots; ++part) {
            if (signatureOf(part) != baseSig) targetParts.push_back(uint32_t(part));
        }
        ClassicMD::RemoteFieldReader remoteReader;
        if (gpuDevice) {
            remoteReader = [gpuDevice](const Data::FieldSchema&, const Transfer::Snapshot& snap,
                                       std::span<std::byte> dst) {
                const auto lease = snap.read();
                auto& buf = const_cast<Wgpu::Buffer&>(Transfer::Wgpu::buffer(lease));
                const uint64_t padded = Transfer::Wgpu::paddedBytes(dst.size());
                if (dst.size() == padded) {
                    gpuDevice->readBuffer(buf, 0, dst);
                } else {
                    std::vector<std::byte> tmp(padded);
                    gpuDevice->readBuffer(buf, 0, tmp);
                    std::memcpy(dst.data(), tmp.data(), dst.size());
                }
            };
        }
        if (ClassicMD::rebalanceParts(*atomsPtr, hostMemory, targetParts, remoteReader)) atomsPtr->notifyEdited();
    });
    program.executeOn(commands);
    program.onRetire(&Parallel::Hybrid::Program::cancel);
    return program;
}

// Root object of a ClassicMD branch: drives the Tasks::Loop over `step` and owns the
// simulation's step/time counters directly on the branch node.
class Simulation final {
public:
    Simulation(Lattice::PipelineAPI& step, Tasks::Queue& commands)
        : stepProxy_(*this, step), loop_(stepProxy_, commands) {}

    Simulation(const Simulation&) = delete;
    Simulation& operator=(const Simulation&) = delete;

    void run() { loop_.run(); }
    void requestStop() { loop_.requestStop(); }
    const Async::Job& runSteps(uint64_t count) { return loop_.runSteps(count); }

    Lattice::Revision revision;

    void setDtSource(const float* dt) noexcept { dt_.store(dt, std::memory_order_release); }

    int64_t steps() const noexcept { return steps_.load(std::memory_order_acquire); }
    double simTime() const noexcept { return simTime_.load(std::memory_order_acquire); }

private:
    struct StepProxy final : Lattice::PipelineAPI {
        StepProxy(Simulation& owner, Lattice::PipelineAPI& inner) noexcept : owner_(owner), inner_(inner) {}
        void run() override {
            inner_.run();
            owner_.onStep();
        }
        Simulation& owner_;
        Lattice::PipelineAPI& inner_;
    };

    void onStep() {
        steps_.fetch_add(1, std::memory_order_release);
        if (const float* dt = dt_.load(std::memory_order_acquire)) {
            const double next = simTime_.load(std::memory_order_relaxed) + static_cast<double>(*dt);
            simTime_.store(next, std::memory_order_release);
        }
        revision.bump();
    }

    StepProxy stepProxy_;
    Tasks::Loop loop_;
    std::atomic<int64_t> steps_{0};
    std::atomic<double> simTime_{0.0};
    std::atomic<const float*> dt_{nullptr};
};

// Table wrapper around ClassicMD::Atoms when a GPU device is present: delegates edits and
// host-resident operations to Data::TableAdapter, while reading GPU-resident fields directly via
// GpuDevice::device().readBuffer() so inspecting `atoms` never triggers a Host<->Worker AB-BA
// deadlock on Machine::Events.
class AtomsTable final : public Lattice::Table {
    using Error = Lattice::Exception<AtomsTable>;

public:
    AtomsTable(Data::Table& table, Transfer::DomainAPI& host, Machine::GpuDevice& gpu, std::function<void()> onWritten,
               Data::TableAdapter::PostFn post)
        : table_(table), host_(host), gpu_(gpu),
          inner_(table, host, std::move(onWritten), std::function<void()>{}, post), post_(std::move(post)),
          async_(std::make_shared<AsyncState>()) {}

    ~AtomsTable() override {
        if (async_) {
            std::scoped_lock lock(async_->mutex);
            async_->alive = false;
        }
    }

    size_t rows() const noexcept override { return inner_.rows(); }
    size_t columns() const noexcept override { return inner_.columns(); }
    Lattice::ColumnView column(size_t index) const override { return inner_.column(index); }
    bool columnReadable(size_t index) const override { return inner_.columnReadable(index); }
    bool columnEditable(size_t index) const override { return inner_.columnEditable(index); }
    bool canAddRow() const noexcept override { return true; }

    Lattice::Value cell(size_t col, size_t row) const override {
        const auto [field, localCol] = locateColumn(col);
        const auto& type = table_.schema(field).columns[localCol].type;
        if (!type.read)
            throw Lattice::Exception<Lattice::Table>("Column '{}' of '{}' has no value form",
                                                     table_.schema(field).columns[localCol].name, type.name);
        const auto [part, localRow] = locateRow(row);
        auto& versions = const_cast<Data::Table&>(table_).field(field, part);
        const auto latest = versions.source().latest();
        if (!latest) return Lattice::Value{};
        if (latest->domain() == host_.provider().domain()) return inner_.cell(col, row);
        std::optional<Transfer::ReadLease> lease;
        std::vector<std::byte> scratch;
        const auto view = readSnapshotToView(field, part, *latest, lease, scratch);
        if (localRow >= view.rows()) return Lattice::Value{};
        return type.read(view.element(localCol, localRow));
    }

    Lattice::Array readRows(Lattice::TableWindow win) const override {
        const size_t total = rows();
        const size_t begin = std::min(total, win.firstRow);
        const size_t end = begin + std::min(total - begin, win.rowCount);
        const size_t totalCols = columns();
        const size_t beginCol = std::min(totalCols, win.firstCol);
        const size_t colCount = std::min(totalCols - beginCol, win.colCount);
        const size_t endCol = beginCol + colCount;
        if (begin == end || colCount == 0) return inner_.readRows(win);

        struct PartWindow {
            size_t part = 0;
            size_t partOffset = 0;
            size_t from = 0;
            size_t to = 0;
        };
        std::vector<PartWindow> windows;
        const Transfer::DomainId hostDomain = host_.provider().domain();
        bool anyRemote = false;
        size_t partOffset = 0;
        for (size_t part = 0; part < table_.count() && partOffset < end; ++part) {
            const size_t partRows = table_.rows(part);
            const size_t partEnd = partOffset + partRows;
            if (partEnd > begin) {
                const size_t from = std::max(begin, partOffset) - partOffset;
                const size_t to = std::min(end, partEnd) - partOffset;
                windows.push_back({part, partOffset, from, to});
                size_t colScan = 0;
                for (const auto field : table_.fields()) {
                    const size_t fieldCols = table_.schema(field).columns.size();
                    const size_t fieldEnd = colScan + fieldCols;
                    if (fieldEnd > beginCol && colScan < endCol) {
                        const auto latest = const_cast<Data::Table&>(table_).field(field, part).source().latest();
                        if (latest && latest->domain() != hostDomain) anyRemote = true;
                    }
                    colScan = fieldEnd;
                }
            }
            partOffset = partEnd;
        }
        if (!anyRemote) return inner_.readRows(win);

        Lattice::Array result(end - begin);
        for (auto& entry : result) entry = Lattice::Value{Lattice::Array(colCount)};
        for (const auto& pw : windows) {
            size_t colOffset = 0;
            for (const auto field : table_.fields()) {
                const auto& declared = table_.schema(field);
                const size_t fieldCols = declared.columns.size();
                const size_t fieldEnd = colOffset + fieldCols;
                if (fieldEnd <= beginCol || colOffset >= endCol) {
                    colOffset = fieldEnd;
                    continue;
                }
                const size_t cFrom = std::max(beginCol, colOffset) - colOffset;
                const size_t cTo = std::min(endCol, fieldEnd) - colOffset;
                bool anyReadable = false;
                for (size_t c = cFrom; c < cTo; ++c)
                    if (declared.columns[c].type.read != nullptr) {
                        anyReadable = true;
                        break;
                    }
                if (anyReadable) {
                    auto& versions = const_cast<Data::Table&>(table_).field(field, pw.part);
                    if (const auto latest = versions.source().latest()) {
                        std::optional<Transfer::ReadLease> lease;
                        std::vector<std::byte> scratch;
                        const auto view = readSnapshotToView(field, pw.part, *latest, lease, scratch);
                        const size_t rowEnd = std::min(pw.to, view.rows());
                        for (size_t c = cFrom; c < cTo; ++c) {
                            const auto readFn = declared.columns[c].type.read;
                            if (!readFn) continue;
                            for (size_t r = pw.from; r < rowEnd; ++r)
                                std::get<Lattice::ArrayPtr>(result[pw.partOffset + r - begin])
                                    ->at(colOffset + c - beginCol) = readFn(view.element(c, r));
                        }
                    }
                }
                colOffset = fieldEnd;
            }
        }
        return result;
    }

    bool readBinaryWindow(Lattice::TableWindow win, std::vector<std::byte>& out, uint64_t& stamp) const override {
        if (!post_) return readBinaryWindowLocal(win, out, stamp);
        bool schedule = false;
        uint64_t scheduleStamp = stamp;
        {
            std::scoped_lock lock(async_->mutex);
            if (!async_->supported) {
                out.clear();
                return false;
            }
            if (async_->ready && async_->readyWin.firstRow == win.firstRow &&
                async_->readyWin.rowCount == win.rowCount && async_->readyWin.firstCol == win.firstCol &&
                async_->readyWin.colCount == win.colCount) {
                out = std::move(async_->readyBuffer);
                stamp = async_->readyStamp;
                async_->ready = false;
            } else {
                out.clear();
                if (async_->ready) async_->ready = false;
            }
            if (!async_->inFlight) {
                async_->inFlight = true;
                schedule = true;
                scheduleStamp = stamp;
            }
        }
        if (schedule) {
            post_([self = this, state = async_, win, prevStamp = scheduleStamp]() {
                {
                    std::scoped_lock lock(state->mutex);
                    if (!state->alive) {
                        state->inFlight = false;
                        return;
                    }
                }
                std::vector<std::byte> local;
                uint64_t nextStamp = prevStamp;
                const bool ok = self->readBinaryWindowLocal(win, local, nextStamp);
                std::scoped_lock lock(state->mutex);
                state->inFlight = false;
                if (!state->alive) return;
                if (!ok) {
                    state->supported = false;
                    return;
                }
                if (!local.empty()) {
                    state->ready = true;
                    state->readyWin = win;
                    state->readyStamp = nextStamp;
                    state->readyBuffer = std::move(local);
                }
            });
        }
        return true;
    }

    void resize(size_t newRows) override {
        for (size_t part = 0; part < table_.count(); ++part) syncPartToCpu(part);
        inner_.resize(newRows);
    }

protected:
    void writeElement(size_t index, size_t row, const void* value) override {
        const auto [part, localRow] = locateRow(row);
        (void)localRow;
        syncPartToCpu(part);
        inner_.write(index, row, value, inner_.column(index).type());
    }

private:
    std::pair<Data::Table::FieldId, size_t> locateColumn(size_t index) const {
        size_t offset = index;
        for (const auto field : table_.fields()) {
            const size_t count = table_.schema(field).columns.size();
            if (offset < count) return {field, offset};
            offset -= count;
        }
        throw Lattice::Exception<Lattice::Table>("Column {} out of range", index);
    }

    std::pair<size_t, size_t> locateRow(size_t row) const {
        size_t offset = row;
        for (size_t part = 0; part < table_.count(); ++part) {
            const size_t count = table_.rows(part);
            if (offset < count) return {part, offset};
            offset -= count;
        }
        throw Lattice::Exception<Lattice::Table>("Row {} is out of range [0, {})", row, rows());
    }

    Data::ColumnsView<const std::byte> readSnapshotToView(Data::Table::FieldId field, size_t part,
                                                          const Transfer::Snapshot& snap,
                                                          std::optional<Transfer::ReadLease>& leaseOut,
                                                          std::vector<std::byte>& scratchOut) const {
        const auto hostDomain = host_.provider().domain();
        const auto gpuDomain = gpu_.memory().provider().domain();
        if (snap.domain() == hostDomain) {
            leaseOut.emplace(snap.read());
            const auto schema = table_.schemas(field)->find(leaseOut->storage().layout().schema);
            if (!schema) throw Error("unknown schema for field '{}'", table_.name(field));
            return Data::Cpu::columns(*leaseOut, *schema);
        }
        if (snap.domain() != gpuDomain) throw Error("field '{}' resides on an unsupported domain", table_.name(field));
        const auto gpuLease = snap.read();
        const auto schema = table_.schemas(field)->find(gpuLease.storage().layout().schema);
        if (!schema) throw Error("unknown schema for field '{}'", table_.name(field));
        scratchOut.resize(schema->bytes());
        const uint64_t headerOffset = schema->header();
        const uint64_t padded = Transfer::Wgpu::paddedBytes(headerOffset);
        auto& buf = const_cast<::Wgpu::Buffer&>(Transfer::Wgpu::buffer(gpuLease));
        if (padded == headerOffset) {
            gpu_.device().readBuffer(buf, 0, std::span(scratchOut).first(headerOffset));
        } else {
            std::vector<std::byte> tmp(padded);
            gpu_.device().readBuffer(buf, 0, tmp);
            std::memcpy(scratchOut.data(), tmp.data(), headerOffset);
        }
        Data::ColumnsView<std::byte>{scratchOut, *schema}.setRows(table_.rows(part));
        return Data::ColumnsView<const std::byte>{scratchOut, *schema};
    }

    void syncPartToCpu(size_t part) {
        const auto gpuDomain = gpu_.memory().provider().domain();
        for (const auto field : table_.fields()) {
            auto& versions = table_.field(field, part);
            const auto latest = versions.source().latest();
            if (!latest || latest->domain() != gpuDomain) continue;
            const auto gpuLease = latest->read();
            const auto srcSchema = table_.schemas(field)->find(gpuLease.storage().layout().schema);
            if (!srcSchema) throw Error("unknown schema for field '{}'", table_.name(field));
            auto write = versions.write(host_);
            if (!write) throw Error("no free CPU buffer for field '{}'", table_.name(field));
            const auto& dstSchema = table_.schema(field);
            const auto partRows = table_.rows(part);
            auto& buf = const_cast<::Wgpu::Buffer&>(Transfer::Wgpu::buffer(gpuLease));
            const uint64_t headerOffset = srcSchema->header();
            const uint64_t padded = Transfer::Wgpu::paddedBytes(headerOffset);
            if (srcSchema->key() == dstSchema.key()) {
                auto dstBytes = Transfer::Cpu::map(*write);
                if (padded == headerOffset) {
                    gpu_.device().readBuffer(buf, 0, dstBytes.first(headerOffset));
                } else {
                    std::vector<std::byte> tmp(padded);
                    gpu_.device().readBuffer(buf, 0, tmp);
                    std::memcpy(dstBytes.data(), tmp.data(), headerOffset);
                }
                Data::Cpu::columns(*write, dstSchema).setRows(partRows);
            } else {
                std::vector<std::byte> scratch(srcSchema->bytes());
                if (padded == headerOffset) {
                    gpu_.device().readBuffer(buf, 0, std::span(scratch).first(headerOffset));
                } else {
                    std::vector<std::byte> tmp(padded);
                    gpu_.device().readBuffer(buf, 0, tmp);
                    std::memcpy(scratch.data(), tmp.data(), headerOffset);
                }
                Data::ColumnsView<std::byte>{scratch, *srcSchema}.setRows(partRows);
                const Data::ColumnsView<const std::byte> src{scratch, *srcSchema};
                const auto dst = Data::Cpu::columns(*write, dstSchema);
                const size_t copyRows = std::min(partRows, src.rows());
                std::memset(Transfer::Cpu::map(*write).data(), 0, Transfer::Cpu::map(*write).size());
                for (size_t c = 0; c < dstSchema.columns.size(); ++c) {
                    const size_t size = dstSchema.columns[c].type.size;
                    std::memcpy(dst.element(c, 0), src.element(c, 0), copyRows * size);
                }
                dst.setRows(partRows);
            }
            versions.publish(std::move(*write));
        }
    }

    bool readBinaryWindowLocal(Lattice::TableWindow win, std::vector<std::byte>& out, uint64_t& stamp) const {
        const auto fields = table_.fields();
        const size_t totalCols = columns();
        const size_t beginCol = std::min(totalCols, win.firstCol);
        const size_t colCount = std::min(totalCols - beginCol, win.colCount);
        const size_t endCol = beginCol + colCount;

        std::vector<Lattice::BinaryColumnType> colTypes;
        colTypes.reserve(colCount);
        size_t scanCol = 0;
        for (const auto field : fields) {
            for (const auto& col : table_.schema(field).columns) {
                if (scanCol >= beginCol && scanCol < endCol) {
                    if (!col.type.read) {
                        colTypes.push_back(Lattice::BinaryColumnType::Null);
                    } else if (col.type.binaryType == Lattice::BinaryColumnType::Null) {
                        out.clear();
                        return false;
                    } else {
                        colTypes.push_back(col.type.binaryType);
                    }
                }
                ++scanCol;
            }
        }

        const size_t total = rows();
        const size_t begin = std::min(total, win.firstRow);
        const size_t end = begin + std::min(total - begin, win.rowCount);
        const size_t rowCount = end - begin;

        struct PartWindow {
            size_t part = 0;
            size_t from = 0;
            size_t to = 0;
            size_t outOffset = 0;
        };
        std::vector<PartWindow> windows;
        size_t partOffset = 0;
        for (size_t part = 0; part < table_.count() && partOffset < end; ++part) {
            const size_t partRows = table_.rows(part);
            const size_t partEnd = partOffset + partRows;
            if (partEnd > begin) {
                const size_t from = std::max(begin, partOffset) - partOffset;
                const size_t to = std::min(end, partEnd) - partOffset;
                windows.push_back(PartWindow{part, from, to, partOffset + from - begin});
            }
            partOffset = partEnd;
        }

        const Transfer::DomainId hostDomain = host_.provider().domain();
        std::vector<std::optional<Transfer::Snapshot>> snapshots(fields.size() * windows.size());
        uint64_t nextStamp = 14695981039346656037ULL;
        const auto mix = [&nextStamp](uint64_t v) {
            nextStamp ^= v;
            nextStamp *= 1099511628211ULL;
        };
        mix(total);
        mix(begin);
        mix(rowCount);
        mix(totalCols);
        mix(beginCol);
        mix(colCount);

        size_t fieldColOffset = 0;
        for (size_t fi = 0; fi < fields.size(); ++fi) {
            const auto field = fields[fi];
            const auto& declared = table_.schema(field).columns;
            const size_t fieldCols = declared.size();
            const size_t fieldEnd = fieldColOffset + fieldCols;
            bool anyReadable = false;
            if (fieldEnd > beginCol && fieldColOffset < endCol) {
                const size_t cFrom = std::max(beginCol, fieldColOffset) - fieldColOffset;
                const size_t cTo = std::min(endCol, fieldEnd) - fieldColOffset;
                for (size_t c = cFrom; c < cTo; ++c)
                    if (declared[c].type.read != nullptr) {
                        anyReadable = true;
                        break;
                    }
            }
            fieldColOffset = fieldEnd;
            if (!anyReadable) continue;
            for (size_t wi = 0; wi < windows.size(); ++wi) {
                auto& versions = const_cast<Data::Table&>(table_).field(field, windows[wi].part);
                const auto latest = versions.source().latest();
                if (!latest) {
                    mix(0);
                    continue;
                }
                if (latest->domain() == hostDomain &&
                    latest->produced().status() != Transfer::Completion::Status::Ready) {
                    out.clear();
                    return true;
                }
                const auto snapStamp = latest->stamp();
                mix(latest->domain().value);
                mix(snapStamp.dataset.high);
                mix(snapStamp.dataset.low);
                mix(snapStamp.version.epoch);
                mix(snapStamp.version.revision);
                snapshots[fi * windows.size() + wi] = *latest;
            }
        }
        if (nextStamp == 0) nextStamp = 1;
        if (stamp != 0 && stamp == nextStamp) {
            out.clear();
            return true;
        }
        stamp = nextStamp;

        Lattice::BinaryTableWriter writer(out);
        writer.begin(total, begin, rowCount, totalCols, beginCol, colTypes);

        size_t colIndex = 0;
        for (size_t fi = 0; fi < fields.size(); ++fi) {
            const auto field = fields[fi];
            const auto& declared = table_.schema(field);
            const size_t fieldCols = declared.columns.size();
            const size_t fieldEnd = colIndex + fieldCols;
            if (fieldEnd <= beginCol || colIndex >= endCol) {
                colIndex = fieldEnd;
                continue;
            }
            const size_t cFrom = std::max(beginCol, colIndex) - colIndex;
            const size_t cTo = std::min(endCol, fieldEnd) - colIndex;

            struct OpenedWindow {
                PartWindow win;
                std::optional<Transfer::ReadLease> lease;
                std::vector<std::byte> scratch;
                std::optional<Data::ColumnsView<const std::byte>> view;
            };
            std::vector<OpenedWindow> opened;
            bool needField = false;
            if (rowCount > 0) {
                for (size_t c = cFrom; c < cTo; ++c)
                    if (declared.columns[c].type.read != nullptr) {
                        needField = true;
                        break;
                    }
            }
            if (needField) {
                opened.resize(windows.size());
                for (size_t wi = 0; wi < windows.size(); ++wi) {
                    auto& item = opened[wi];
                    item.win = windows[wi];
                    if (const auto& snap = snapshots[fi * windows.size() + wi])
                        item.view.emplace(readSnapshotToView(field, item.win.part, *snap, item.lease, item.scratch));
                }
            }

            for (size_t c = cFrom; c < cTo; ++c) {
                const auto kind = colTypes[colIndex + c - beginCol];
                if (kind == Lattice::BinaryColumnType::Null) continue;
                if (kind == Lattice::BinaryColumnType::Utf8) {
                    const size_t colStart = out.size();
                    const size_t offsetsBytes = (rowCount + 1) * sizeof(uint32_t);
                    out.resize(colStart + offsetsBytes, std::byte{0});
                    uint32_t byteCursor = 0;
                    for (const auto& item : opened) {
                        if (!item.view) continue;
                        const size_t availEnd = std::min(item.win.to, item.view->rows());
                        for (size_t r = item.win.from; r < availEnd; ++r) {
                            const auto& text = *static_cast<const std::string*>(item.view->element(c, r));
                            const size_t outRow = item.win.outOffset + (r - item.win.from);
                            const uint32_t startOff = byteCursor;
                            std::memcpy(out.data() + colStart + outRow * sizeof(uint32_t), &startOff, sizeof(uint32_t));
                            const size_t dst = out.size();
                            out.resize(dst + text.size());
                            if (!text.empty()) std::memcpy(out.data() + dst, text.data(), text.size());
                            byteCursor += static_cast<uint32_t>(text.size());
                            const uint32_t endOff = byteCursor;
                            std::memcpy(out.data() + colStart + (outRow + 1) * sizeof(uint32_t), &endOff,
                                        sizeof(uint32_t));
                        }
                    }
                    for (size_t r = 0; r <= rowCount; ++r) {
                        uint32_t off = 0;
                        std::memcpy(&off, out.data() + colStart + r * sizeof(uint32_t), sizeof(uint32_t));
                        if (r > 0 && off == 0) {
                            uint32_t prev = 0;
                            std::memcpy(&prev, out.data() + colStart + (r - 1) * sizeof(uint32_t), sizeof(uint32_t));
                            if (prev != 0)
                                std::memcpy(out.data() + colStart + r * sizeof(uint32_t), &prev, sizeof(uint32_t));
                        }
                    }
                    const size_t rem = out.size() & 7;
                    if (rem != 0) out.resize(out.size() + (8 - rem), std::byte{0});
                    continue;
                }

                const size_t elemSize = declared.columns[c].type.size;
                const size_t rawBytes = rowCount * elemSize;
                const size_t alignedBytes = (rawBytes + 7) & ~size_t{7};
                const size_t colStart = out.size();
                out.resize(colStart + alignedBytes, std::byte{0});
                for (const auto& item : opened) {
                    if (!item.view) continue;
                    const size_t availEnd = std::min(item.win.to, item.view->rows());
                    if (availEnd <= item.win.from) continue;
                    const size_t copyCount = availEnd - item.win.from;
                    std::memcpy(out.data() + colStart + item.win.outOffset * elemSize,
                                item.view->element(c, item.win.from), copyCount * elemSize);
                }
            }
            colIndex = fieldEnd;
        }
        return true;
    }

    struct AsyncState {
        std::mutex mutex;
        bool alive = true;
        bool inFlight = false;
        bool ready = false;
        bool supported = true;
        Lattice::TableWindow readyWin{};
        uint64_t readyStamp = 0;
        std::vector<std::byte> readyBuffer;
    };

    Data::Table& table_;
    Transfer::DomainAPI& host_;
    Machine::GpuDevice& gpu_;
    Data::TableAdapter inner_;
    Data::TableAdapter::PostFn post_;
    std::shared_ptr<AsyncState> async_;
};

// The branch object is the simulation running `step` on its loop service; `run <steps>` is
// a job the console watches (`--watch`): the loop holds it until the next run.
void composeLoop(Lattice::NodeBuild& root, const ObjectBuild<Parallel::Hybrid::Program>& step, const Queue& commands) {
    auto sim = root.construct<Simulation>(step, commands);
    sim.executeOn(commands);
    sim.service(&Simulation::run, &Simulation::requestStop);
    sim.param("steps", &Simulation::steps).unit("count").watch(sim->revision);
    sim.param("sim_time", &Simulation::simTime).watch(sim->revision);
    sim.action("run",
               [](Simulation& self, Lattice::ActionContext& context, uint64_t steps) {
                   context.present(self.runSteps(steps));
               },
               {"steps"});
}

std::string stageNameOf(const Parallel::StageModelAPI* model) {
    if (!model) return "stage";
    if (!model->stageName().empty()) return std::string(model->stageName());
    if (dynamic_cast<const Integrators::VerletPredict*>(model)) return "predict";
    if (dynamic_cast<const Integrators::VerletCorrect*>(model)) return "correct";
    if (dynamic_cast<const Integrators::KdkKickDrift*>(model)) return "drift";
    if (dynamic_cast<const Integrators::KdkKick*>(model)) return "kick";
    if (dynamic_cast<const Boundaries::Wrap*>(model)) return "wrap";
    if (dynamic_cast<const Boundaries::WallConstraint*>(model)) return "boundary/walls";
    if (dynamic_cast<const Boundaries::WallForce*>(model)) return "forces/walls";
    if (dynamic_cast<const ForceFields::Pairs*>(model)) return "lj";
    return "stage";
}

// The stages of a subtree in tree order; a body takes the stages of its subprogram in its place.
void appendStages(const Lattice::NodeConfigure& from, const Lattice::NodeConfigure& root,
                  std::vector<Parallel::Hybrid::Stage>& stages, int depth = 0) {
    if (depth > 16) throw std::runtime_error("a body of the step calls itself");
    std::set<Lattice::NodeId> nestedSubprogramParts;
    for (const auto& [seq, seqNode] : from.collectNodes<Parallel::Sequence>()) {
        (void)seq;
        for (const auto& [nestedPart, nestedNode] : seqNode.collectNodes<Parallel::Part>()) {
            (void)nestedPart;
            nestedSubprogramParts.insert(nestedNode.id());
        }
    }
    for (const auto& [part, node] : from.collectNodes<Parallel::Part>()) {
        if (nestedSubprogramParts.contains(node.id())) continue;
        if (const auto* body = dynamic_cast<const Parallel::Body*>(part)) {
            for (const auto& subprogram : root.collectNodes<Parallel::Sequence>())
                if (subprogram.object == &body->body) appendStages(subprogram.node, root, stages, depth + 1);
        } else if (auto* model = dynamic_cast<Parallel::StageModelAPI*>(part)) {
            const auto cpuKernels = node.children<Parallel::Cpu::KernelAPI>();
            const auto gpuKernels = node.children<Parallel::Wgpu::KernelAPI>();
            if (cpuKernels.size() > 1)
                throw Lattice::Exception<Parallel::Hybrid::Program>("Stage '{}' has {} CPU kernels; expected at most 1",
                                                                    stageNameOf(model), cpuKernels.size());
            if (gpuKernels.size() > 1)
                throw Lattice::Exception<Parallel::Hybrid::Program>("Stage '{}' has {} GPU kernels; expected at most 1",
                                                                    stageNameOf(model), gpuKernels.size());
            stages.push_back({.name = stageNameOf(model),
                              .model = model,
                              .cpu = cpuKernels.empty() ? nullptr : cpuKernels.front(),
                              .gpu = gpuKernels.empty() ? nullptr : gpuKernels.front(),
                              .opaque = nullptr,
                              .barrierReads = {}});
        }
    }
}

// The program of the step: the stages of its subtree in tree order — the scheme with the body in
// it — then the opaque stages of the step's node, publication.
void configureProgram(const Lattice::NodeConfigure& root) {
    for (auto [program, node] : root.collectNodes<Parallel::Hybrid::Program>()) {
        std::vector<Parallel::Hybrid::Stage> stages;
        appendStages(node, root, stages);
        std::vector<Parallel::Name> publishReads;
        for (auto* childPipeline : node.collect<PipelineAPI>()) {
            const auto* stageReader = dynamic_cast<const Parallel::StageAPI*>(childPipeline);
            if (!stageReader) continue;
            for (const auto& name : stageReader->access().reads) {
                if (std::ranges::find(publishReads, name.field, &Parallel::Name::field) == publishReads.end())
                    publishReads.push_back(name);
            }
        }
        for (auto* opaque : node.children<PipelineAPI>())
            stages.push_back({.name = "publish",
                              .model = nullptr,
                              .cpu = nullptr,
                              .gpu = nullptr,
                              .opaque = opaque,
                              .barrierReads = {},
                              .publishReads = publishReads});
        program->setStages(std::move(stages));
    }
}

} // namespace

extern "C" void provide(Lattice::PackageBuild& pkg) {
    pkg.impl<ParticleDynamics::IntegratorAPI, composeVerlet>("Verlet");
    pkg.impl<ParticleDynamics::IntegratorAPI, composeKdk>("KDK");
}

// Commands of the simulation thread: every export runs through them, so reads, writes and
// calls never overlap a step.
extern "C" void compose(Lattice::NodeBuild root) {
    auto commands = root.emplace<Tasks::Queue>("commands");
    auto host = root.mount<Machine::CpuDevice>();
    Machine::GpuDevice* gpu = tryMountGpu(root);
    auto threads = composeThreads(root, *host, commands);
    auto data = root.emplace<ClassicMD::AtomData, Data::Rows, Lattice::Table>("data", host->memory());
    data.executeOn(commands);
    data.table();
    const size_t deviceSlots = gpu ? 2u : 1u;
    auto atoms =
        root.emplace<ClassicMD::Atoms>("atoms", Data::Table::Shape{.parts = deviceSlots, .capacity = AtomCount});
    atoms.executeOn(commands);
    auto [space, laws] = composeSpace(root.branch("space"), commands);
    // Временно, до генераторов: атомы не ближе размера атома (σ 0.2) друг к другу.
    ClassicMD::fillRegion(*atoms, host->memory(), *space, AtomCount, 0.05f, 1.0f, 0.2f, 1, /*activeParts=*/1);
    auto step = composeStep(root.branch("step"), *host, gpu, atoms, data, space, laws, threads, commands);
    auto* atomsPtr = atoms.operator->();
    auto* queuePtr = commands.operator->();
    auto postToCommands = [queuePtr](std::function<void()> task) { queuePtr->post(std::move(task)); };
    auto onEdited = [atomsPtr] { atomsPtr->notifyEdited(); };
    if (gpu) {
        atoms.table(std::make_shared<AtomsTable>(atoms->parts(), host->memory(), *gpu, std::move(onEdited),
                                                 std::move(postToCommands)));
    } else {
        atoms.table(std::make_shared<Data::TableAdapter>(atoms->parts(), host->memory(), std::move(onEdited),
                                                         std::function<void()>{}, std::move(postToCommands)));
    }
    composeLoop(root, step, commands);
}

// Every pipeline takes the stages now below it, the program its stages: a new integrator on the
// slot reaches the step here, before the old one goes.
extern "C" void configure(Lattice::NodeConfigure root) {
    Lattice::configurePipelines(root);
    configureProgram(root);
    const auto schemes = root.collect<Integrators::Scheme>();
    const float* dt = schemes.size() == 1 ? &schemes.front()->dt : nullptr;
    if (auto* sim = root.self<Simulation>()) sim->setDtSource(dt);
    const auto sources = root.collect<ParticleDynamics::ParticleSource<ClassicMD::DataId>>();
    auto* publisher = sources.size() == 1 ? sources.front() : nullptr;
    for (auto* atoms : root.collect<ClassicMD::Atoms>())
        atoms->setOnEdited(publisher ? std::function<void()>{[publisher] { publisher->run(); }}
                                     : std::function<void()>{});
}
