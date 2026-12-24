#include <lattice-test/Tests.hpp>
// Ordinary MD classes over Compute without NodeSystem, builders or package loading.
#include <algorithm>
#include <cmath>
#include <memory>
#include <span>
#include <utility>
#include <vector>

#include <boundaries-cpu/Register.hpp>
#include <boundaries-wgpu/Register.hpp>
#include <boundaries/WallLaws.hpp>
#include <classicmd/AtomData.hpp>
#include <classicmd/Atoms.hpp>
#include <classicmd/FillRegion.hpp>
#include <compute-cpu/Executor.hpp>
#include <compute-wgpu/Executor.hpp>
#include <compute/Placement.hpp>
#include <data-cpu/Cpu.hpp>
#include <data/Input.hpp>
#include <data/Publication.hpp>
#include <forcefields-cpu/Register.hpp>
#include <forcefields-wgpu/Register.hpp>
#include <forcefields/Pairs.hpp>
#include <geometry/Shape.hpp>
#include <integrators-cpu/Register.hpp>
#include <integrators-wgpu/Register.hpp>
#include <integrators/Schemes.hpp>
#include <machine/CpuDevice.hpp>
#include <machinewgpu/GpuDevice.hpp>
#include <tasks/Team.hpp>
#include <transfer-wgpu/Storage.hpp>

namespace {

void registerAllKernels(Compute::KernelRegistry& registry) {
    Integrators::Cpu::registerKernels(registry);
    Integrators::Wgpu::registerKernels(registry);
    Boundaries::Cpu::registerKernels(registry);
    Boundaries::Wgpu::registerKernels(registry);
    ForceFields::Cpu::registerKernels(registry);
    ForceFields::Wgpu::registerKernels(registry);
}

Compute::Function makeStepFn(Integrators::Verlet& integrator, Boundaries::WallLaws& laws,
                             ForceFields::LennardJonesForce* lj, Data::Table& atoms, Data::Publication& particles,
                             ClassicMD::AtomData* atomData = nullptr, bool autoRebalance = false) {
    Compute::Function interactions("interactions");
    interactions.add(laws.function());
    if (lj) interactions.add(lj->function());
    Compute::Function fn;
    if (atomData) fn.whenChanged(Compute::fn<Integrators::SyncInvMass>("sync_mass"));
    fn.add(integrator.buildStep(interactions));
    if (atomData) fn.bind(atomData->table());
    fn.bind(atoms, autoRebalance ? Compute::PartitionPolicy::Rebalance : Compute::PartitionPolicy::Fixed)
        .publish(particles);
    return fn;
}

void seedDefaultElement(ClassicMD::AtomData& data, float mass = 1.0f, float sigma = 2.0f, float eps = 1.0f) {
    const size_t z = data.addRow("Z");
    data.set(z, &ClassicMD::AtomData::Entry::mass, mass);
    data.set(z, &ClassicMD::AtomData::Entry::ljA0, sigma);
    data.set(z, &ClassicMD::AtomData::Entry::ljEps, eps);
}

/// A sphere of radius 1.5 in a box of 4, stepped directly over `Compute::Runtime`.
struct World {
    explicit World(size_t parts = 1, bool withPairs = false,
                   const Geometry::Shape& shape = Geometry::Shape::sphere(1.5f))
        : events(std::make_shared<Machine::Events>()), cpu({}, Transfer::DomainId{1}, events, true),
          team(cpu.pool(), 0, 64), atoms({.parts = parts, .capacity = 8192 / parts}), atomData(cpu.memory()),
          domain(shape), laws(domain), withPairs_(withPairs),
          particles(atoms.parts(), {atoms.parts().id<Pos>(), atoms.parts().id<ClassicMD::DataId>()}) {
        Compute::Cpu::addDevice(runtime, "cpu0", cpu, team);
        registerAllKernels(runtime);
        runtime.placement().ensureDefaultDevice("cpu0");
        integrator.setDt(0.01f);
        if (withPairs_) seedDefaultElement(atomData);
    }

    ~World() {
        compiled.close();
        particles.close();
        atomData.table().close();
        atoms.parts().close();
        runtime.clearDevices();
    }

    void step() {
        if (!compiled_) {
            compiled = runtime.compile("step", makeStepFn(integrator, laws, withPairs_ ? &lj : nullptr, atoms.parts(),
                                                          particles, withPairs_ ? &atomData : nullptr));
            compiled_ = true;
        }
        compiled();
    }

    void fill(size_t count, float margin, float speed, float spacing = 0.0f) {
        ClassicMD::fillRegion(atoms, cpu.memory(), domain, count, margin, speed, spacing);
    }
    void place(glm::vec3 position, glm::vec3 velocity) {
        ClassicMD::place(atoms, cpu.memory(), std::span(&position, 1), std::span(&velocity, 1));
    }
    void setDt(float v) { integrator.setDt(v); }

    template<class Field>
    std::vector<glm::vec3> all() {
        std::vector<glm::vec3> rows;
        for (size_t part = 0; part < atoms.parts().count(); ++part) {
            if (atoms.rows(part) == 0) continue;
            const auto lease = atoms.parts().field<Field>(part).source().latest()->read();
            const auto view = Data::Cpu::read<Field>(lease, atoms.rows(part));
            for (size_t i = 0; i < view.rows(); ++i)
                rows.push_back({view.template column<typename Field::X>()[i],
                                view.template column<typename Field::Y>()[i],
                                view.template column<typename Field::Z>()[i]});
        }
        return rows;
    }
    float kineticEnergy() {
        float energy = 0.0f;
        for (const glm::vec3 v : all<Vel>()) energy += 0.5f * glm::dot(v, v);
        return energy;
    }
    float deepest() {
        float d = 0.0f;
        for (const glm::vec3 p : all<Pos>()) d = std::min(d, domain.geometry().distance(p));
        return d;
    }

    std::shared_ptr<Machine::Events> events;
    Machine::CpuDevice cpu;
    Tasks::Team team;
    ClassicMD::Atoms atoms;
    ClassicMD::AtomData atomData;
    Boundaries::Domain domain;
    Boundaries::WallLaws laws;
    Integrators::Verlet integrator;
    ForceFields::LennardJonesForce lj;
    bool withPairs_ = false;
    Compute::Runtime runtime;
    Compute::Compiled compiled;
    bool compiled_ = false;
    Data::Publication particles;
};

Transfer::ReadLease readHost(auto& fieldVersions, Machine::CpuDevice& cpu, Machine::GpuDevice& gpu) {
    const auto latest = fieldVersions.source().latest();
    REQUIRE(latest.has_value(), "field version exists");
    const auto delivery = fieldVersions.read(*latest, cpu.memory());
    while (delivery.completion().status() == Transfer::Completion::Status::Pending) {
        gpu.memory().serve();
        cpu.memory().serve();
    }
    delivery.completion().requireReady();
    return delivery.read();
}

} // namespace

TEST(ClassicMD_stepRunsThroughTheProgram, Lattice::Fixture) {
    World world;
    world.place({0, 0, 0}, {1, 10, 0});
    world.setDt(0.01f);
    world.step();
    REQUIRE((world.all<Pos>()[0].y > 0.0f), "the step moved the atom");
    REQUIRE((world.runtime.planTables().opsSize() == 3),
            "three active ops (predict, walls, correct) over one part without LJ");
    auto& publication = world.particles;
    const auto pos = world.atoms.parts().id<Pos>();
    REQUIRE((publication.fields() == std::vector{pos, world.atoms.parts().id<ClassicMD::DataId>()}),
            "positions and kinds are published");
    const auto version = publication.source(pos, 0).latest();
    REQUIRE((version && version->stamp() == world.atoms.parts().field<Pos>(0).source().latest()->stamp() &&
             Data::Cpu::read<Pos>(version->read(), 1).column<Pos::Y>()[0] > 0.0f),
            "the step is published: its last positions, without a copy");
    const auto published = world.domain.shapeSnapshot();
    REQUIRE((published && published->space.size() == world.domain.space().size() &&
             published->program.code.size() == world.domain.geometry().program().code.size()),
            "domain directly exposes the shape snapshot");
}

TEST(ClassicMD_atomsStayInsideAndKeepTheirEnergy, Lattice::Fixture) {
    World world{3};
    world.fill(500, 0.05f, 2.0f);
    REQUIRE((world.all<Pos>().size() == 500), "the region is filled");
    world.setDt(0.005f);
    const float before = world.kineticEnergy();
    for (int i = 0; i < 4000; ++i) world.step();
    REQUIRE((world.deepest() > -1e-3f), "no atom leaves the region");
    REQUIRE((std::abs(world.kineticEnergy() - before) < 1e-3f * before), "elastic walls keep the energy");
}

TEST(ClassicMD_wallsFollowTheDomainAndTheirLaws, Lattice::Fixture) {
    World world;
    world.fill(300, 0.05f, 2.0f);
    world.setDt(0.005f);
    const auto version = world.domain.shapeSnapshot()->version;
    world.domain.setShape(Geometry::Shape::sphere(1.0f));
    world.step();
    REQUIRE((world.domain.shapeSnapshot()->version > version), "a new shape is a new version for readers");
    world.laws.setRestitution(0.5f);
    const float before = world.kineticEnergy();
    for (int i = 0; i < 2000; ++i) world.step();
    REQUIRE((world.deepest() > -1e-3f), "atoms are pushed into the smaller vessel");
    REQUIRE((world.kineticEnergy() < 0.9f * before), "inelastic walls take energy");
}

TEST(ClassicMD_hardWallReflectsWithRestitution, Lattice::Fixture) {
    World world;
    world.place({0, 0, 0}, {1, 0, 0});
    world.setDt(0.01f);
    world.laws.setRestitution(0.5f);
    for (int i = 0; i < 200; ++i) world.step();
    const auto position = world.all<Pos>()[0];
    const auto velocity = world.all<Vel>()[0];
    REQUIRE((std::abs(velocity.x + 0.5f) < 1e-3f), "the normal velocity is reflected and halved");
    REQUIRE((std::abs(position.x - 1.25f) < 0.02f), "the atom comes back from the wall");
}

TEST(ClassicMD_softWallTurnsTheAtomBeforeTheSurface, Lattice::Fixture) {
    World world;
    world.place({0, 0, 0}, {1, 0, 0});
    world.setDt(0.005f);
    REQUIRE((world.laws.setLaw("soft").has_value()));
    world.laws.setRange(0.3f);
    world.laws.setStiffness(200.0f);
    float closest = 1.0f;
    for (int i = 0; i < 500; ++i) {
        world.step();
        closest = std::min(closest, world.domain.geometry().distance(world.all<Pos>()[0]));
    }
    REQUIRE((closest > 0.0f && closest < 0.3f), "turned inside the layer, never at the surface");
    REQUIRE((std::abs(world.all<Vel>()[0].x + 1.0f) < 1e-2f), "a soft wall keeps the speed");
}

TEST(ClassicMD_pairForcesKeepTheTotalEnergy, Lattice::Fixture) {
    World world{2, true, Geometry::Shape::sphere(15.0f)};
    world.fill(300, 0.5f, 1.0f, 2.0f);
    REQUIRE((world.all<Pos>().size() == 300));
    world.setDt(ForceFields::LennardJones::StableStep);
    const ForceFields::LjParams potential{.epsilon = 1.0f, .sigma = 2.0f, .cutoff = 5.0f};
    const auto total = [&] {
        std::vector<float> x, y, z;
        for (const glm::vec3 p : world.all<Pos>()) x.push_back(p.x), y.push_back(p.y), z.push_back(p.z);
        std::vector<float> fx(x.size()), fy(fx), fz(fx);
        const double pot =
            ForceFields::Cpu::addPairForces(potential, world.domain.space(), {x, y, z}, {fx, fy, fz}, 0, x.size());
        return world.kineticEnergy() + float(pot);
    };
    const float before = total();
    for (int i = 0; i < 2000; ++i) world.step();
    REQUIRE((std::abs(total() - before) < 0.03f * std::abs(before)), "the total energy is kept");
}

TEST(ClassicMD_atomDataHasNamedRows, Lattice::Fixture) {
    auto events = std::make_shared<Machine::Events>();
    Machine::CpuDevice cpu{{}, Transfer::DomainId{1}, events, true};
    ClassicMD::AtomData data{cpu.memory()};
    const auto fieldRev = [&]<class Field>() {
        return data.table().field<Field>(0).source().latest()->stamp().version.revision;
    };
    const uint64_t initialStamp = data.stamp();
    const size_t h = data.addRow("H");
    const auto metaAfterAdd = fieldRev.operator()<ClassicMD::ElementMeta>();
    const auto massAfterAdd = fieldRev.operator()<ElementMass>();
    const auto ljAfterAdd = fieldRev.operator()<ElementLj>();
    const auto visAfterAdd = fieldRev.operator()<ClassicMD::ElementVisual>();

    data.set(h, &ClassicMD::AtomData::Entry::mass, 1.008f);
    REQUIRE((data.findRow("H") == h && data.entries()[h].mass == 1.008f && data.stamp() > initialStamp &&
             fieldRev.operator()<ElementMass>() == massAfterAdd + 1 && fieldRev.operator()<ElementLj>() == ljAfterAdd &&
             fieldRev.operator()<ClassicMD::ElementVisual>() == visAfterAdd &&
             fieldRev.operator()<ClassicMD::ElementMeta>() == metaAfterAdd),
            "editing Mass bumps only ElementMass");

    data.set(h, &ClassicMD::AtomData::Entry::ljEps, 0.03f);
    REQUIRE((fieldRev.operator()<ElementLj>() == ljAfterAdd + 1 &&
             fieldRev.operator()<ElementMass>() == massAfterAdd + 1 &&
             fieldRev.operator()<ClassicMD::ElementVisual>() == visAfterAdd),
            "editing ljEps bumps only ElementLj");

    data.set(h, &ClassicMD::AtomData::Entry::radius, 2.4f);
    REQUIRE((fieldRev.operator()<ClassicMD::ElementVisual>() == visAfterAdd + 1 &&
             fieldRev.operator()<ElementMass>() == massAfterAdd + 1 &&
             fieldRev.operator()<ElementLj>() == ljAfterAdd + 1),
            "editing Radius bumps only ElementVisual without waking physics");

    data.table().close();
}

TEST(ClassicMD_stepOnThreadsMatchesOneThread, Lattice::Fixture) {
    auto run = [](uint32_t workers) {
        World world{2};
        world.team.workers = workers;
        world.fill(8192, 0.02f, 2.0f);
        for (int i = 0; i < 20; ++i) world.step();
        auto state = world.all<Pos>();
        const auto vel = world.all<Vel>();
        state.insert(state.end(), vel.begin(), vel.end());
        return state;
    };
    const auto one = run(1);
    REQUIRE((one == run(4)), "the same atoms on one and on four threads");
}

TEST(ClassicMD_settersRefuseBadValues, Lattice::Fixture) {
    World world;
    const auto version = world.domain.version();
    const auto open = world.domain.setShapeText("tube(1)");
    REQUIRE((!open && open.error().message.find("open along y") != std::string::npos &&
             world.domain.version() == version && world.domain.shape != "tube(1)"),
            "a shape with no box is refused, the old one stays");
    const auto shape = world.domain.setShapeText("sphere(");
    REQUIRE((!shape && shape.error().begin > 0 && world.domain.version() == version), "a bad shape says where");
    REQUIRE((world.domain.setShapeText("sphere(1)") && world.domain.version() > version), "a good one is taken");
    REQUIRE((!world.laws.setLaw("sticky") && world.laws.law == "hard"), "an unknown law is refused");
}

TEST(ClassicMD_hybridAndGpuStepMatchCpu, Lattice::Fixture) {
    auto events = std::make_shared<Machine::Events>();
    std::shared_ptr<::Wgpu::Instance> instance;
    std::unique_ptr<Machine::GpuDevice> gpu;
    try {
        instance = std::make_shared<::Wgpu::Instance>();
        gpu = std::make_unique<Machine::GpuDevice>(instance, Transfer::DomainId{2}, events);
    } catch (const std::exception& error) { SKIP(error.what()); }
    const uint64_t errorsBefore = ::Wgpu::errorCount();
    {
        auto runMode = [&](const std::function<void(Compute::Placement&)>& configurePlacement) {
            Machine::CpuDevice cpu{{}, Transfer::DomainId{1}, events, true};
            Tasks::Team team{cpu.pool(), 0, 64};
            ClassicMD::Atoms atoms({.parts = 4, .capacity = 64});
            ClassicMD::AtomData atomData{cpu.memory()};
            seedDefaultElement(atomData);
            Boundaries::Domain domain{Geometry::Shape::sphere(15.0f)};
            Boundaries::WallLaws laws{domain};
            Integrators::Verlet integrator{ForceFields::LennardJones::StableStep};
            ForceFields::LennardJonesForce lj;
            Data::Publication particles{atoms.parts(),
                                        {atoms.parts().id<Pos>(), atoms.parts().id<ClassicMD::DataId>()}};

            Compute::Runtime runtime;
            Compute::Cpu::addDevice(runtime, "cpu0", cpu, team);
            Compute::Wgpu::addDevice(runtime, "gpu0", *gpu);
            registerAllKernels(runtime);
            configurePlacement(runtime.placement());

            ClassicMD::fillRegion(atoms, cpu.memory(), domain, 200, 0.5f, 1.0f, 2.0f);
            auto compiled =
                runtime.compile("step", makeStepFn(integrator, laws, &lj, atoms.parts(), particles, &atomData));
            for (int i = 0; i < 10; ++i) compiled();

            std::vector<glm::vec3> state;
            for (size_t part = 0; part < atoms.parts().count(); ++part) {
                if (atoms.rows(part) == 0) continue;
                const auto pLease = readHost(atoms.parts().field<Pos>(part), cpu, *gpu);
                const auto p = Data::Cpu::read<Pos>(pLease, atoms.rows(part));
                const auto vLease = readHost(atoms.parts().field<Vel>(part), cpu, *gpu);
                const auto v = Data::Cpu::read<Vel>(vLease, atoms.rows(part));
                for (size_t r = 0; r < p.rows(); ++r) {
                    state.push_back({p.column<Pos::X>()[r], p.column<Pos::Y>()[r], p.column<Pos::Z>()[r]});
                    state.push_back({v.column<Vel::X>()[r], v.column<Vel::Y>()[r], v.column<Vel::Z>()[r]});
                }
            }
            compiled.close();
            particles.close();
            atomData.table().close();
            atoms.parts().close();
            while (!atoms.parts().idle() || !atomData.table().idle()) gpu->memory().serve();
            runtime.removeDevice("gpu0");
            return state;
        };

        const auto cpu = runMode([](Compute::Placement& p) { p.setDefaultDevice("cpu0"); });
        const auto hybrid = runMode([](Compute::Placement& p) {
            p.setDefaultDevice("cpu0");
            p.setOpDevice("step", "lj", 0, "gpu0");
            p.setOpDevice("step", "lj", 1, "gpu0");
        });
        const auto allGpu = runMode([](Compute::Placement& p) { p.setDefaultDevice("gpu0"); });

        REQUIRE((cpu.size() == hybrid.size() && cpu.size() == allGpu.size()));
        for (size_t i = 0; i < cpu.size(); ++i)
            REQUIRE((glm::length(cpu[i] - hybrid[i]) < 5e-3f && glm::length(cpu[i] - allGpu[i]) < 5e-3f),
                    "hybrid and all-GPU match pure CPU trajectory");
    }
    REQUIRE((::Wgpu::errorCount() == errorsBefore), "zero WGPU validation errors");
}

TEST(ClassicMD_gpuSwitchPreservesHeadersAndMatchesCpu, Lattice::Fixture) {
    auto events = std::make_shared<Machine::Events>();
    std::shared_ptr<::Wgpu::Instance> instance;
    std::unique_ptr<Machine::GpuDevice> gpu;
    try {
        instance = std::make_shared<::Wgpu::Instance>();
        gpu = std::make_unique<Machine::GpuDevice>(instance, Transfer::DomainId{2}, events);
    } catch (const std::exception& error) { SKIP(error.what()); }
    const uint64_t errorsBefore = ::Wgpu::errorCount();
    {
        constexpr size_t AtomCount = 1000;
        constexpr size_t Parts = 4;

        auto runScenario = [&](const std::function<void(Compute::Placement&)>& switchPlacement, bool verifyHeaders) {
            Machine::CpuDevice cpu{{}, Transfer::DomainId{1}, events, true};
            Tasks::Team team{cpu.pool(), 0, 64};
            ClassicMD::Atoms atoms({.parts = Parts, .capacity = AtomCount / Parts});
            ClassicMD::AtomData atomData{cpu.memory()};
            seedDefaultElement(atomData);
            Boundaries::Domain domain{*Geometry::parseShape("cube(100)"), "cube(100)"};
            Boundaries::WallLaws laws{domain};
            Integrators::Verlet integrator{ForceFields::LennardJones::StableStep};
            ForceFields::LennardJonesForce lj;
            Data::Publication particles{atoms.parts(),
                                        {atoms.parts().id<Pos>(), atoms.parts().id<ClassicMD::DataId>()}};

            Compute::Runtime runtime;
            Compute::Cpu::addDevice(runtime, "cpu0", cpu, team);
            Compute::Wgpu::addDevice(runtime, "gpu0", *gpu);
            registerAllKernels(runtime);
            runtime.placement().ensureDefaultDevice("cpu0");

            ClassicMD::fillRegion(atoms, cpu.memory(), domain, AtomCount, 0.5f, 1.0f, 2.0f);
            auto compiled =
                runtime.compile("step", makeStepFn(integrator, laws, &lj, atoms.parts(), particles, &atomData));
            for (int i = 0; i < 50; ++i) compiled();
            if (switchPlacement) switchPlacement(runtime.placement());
            for (int i = 50; i < 150; ++i) compiled();

            if (verifyHeaders) {
                const auto posId = atoms.parts().id<Pos>();
                const auto& posSchema = atoms.parts().schema(posId);
                for (size_t part = 0; part < Parts; ++part) {
                    if (atoms.rows(part) == 0) continue;
                    const auto latest = atoms.parts().field<Pos>(part).source().latest();
                    REQUIRE(latest.has_value(), "published Pos exists after GPU step");
                    REQUIRE(latest->domain() == gpu->memory().provider().domain(),
                            "published Pos stays on gpu0 without CPU roundtrip");
                    const auto gpuLease = latest->read();
                    auto& posBuf = const_cast<::Wgpu::Buffer&>(Transfer::Wgpu::buffer(gpuLease));
                    Data::FieldSchema::Header header{};
                    gpu->device().readBuffer(posBuf, posSchema.header(), std::as_writable_bytes(std::span{&header, 1}));
                    REQUIRE((header.rows == atoms.rows(part) && header.key == posSchema.key()),
                            "GPU Pos buffer carries valid FieldSchema::Header rows for Graphics/Spheres");

                    Data::FieldInput gpuReader{particles, posId, part, gpu->memory()};
                    for (int t = 0; t < 4 && !gpuReader.read(); ++t) gpu->memory().serve();
                    REQUIRE(gpuReader.read().has_value(), "FieldInput sees GPU-published Pos");
                    REQUIRE(Transfer::Wgpu::buffer(*gpuReader.read()->lease()).native() == posBuf.native(),
                            "FieldInput aliases the GPU Pos buffer with zero copy");
                    gpuReader.close();
                    while (!gpuReader.idle()) gpu->memory().serve();
                }
            }

            std::vector<glm::vec3> state;
            state.reserve(AtomCount * 2);
            for (size_t part = 0; part < Parts; ++part) {
                if (atoms.rows(part) == 0) continue;
                const auto pLease = readHost(atoms.parts().field<Pos>(part), cpu, *gpu);
                const auto p = Data::Cpu::read<Pos>(pLease, atoms.rows(part));
                const auto vLease = readHost(atoms.parts().field<Vel>(part), cpu, *gpu);
                const auto v = Data::Cpu::read<Vel>(vLease, atoms.rows(part));
                for (size_t r = 0; r < p.rows(); ++r) {
                    const glm::vec3 pos{p.column<Pos::X>()[r], p.column<Pos::Y>()[r], p.column<Pos::Z>()[r]};
                    const glm::vec3 vel{v.column<Vel::X>()[r], v.column<Vel::Y>()[r], v.column<Vel::Z>()[r]};
                    REQUIRE((std::isfinite(pos.x) && std::isfinite(pos.y) && std::isfinite(pos.z)), "pos finite");
                    REQUIRE((std::isfinite(vel.x) && std::isfinite(vel.y) && std::isfinite(vel.z)), "vel finite");
                    REQUIRE((std::abs(pos.x) <= 50.05f && std::abs(pos.y) <= 50.05f && std::abs(pos.z) <= 50.05f),
                            "atoms remain inside cube(100)");
                    state.push_back(pos);
                    state.push_back(vel);
                }
            }
            compiled.close();
            particles.close();
            atomData.table().close();
            atoms.parts().close();
            while (!atoms.parts().idle() || !atomData.table().idle()) gpu->memory().serve();
            runtime.removeDevice("gpu0");
            return state;
        };

        const auto cpu = runScenario({}, false);
        const auto switchedAllGpu = runScenario([](Compute::Placement& p) { p.setDefaultDevice("gpu0"); }, true);
        const auto switchedLjGpu = runScenario(
            [](Compute::Placement& p) {
                p.setDefaultDevice("cpu0");
                for (size_t part = 0; part < Parts; ++part) p.setOpDevice("step", "lj", part, "gpu0");
            },
            false);

        REQUIRE(
            (cpu.size() == AtomCount * 2 && switchedAllGpu.size() == cpu.size() && switchedLjGpu.size() == cpu.size()));
        for (size_t i = 0; i < cpu.size(); ++i)
            REQUIRE((glm::length(cpu[i] - switchedAllGpu[i]) < 5e-3f && glm::length(cpu[i] - switchedLjGpu[i]) < 5e-3f),
                    "live switch to GPU matches pure CPU trajectory in cube(10)");
    }
    REQUIRE((::Wgpu::errorCount() == errorsBefore), "zero WGPU validation errors");
}

TEST(ClassicMD_bspSinglePartAndLiveRebalance, Lattice::Fixture) {
    auto events = std::make_shared<Machine::Events>();
    std::shared_ptr<::Wgpu::Instance> instance;
    std::unique_ptr<Machine::GpuDevice> gpu;
    try {
        instance = std::make_shared<::Wgpu::Instance>();
        gpu = std::make_unique<Machine::GpuDevice>(instance, Transfer::DomainId{2}, events);
    } catch (const std::exception& error) { SKIP(error.what()); }
    const uint64_t errorsBefore = ::Wgpu::errorCount();
    {
        constexpr size_t N = 256;
        auto runScript = [&](bool useRebalanceSequence) {
            Machine::CpuDevice cpu{{}, Transfer::DomainId{1}, events, true};
            Tasks::Team team{cpu.pool(), 0, 64};
            ClassicMD::Atoms atoms({.parts = 2, .capacity = N});
            ClassicMD::AtomData atomData{cpu.memory()};
            seedDefaultElement(atomData);
            Boundaries::Domain domain{*Geometry::parseShape("cube(100)"), "cube(100)"};
            Boundaries::WallLaws laws{domain};
            Integrators::Verlet integrator{ForceFields::LennardJones::StableStep};
            ForceFields::LennardJonesForce lj;
            Data::Publication particles{atoms.parts(),
                                        {atoms.parts().id<Pos>(), atoms.parts().id<ClassicMD::DataId>()}};

            Compute::Runtime runtime;
            Compute::Cpu::addDevice(runtime, "cpu0", cpu, team);
            Compute::Wgpu::addDevice(runtime, "gpu0", *gpu);
            registerAllKernels(runtime);
            runtime.placement().ensureDefaultDevice("cpu0");

            ClassicMD::fillRegion(atoms, cpu.memory(), domain, N, 0.5f, 1.0f, 2.0f, 1, /*activeParts=*/1);
            REQUIRE(atoms.rows(0) == N && atoms.rows(1) == 0);
            auto compiled = runtime.compile(
                "step", makeStepFn(integrator, laws, &lj, atoms.parts(), particles, &atomData, /*autoRebalance=*/true));

            if (!useRebalanceSequence) {
                for (int s = 0; s < 30; ++s) compiled();
            } else {
                for (int s = 0; s < 10; ++s) compiled();
                (void)runtime.placement().setDefaultDevice("gpu0");
                for (int s = 10; s < 18; ++s) compiled();
                REQUIRE(atoms.rows(0) == N && atoms.rows(1) == 0, "uniform all-GPU stays on 1 active part");

                (void)runtime.placement().setOpDevice("step", "lj", 1, "cpu0");
                compiled();
                REQUIRE(atoms.rows(0) == N / 2 && atoms.rows(1) == N / 2,
                        "rebalance splits atoms into 2 active parts for hybrid execution");
                for (int s = 19; s < 24; ++s) compiled();

                (void)runtime.placement().setDefaultDevice("gpu0");
                compiled();
                REQUIRE(atoms.rows(0) == N && atoms.rows(1) == 0,
                        "rebalance collapses atoms back to 1 part when placement is uniform");
                for (int s = 25; s < 30; ++s) compiled();
            }

            std::vector<std::pair<glm::vec3, glm::vec3>> state;
            for (size_t part = 0; part < atoms.parts().count(); ++part) {
                if (atoms.rows(part) == 0) continue;
                const auto pLease = readHost(atoms.parts().field<Pos>(part), cpu, *gpu);
                const auto p = Data::Cpu::read<Pos>(pLease, atoms.rows(part));
                const auto vLease = readHost(atoms.parts().field<Vel>(part), cpu, *gpu);
                const auto v = Data::Cpu::read<Vel>(vLease, atoms.rows(part));
                for (size_t r = 0; r < p.rows(); ++r)
                    state.push_back({{p.column<Pos::X>()[r], p.column<Pos::Y>()[r], p.column<Pos::Z>()[r]},
                                     {v.column<Vel::X>()[r], v.column<Vel::Y>()[r], v.column<Vel::Z>()[r]}});
            }
            compiled.close();
            particles.close();
            atomData.table().close();
            atoms.parts().close();
            while (!atoms.parts().idle() || !atomData.table().idle()) gpu->memory().serve();
            runtime.removeDevice("gpu0");
            return state;
        };

        const auto cpuRef = runScript(false);
        const auto rebalanced = runScript(true);
        REQUIRE(cpuRef.size() == N && rebalanced.size() == N, "all atoms preserved across splits and collapses");
        double maxErr = 0.0;
        for (const auto& [p0, v0] : cpuRef) {
            float best = 1e9f;
            for (const auto& [p1, v1] : rebalanced) best = std::min(best, glm::length(p0 - p1) + glm::length(v0 - v1));
            maxErr = std::max<double>(maxErr, best);
        }
        REQUIRE(maxErr < 5e-3, "rebalanced GPU->hybrid->GPU trajectory matches pure CPU trajectory");
    }
    REQUIRE((::Wgpu::errorCount() == errorsBefore), "zero WGPU validation errors");
}
