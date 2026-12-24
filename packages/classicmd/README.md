# ClassicMD

Пакет Lattice: единый пакет без разделения на CPU/WGPU-варианты. `compose.cpp` монтирует `Compute::ComputeAPI`, регистрирует в `Compute::KernelRegistry` все скомпилированные реализации ядер (`Integrators`, `Boundaries`, `ForceFields` — CPU и WGPU), а `Simulation` сам управляет циклом шагов (`Tasks::Loop`), временем `sim_time`, публикацией частиц и `AtomData` (`Data::PublishedSource`) и делегирует исполнение `Compute::Function` через RAII `Compute::ProgramHandle`.

```text
ClassicMD:<name> [service]     Simulation (Data::PublishedSource, ParticleDynamics::ParticleSinkAPI, Tasks::Loop) — actions run <steps>, clear; экспорты steps, sim_time, paused, unlimited, rate (Hz), таблица AtomData (ElementMeta/ElementMass/ElementLj/ElementVisual)
├── Atoms:atoms                поля частей: Pos, Vel, Force, InvMass, DataId (+ авто-relayout); read-only таблица rows (Data::Cpu::TableView с колонкой part)
├── space                      Boundaries::Domain (shared Geometry::ShapeSourceAPI): SDF-форма сосуда в Å из дочерних Geometry::ShapeNodeAPI + periodic, spaceBox(), code()
│   └── laws                   Boundaries::WallLaws (Compute::FunctionSourceAPI): law ∈ {hard, soft, open}, materials()
├── interactions               вклад сил: lj (ForceFields::LennardJonesForce : Compute::FunctionSourceAPI, param cutoff_ratio, кэш LjMixTable)
└── integrator                 слот ParticleDynamics::IntegratorAPI: Verlet, KDK (Data::Uniform<StepParams>, param dt)
```

Все параметры (`dt`, `lj.cutoff_ratio`, `space.periodic`, дочерние `Geometry::*`, `laws.*`) и справочник `AtomData` обновляют свои буферы/поля напрямую на host-потоке; реактивные стадии `whenChanged` (`sync_mass`, `mix_lj`) пересчитывают поатомные `InvMass` и матрицу смешений `LjMixTable` только при смене входных версий (правка `Color`/`Radius` публикует лишь `ElementVisual` и не будит физику), `Compute` лениво доносит изменённые версии на нужные устройства, автоматически перебалансирует `atoms.parts()` (`PartitionPolicy::Rebalance`) и публикует `Data::Publication` в конце шага для `Graphics`.

```sh
xmake build -y ClassicMD ClassicMD.tests ClassicMD.bench && xmake run ClassicMD.tests
```
