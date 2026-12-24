# Compute

Автономный вычислительный движок поверх `Data`, `Transfer`, `Machine`, `Topology` и `Tasks` — без
зависимости от runtime `Lattice` и предметных модулей симуляции. Проект API —
[`docs/ru/articles/ComputeAPI.md`](../../docs/ru/articles/ComputeAPI.md).

Библиотека разделена на чистое разделяемое ядро (`Compute.core`, `shared`, `compute/`) и зеркальные бэкенды (`Compute.cpu`,
`compute-cpu/` и `Compute.wgpu`, `compute-wgpu/`).

## Граница

- **Слой:** инфраструктура (`libs/`).
- **Зависит от:**
  - `Compute.core`: `Data`, `Topology`, заголовочные утилиты `lattice` (`Exception`, `TypeName`).
  - `Compute.cpu`: `Compute.core`, `Data.cpu`, `Machine`, `Tasks`.
  - `Compute.wgpu`: `Compute.core`, `Data.wgpu`, `Machine.wgpu`, `Wgpu`.
- **Подключение:** `#include <compute/Runtime.hpp>`, `#include <compute/Parity.hpp>`; для CPU —
  `#include <compute-cpu/Executor.hpp>` (`<compute-cpu/Pass.hpp>`); для GPU —
  `#include <compute-wgpu/Executor.hpp>` (`<compute-wgpu/Pass.hpp>`).
- **Чего не делает:** не зависит от runtime `Lattice`, не владеет пользовательскими буферами
  (`Data::Table`, `Data::Uniform<T>`, `Data::Buffer`) и не знает предметных типов (`Pos`, `SpaceBox`).

### Текущий API

| Цель / каталог | Содержимое |
| --- | --- |
| `Compute.core` (`compute/`) | `Access.hpp` (`Initial`, `All`, `Write`, `Reduce`/`Sum`/`Min`/`Max`, `Outgoing`, `Incoming`, `SignatureTraits`), `Traits.hpp` (`ResourceTraits` включая `Data::Tensor`, `ViewTraits`, `PartitionPolicy`, `BoundResource::keepAlive`, единая ленивая синхронизация `syncHost`/`markSynced` для `Data::Uniform` и `Data::Array`), `Function.hpp` (`Trigger` (`Always`/`Every`/`OnChange`), единая `Function` (`impl`/`implPart`/`add`/`repeat`/`when`/`every`/`whenChanged`/`bind`/`publish`), `fn`, `BoundPublication`, `ImplEntry`, `BackendImplFactory`), `ExecutorAPI.hpp` (`ExecArg`, `PartBinding`, `BackendExecutorAPI::reduceBuffer`), `Placement.hpp` (`ProgramPlacement`, `Placement`, `PlanTables`), `ComputeAPI.hpp` (`KernelRegistry`, `FunctionSourceAPI`, `ProgramHandle`, `ComputeAPI`), `Runtime.hpp` (однопоточный `Runtime : KernelRegistry` без мьютексов: каталог реализаций, триггерные подграфы `Trigger` с ленивой асинхронной оценкой на уровне DAG, авто-колокацией к потребителю и отделением от регулярных шагов `ops()`/`triggers()`, одночастная компиляция 1-частных листьев, авторебалансировка таблиц `PartitionPolicy::Rebalance`, `placement()`, `planTables()`, `programs()`, `setDetailedTimings()`, `read`, `topologyRevision`, `Compiled::stale/recompile`), `Parity.hpp` (`verifyBackendParity`, `benchBackends`) |
| `Compute.cpu` (`compute-cpu/`) | `Pass.hpp` (`CpuBackend`, `CpuExecMode`, `CpuPass`, `CpuArgBinding`, `BackendImplFactory<CpuPass>`), `Executor.hpp` (`CpuExecutor`, `Compute::Cpu::makeExecutor`, `Compute::Cpu::addDevice`), `Halo.hpp` (`Compute::Cpu::packField`, `unpackField`), `platform/` (`CpuCaps`, `supportedCaps`, `COMPUTE_TARGET_AVX2`) |
| `Compute.wgpu` (`compute-wgpu/`) | `Pass.hpp` (`WgpuBackend`, `WgpuPass`, `WgpuArgBinding`, `BackendImplFactory<WgpuPass>`), `Executor.hpp` (`WgpuExecutor`, `Compute::Wgpu::makeExecutor`, `Compute::Wgpu::addDevice`), `Halo.hpp` (`Compute::Wgpu::packField`, `unpackField`), `shaders/{FillF32,ReduceF32}.wgsl` |
