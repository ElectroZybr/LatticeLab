# Зависимости модулей

Граф зависимостей пакетов и библиотек: `A --> B` — модуль A подключает B через `add_deps` в
своём `xmake.lua`. Выше — то, что опирается на нижнее: внизу инфраструктура и ядро Lattice,
наверху симуляция. Граф ведётся вручную; его изменение — изменение границ модулей
([правила](Rules.md#границы-модулей)).

## Слои

Что можно каждому слою — в [правилах](Rules.md#границы-модулей).

| Слой | Цвет | Модули |
| --- | --- | --- |
| Симуляция | оранжевый | ClassicMD |
| Инфраструктурные пакеты | фиолетовый | Graphics, Capture, Nodes, Nodes-wgui, Scheduler, Shell, Serialization, StdIo, Actions, CLI, Checks, History, Journal, Telemetry, Theme, ParamSettings, Units, Wgui, Lattice-wgui, Graphics-wgui, Journal-wgui, Terminal-wgui, CLI-wgui, Telemetry-wgui |
| Библиотеки симуляции | зелёный | Integrators, ForceFields, ParticleDynamics, Boundaries |
| Инфраструктура | голубой | Algorithms, Geometry, Parallel, Machine, Data, Transfer, Wgpu, Control, Fabric, Topology, Tasks, Async |
| Ядро Lattice | серый пунктир | Lattice — внешний, runtime |

## Граф

- Ребро — между модулями, а не между целями: `Boundaries.wgpu → Wgpu` — ребро
  `Boundaries → Wgpu`. Цели внутри модуля (`<Name>`, `.core`, `.cpu`, `.wgpu`, `.tasks`)
  зависят друг от друга свободно. Цели `.tests` и `.bench` рёбер не дают.
- Транзитивных рёбер нет: если B достижим из A через другие модули, прямой `add_deps` A → B
  на графе не рисуется. Прямые зависимости модуля — в его README.
- Ядро Lattice — runtime: от него зависят только пакеты. Заголовки ядра без runtime
  (`Table`, `Exception`, `PipelineAPI`…), которые берут библиотеки, и библиотеки Lattice
  (`lattice-logger`, `lattice-sysinfo`, `lattice-test`, `lbm-runner`) не рисуются.
- Пунктир — нарушение (ниже). «слой» — ребро, запрещённое слоями. «цикл» — нижний модуль
  подключает верхний; модуль стоит там, где должен быть после исправления. «интерфейс» —
  функциональный пакет зависит от интерфейса (CLI, Wgui): связь с интерфейсом — адаптер-пакет.
- «договорённость» — не нарушение: связь через runtime без `add_deps` (имена узлов, параметров, папки), пакет
  работает и без второго; записана в разделе «Граница» README зависящего пакета.
- Адаптер `<пакет>-wgui` без своего кода зависит от базового пакета только метаданными
  `lattice_package`, а не `add_deps`; такое ребро тоже рисуется: без базового пакета адаптер не загружается.
- Строки `~~~` только раскладывают: симуляция — над пакетами, инфраструктурные пакеты — над
  библиотеками, ядро — внизу.

```mermaid
flowchart TD
    classDef simulation stroke:#f97316,stroke-width:2px
    classDef infrapackage stroke:#8b5cf6,stroke-width:2px
    classDef simlib stroke:#22c55e,stroke-width:2px
    classDef infra stroke:#0ea5e9,stroke-width:2px
    classDef core stroke:#9ca3af,stroke-width:2px,stroke-dasharray:5 3

    ClassicMD --> Integrators & ForceFields & Machine & Lattice

    Graphics --> Shell & Machine
    Capture --> Graphics
    Graphics -. слой .-> Boundaries
    Graphics -. слой .-> ParticleDynamics
    Nodes --> Machine & Transfer & Control & Fabric & Topology & StdIo
    Nodes -. интерфейс .-> CLI
    Scheduler --> Parallel & Topology & Lattice
    Serialization --> StdIo & Data
    Serialization -. цикл .- StdIo
    Shell --> Actions
    Actions --> StdIo
    StdIo & Checks & ParamSettings & History & Journal & Units & Telemetry --> Lattice
    Telemetry -. договорённость .-> Units
    Theme --> StdIo
    Wgui --> Actions
    Wgui -. договорённость .-> Theme
    Wgui -. договорённость .-> Units
    Lattice-wgui --> Wgui
    Lattice-wgui -. договорённость .-> ParamSettings
    Lattice-wgui & CLI -. договорённость .-> Serialization
    Graphics-wgui --> Wgui & Graphics
    Journal-wgui --> Wgui & Journal
    Telemetry-wgui --> Wgui & Telemetry
    Nodes-wgui --> Wgui & Nodes
    Terminal-wgui --> Wgui
    CLI-wgui --> CLI & Wgui & Terminal-wgui
    CLI --> Async & StdIo

    %% симуляция над пакетами, инфраструктурные пакеты над библиотеками
    ClassicMD ~~~ Graphics & Nodes
    StdIo & Actions & CLI & Checks & Theme & Wgui ~~~ Integrators & ForceFields & Algorithms & Geometry

    Integrators --> ParticleDynamics
    ForceFields --> Boundaries
    ParticleDynamics --> Parallel
    Boundaries --> ParticleDynamics

    Algorithms --> Tasks
    Geometry --> Data
    Parallel --> Data
    Machine --> Transfer
    Data --> Transfer
    Transfer --> Wgpu & Fabric
    Wgpu --> Tasks
    Control --> Async
    Fabric --> Async
    Tasks --> Async

    %% ядро внизу, рядом с Async
    Tasks ~~~ Lattice

    class ClassicMD simulation
    class Graphics,Capture,Nodes,Nodes-wgui,Scheduler,Shell,Serialization,StdIo,Actions,CLI,Checks,History,Journal,Telemetry,Theme,ParamSettings,Units,Wgui,Lattice-wgui,Graphics-wgui,Journal-wgui,Terminal-wgui,CLI-wgui,Telemetry-wgui infrapackage
    class Integrators,ForceFields,ParticleDynamics,Boundaries simlib
    class Algorithms,Geometry,Parallel,Machine,Data,Transfer,Wgpu,Control,Fabric,Topology,Tasks,Async infra
    class Lattice core
```

## Нарушения

| Ребро | Что не так | Исправление |
| --- | --- | --- |
| `Graphics → Boundaries` | Инфраструктурный пакет зависит от библиотеки симуляции: `BoundaryMesher` строит поверхности и кромки по программе формы (`Program`, CPU-геометрия, `GpuGeometry` для неявных участков), `composeWalls` ищет `BoundarySourceAPI` | [Graphics без библиотек симуляции](plans/Infrastructure.md#границы-модулей) |
| `Graphics → ParticleDynamics` | Инфраструктурный пакет зависит от библиотеки симуляции: `composeSpheres` ищет `ParticleSourceAPI` | [Graphics без библиотек симуляции](plans/Infrastructure.md#границы-модулей) |
| `Nodes → CLI` | Функциональный пакет зависит от интерфейса: сеть нод выполняет удалённые строки через `CommandDispatcher` и `CaptureTerminal`, сессии — `cli/Remote.hpp`, `cli/Terminal.hpp`, терминалы в ветке CLI, действие `session` вызывает `CLI::openSession` | [Nodes без CLI](plans/Infrastructure.md#границы-модулей) |
| `StdIo → Serialization` | Цикл StdIo ⇄ Serialization: `StdIo` подключает `Serialization.core` ради `Serializer`, тот — `stdio/IOSubsystem.hpp`; так же `Serialization.tests` подключает `StdIo` | [Serialization — свой пакет](plans/Infrastructure.md#границы-модулей) |
