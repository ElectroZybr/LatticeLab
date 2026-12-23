# ClassicMD

Пакет Lattice: единый пакет без разделения на CPU/WGPU-варианты. `compose.cpp` монтирует `Compute::ComputeAPI`, регистрирует в `Compute::KernelRegistry` все скомпилированные реализации ядер (`Integrators`, `Boundaries`, `ForceFields` — CPU и WGPU), а `Simulation` сам управляет циклом шагов (`Tasks::Loop`), временем `sim_time`, публикацией частиц и `AtomData` (`Data::PublishedSource`) и делегирует исполнение `Compute::Flow` через RAII `Compute::ProgramHandle`.

```text
ClassicMD:<name> [service]     Simulation (Data::PublishedSource, Tasks::Loop) — action run <steps>; экспорты steps, sim_time, таблица AtomData
├── Atoms:atoms                поля частей: Pos, Vel, Force, InvMass, DataId
├── space                      Boundaries::Domain (shared Geometry::ShapeSourceAPI): SDF-форма сосуда (shape), spaceBox(), code()
│   └── laws                   Boundaries::WallLaws (Compute::FlowSourceAPI): law ∈ {hard, soft, open}, materials()
└── step                       композиция шага (чистый Flow без знания о бэкендах)
    ├── interactions           вклад сил: lj (ForceFields::LennardJonesForce : Compute::FlowSourceAPI)
    └── integrator             слот ParticleDynamics::IntegratorAPI: Verlet, KDK (Data::Uniform<StepParams>, param dt)
```

Все параметры (`dt`, `lj.*`, `space.shape`, `laws.*`) обновляют свои `Data::Uniform`/`Data::Array` напрямую на host-потоке; `Compute` сам лениво доносит изменённые версии на нужные устройства, автоматически перебалансирует `atoms.parts()` (`PartitionPolicy::Rebalance`) при смене размещения и публикует `Data::Publication` в конце шага для `Graphics`.

```sh
xmake build -y ClassicMD ClassicMD.tests ClassicMD.bench && xmake run ClassicMD.tests
```
