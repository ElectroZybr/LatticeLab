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
#include <expected>
#include <format>
#include <forcefieldscpu/Stages.hpp>
#include <forcefieldswgpu/Stages.hpp>
#include <geometry/ShapeSource.hpp>
#include <integrators/Stages.hpp>
#include <integratorswgpu/Stages.hpp>
#include <lattice-tools/Color.hpp>
#include <lattice-tools/TableAPI.hpp>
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
                 const ObjectBuild<ClassicMD::Atoms>& atoms, Data::Table& atomDataTable,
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
                     Data::PublishedSource, PipelineAPI>("particles", atoms, host.memory(), &atomDataTable)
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
    placement.table("rules", &Parallel::PlacementTable::entriesUnlocked)
        .lock(&Parallel::PlacementTable::lock)
        .stamp(&Parallel::PlacementTable::stampUnlocked)
        .resize(&Parallel::PlacementTable::resizeUnlocked)
        .column("stage", &Parallel::PlacementRule::stage)
        .write(&Parallel::PlacementTable::setStageUnlocked)
        .column("parts", &Parallel::PlacementRule::parts)
        .write(&Parallel::PlacementTable::setPartsUnlocked)
        .column("device", &Parallel::PlacementRule::device)
        .write(&Parallel::PlacementTable::setDeviceUnlocked);

    auto programTable = step.emplace<Parallel::ProgramTable>("program");
    programTable.executeOn(commands);
    programTable.table("instructions", &Parallel::ProgramTable::entriesUnlocked)
        .lock(&Parallel::ProgramTable::lock)
        .stamp(&Parallel::ProgramTable::stampUnlocked)
        .column("id", &Parallel::ProgramRow::id)
        .column("kind", &Parallel::ProgramRow::kind)
        .column("stage", &Parallel::ProgramRow::stage)
        .column("part", &Parallel::ProgramRow::part)
        .column("device", &Parallel::ProgramRow::device)
        .column("inputs", &Parallel::ProgramRow::inputs)
        .column("outputs", &Parallel::ProgramRow::outputs)
        .column("after", &Parallel::ProgramRow::after)
        .column("us", &Parallel::ProgramRow::us);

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
    Simulation(Lattice::PipelineAPI& step, Tasks::Queue& commands, std::shared_ptr<ClassicMD::AtomData> atomData)
        : stepProxy_(*this, step), loop_(stepProxy_, commands), atomData_(std::move(atomData)) {}

    Simulation(const Simulation&) = delete;
    Simulation& operator=(const Simulation&) = delete;

    void run() { loop_.run(); }
    void requestStop() { loop_.requestStop(); }
    const Async::Job& runSteps(uint64_t count) { return loop_.runSteps(count); }

    Lattice::Revision revision;

    void setDtSource(const float* dt) noexcept { dt_.store(dt, std::memory_order_release); }

    int64_t steps() const noexcept { return steps_.load(std::memory_order_acquire); }
    double simTime() const noexcept { return simTime_.load(std::memory_order_acquire); }

    const std::vector<ClassicMD::AtomData::Entry>& atomDataEntries() const noexcept { return atomData_->entries(); }
    uint64_t atomDataStamp() const noexcept { return atomData_->stamp(); }
    void atomDataResize(size_t n) { atomData_->resize(n); }
    std::optional<size_t> atomDataFindRow(std::string_view key) const noexcept { return atomData_->findRow(key); }
    void atomDataSetElement(size_t row, const std::string& v) { atomData_->setElement(row, v); }
    void atomDataSetMass(size_t row, float v) { atomData_->setMass(row, v); }
    void atomDataSetValence(size_t row, uint8_t v) { atomData_->setValence(row, v); }
    void atomDataSetColor(size_t row, Lattice::Rgba8 v) { atomData_->setColor(row, v); }
    void atomDataSetRadius(size_t row, float v) { atomData_->setRadius(row, v); }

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
    std::shared_ptr<ClassicMD::AtomData> atomData_;
    std::atomic<int64_t> steps_{0};
    std::atomic<double> simTime_{0.0};
    std::atomic<const float*> dt_{nullptr};
};

// Exposes one local part of a Data::Table (CPU zero-copy or local GPU via readBuffer) as a Lattice::Table.
class LocalPartTable final : public Lattice::Table {
public:
    LocalPartTable(Data::Table& table, size_t part, Transfer::Cpu::Domain& host, Machine::GpuDevice* gpu,
                   std::function<void()> onEdited)
        : table_(table), part_(part), host_(host), gpu_(gpu), onEdited_(std::move(onEdited)) {
        for (const auto fid : table_.fields()) {
            const auto& schema = table_.schema(fid);
            for (size_t c = 0; c < schema.columns.size(); ++c) {
                const auto& col = schema.columns[c];
                columns_.push_back({fid, c, col.name, col.type, tableTypeOf(col.type)});
            }
        }
    }

    size_t rows() const noexcept override { return table_.rows(part_); }
    size_t columns() const noexcept override { return columns_.size(); }

    Lattice::ColumnView column(size_t index) const override {
        const auto& col = columns_.at(index);
        return Lattice::ColumnView::computed(col.name, col.type, rows());
    }

    bool columnReadable(size_t index) const override { return columns_.at(index).type.read != nullptr; }
    bool columnEditable(size_t index) const override {
        return columns_.at(index).type.read != nullptr && columns_.at(index).type.write != nullptr;
    }

    uint64_t stamp() const noexcept override {
        uint64_t h = 0xcbf29ce484222325ull;
        const auto mix = [&](uint64_t v) { h = (h ^ v) * 0x100000001b3ull; };
        mix(part_);
        mix(table_.rows(part_));
        for (const auto fid : table_.fields()) {
            const auto latest = table_.field(fid, part_).source().latest();
            if (latest) {
                const auto s = latest->stamp();
                mix(s.dataset.high);
                mix(s.dataset.low);
                mix(s.version.epoch);
                mix(s.version.revision);
            } else {
                mix(0ull);
            }
        }
        return h ? h : 1ull;
    }

    Lattice::Value cell(size_t colIndex, size_t row) const override {
        if (row >= rows()) throw Lattice::Exception<LocalPartTable>("Row {} out of range", row);
        const auto& col = columns_.at(colIndex);
        if (!col.type.read) return {};
        std::vector<std::byte> scratch;
        const auto bytes = readFieldBytes(col.field, scratch);
        if (bytes.empty()) return {};
        const auto& schema = table_.schema(col.field);
        const Data::ColumnsView<const std::byte> view{bytes, schema};
        return row < view.rows() ? col.type.read(view.element(col.column, row)) : Lattice::Value{};
    }

    Lattice::Array readRows(Lattice::TableWindow win) const override {
        const size_t totalRows = rows();
        const size_t beginRow = std::min(totalRows, win.firstRow);
        const size_t rowCount = std::min(totalRows - beginRow, win.rowCount);
        const size_t totalCols = columns_.size();
        const size_t beginCol = std::min(totalCols, win.firstCol);
        const size_t colCount = std::min(totalCols - beginCol, win.colCount);
        Lattice::Array out(rowCount);
        for (size_t r = 0; r < rowCount; ++r) out[r] = Lattice::Value{Lattice::Array(colCount)};
        if (rowCount == 0 || colCount == 0) return out;

        std::vector<std::byte> scratch;
        std::optional<Data::Table::FieldId> loaded;
        std::span<const std::byte> fieldBytes;
        for (size_t c = 0; c < colCount; ++c) {
            const auto& col = columns_[beginCol + c];
            if (!col.type.read) continue;
            if (!loaded || *loaded != col.field) {
                loaded = col.field;
                fieldBytes = readFieldBytes(col.field, scratch);
            }
            if (fieldBytes.empty()) continue;
            const auto& schema = table_.schema(col.field);
            const Data::ColumnsView<const std::byte> view{fieldBytes, schema};
            const size_t avail = view.rows();
            for (size_t r = 0; r < rowCount; ++r) {
                const size_t srcRow = beginRow + r;
                if (srcRow < avail)
                    (*std::get<Lattice::ArrayPtr>(out[r]))[c] = col.type.read(view.element(col.column, srcRow));
            }
        }
        return out;
    }

    bool readBinaryWindow(Lattice::TableWindow win, std::vector<std::byte>& out, uint64_t& lastStamp) const override {
        const uint64_t current = stamp();
        if (current != 0 && lastStamp == current) {
            out.clear();
            return true;
        }
        const size_t totalRows = rows();
        const size_t beginRow = std::min(totalRows, win.firstRow);
        const size_t rowCount = std::min(totalRows - beginRow, win.rowCount);
        const size_t totalCols = columns_.size();
        const size_t beginCol = std::min(totalCols, win.firstCol);
        const size_t colCount = std::min(totalCols - beginCol, win.colCount);

        std::vector<Lattice::BinaryColumnType> kinds;
        kinds.reserve(colCount);
        for (size_t c = 0; c < colCount; ++c) {
            const auto& col = columns_[beginCol + c];
            if (col.type.read && col.type.binaryType == Lattice::BinaryColumnType::Null) {
                out.clear();
                return false;
            }
            kinds.push_back(col.type.read ? col.type.binaryType : Lattice::BinaryColumnType::Null);
        }

        Lattice::BinaryTableWriter writer{out};
        writer.begin(totalRows, beginRow, rowCount, totalCols, beginCol, kinds);
        if (rowCount > 0 && colCount > 0) {
            std::vector<std::byte> scratch;
            std::optional<Data::Table::FieldId> loaded;
            std::span<const std::byte> fieldBytes;
            for (size_t c = 0; c < colCount; ++c) {
                const auto& col = columns_[beginCol + c];
                if (kinds[c] == Lattice::BinaryColumnType::Null || !col.type.encodeBinary) continue;
                if (!loaded || *loaded != col.field) {
                    loaded = col.field;
                    fieldBytes = readFieldBytes(col.field, scratch);
                }
                const size_t elemSize = col.desc.size;
                if (fieldBytes.empty()) {
                    std::vector<std::byte> zeros(rowCount * elemSize, std::byte{0});
                    col.type.encodeBinary(zeros.data(), elemSize, 0, rowCount, out);
                    continue;
                }
                const auto& schema = table_.schema(col.field);
                const Data::ColumnsView<const std::byte> view{fieldBytes, schema};
                const size_t avail = view.rows();
                const size_t copy = beginRow < avail ? std::min(rowCount, avail - beginRow) : 0;
                if (copy == rowCount) {
                    col.type.encodeBinary(view.element(col.column, 0), elemSize, beginRow, rowCount, out);
                } else {
                    std::vector<std::byte> tmp(rowCount * elemSize, std::byte{0});
                    if (copy > 0) std::memcpy(tmp.data(), view.element(col.column, beginRow), copy * elemSize);
                    col.type.encodeBinary(tmp.data(), elemSize, 0, rowCount, out);
                }
            }
        }
        lastStamp = current;
        return true;
    }

protected:
    void writeElement(size_t colIndex, size_t row, const void* value) override {
        const auto& col = columns_.at(colIndex);
        const auto& schema = table_.schema(col.field);
        auto& versions = table_.field(col.field, part_);
        std::vector<std::byte> scratch;
        const auto current = readFieldBytes(col.field, scratch);
        if (current.empty())
            throw Lattice::Exception<LocalPartTable>("Part {} field '{}' is not resident locally", part_,
                                                     table_.name(col.field));
        auto write = versions.write(host_);
        if (!write)
            throw Lattice::Exception<LocalPartTable>("No free host buffer to edit field '{}'", table_.name(col.field));
        auto dst = Transfer::Cpu::map(*write);
        std::memcpy(dst.data(), current.data(), schema.bytes());
        const Data::ColumnsView<std::byte> view{dst, schema};
        std::memcpy(view.element(col.column, row), value, col.desc.size);
        view.setRows(rows());
        versions.publish(std::move(*write));
        if (onEdited_) onEdited_();
    }

private:
    struct ColumnEntry {
        Data::Table::FieldId field;
        size_t column;
        std::string name;
        Data::TypeDesc desc;
        Lattice::TableType type;
    };

    static Lattice::TableType tableTypeOf(Data::TypeDesc desc) {
        if (desc.is<float>()) return Lattice::tableType<float>();
        if (desc.is<double>()) return Lattice::tableType<double>();
        if (desc.is<int32_t>()) return Lattice::tableType<int32_t>();
        if (desc.is<uint32_t>()) return Lattice::tableType<uint32_t>();
        if (desc.is<int64_t>()) return Lattice::tableType<int64_t>();
        if (desc.is<uint8_t>()) return Lattice::tableType<uint8_t>();
        if (desc.is<bool>()) return Lattice::tableType<bool>();
        if (desc.is<Lattice::Rgba8>()) return Lattice::tableType<Lattice::Rgba8>();
        return {desc.name, desc.size, desc.alignment};
    }

    std::span<const std::byte> readFieldBytes(Data::Table::FieldId fid, std::vector<std::byte>& scratch) const {
        const auto latest = table_.field(fid, part_).source().latest();
        if (!latest) return {};
        const auto lease = latest->read();
        const auto domain = lease.storage().domain();
        if (domain == host_.provider().domain()) return Transfer::Cpu::map(lease);
        if (!gpu_ || domain != gpu_->memory().provider().domain()) return {};
        const auto& schema = table_.schema(fid);
        scratch.resize(schema.bytes());
        const uint64_t headerOffset = schema.header();
        const uint64_t padded = Transfer::Wgpu::paddedBytes(headerOffset);
        auto& buf = const_cast<::Wgpu::Buffer&>(Transfer::Wgpu::buffer(lease));
        if (padded == headerOffset) {
            gpu_->device().readBuffer(buf, 0, std::span(scratch).first(headerOffset));
        } else {
            std::vector<std::byte> tmp(padded);
            gpu_->device().readBuffer(buf, 0, tmp);
            std::memcpy(scratch.data(), tmp.data(), headerOffset);
        }
        Data::ColumnsView<std::byte>{scratch, schema}.setRows(table_.rows(part_));
        return scratch;
    }

    Data::Table& table_;
    size_t part_;
    Transfer::Cpu::Domain& host_;
    Machine::GpuDevice* gpu_;
    std::function<void()> onEdited_;
    std::vector<ColumnEntry> columns_;
};

// The branch object is the simulation running `step` on its loop service; `run <steps>` is
// a job the console watches (`--watch`): the loop holds it until the next run.
void composeLoop(Lattice::NodeBuild& root, const ObjectBuild<Parallel::Hybrid::Program>& step, const Queue& commands,
                 std::shared_ptr<ClassicMD::AtomData> atomData) {
    auto sim = root.construct<Simulation>(step, commands, std::move(atomData));
    sim.executeOn(commands);
    sim.service(&Simulation::run, &Simulation::requestStop);
    sim.param("steps", &Simulation::steps).unit("count").watch(sim->revision);
    sim.param("sim_time", &Simulation::simTime).watch(sim->revision);
    sim.table("AtomData", &Simulation::atomDataEntries)
        .stamp(&Simulation::atomDataStamp)
        .resize(&Simulation::atomDataResize)
        .findRow(&Simulation::atomDataFindRow)
        .column("Element", &ClassicMD::AtomData::Entry::element, &Simulation::atomDataSetElement)
        .column("Mass", &ClassicMD::AtomData::Entry::mass, &Simulation::atomDataSetMass)
        .column("Valence", &ClassicMD::AtomData::Entry::valence, &Simulation::atomDataSetValence)
        .column("Color", &ClassicMD::AtomData::Entry::color, &Simulation::atomDataSetColor)
        .column("Radius", &ClassicMD::AtomData::Entry::radius, &Simulation::atomDataSetRadius);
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
    auto atomData = std::make_shared<ClassicMD::AtomData>(host->memory());
    const size_t deviceSlots = gpu ? 2u : 1u;
    auto atoms =
        root.emplace<ClassicMD::Atoms>("atoms", Data::Table::Shape{.parts = deviceSlots, .capacity = AtomCount});
    atoms.executeOn(commands);
    auto [space, laws] = composeSpace(root.branch("space"), commands);
    // Временно, до генераторов: атомы не ближе размера атома (σ 0.2) друг к другу.
    ClassicMD::fillRegion(*atoms, host->memory(), *space, AtomCount, 0.05f, 1.0f, 0.2f, 1, /*activeParts=*/1);
    auto step = composeStep(root.branch("step"), *host, gpu, atoms, atomData->table(), space, laws, threads, commands);
    auto* atomsPtr = atoms.operator->();
    auto onEdited = [atomsPtr] { atomsPtr->notifyEdited(); };
    for (size_t part = 0; part < deviceSlots; ++part)
        atoms.table(std::format("part{}", part),
                    std::make_shared<LocalPartTable>(atoms->parts(), part, host->memory(), gpu, onEdited));
    composeLoop(root, step, commands, std::move(atomData));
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
