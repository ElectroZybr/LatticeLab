# Зависимости модулей

Граф зависимостей пакетов и библиотек: `A --> B` — модуль A подключает B через `add_deps` в
своём `xmake.lua`. Выше — то, что опирается на нижнее: внизу инфраструктура и ядро Lattice,
наверху симуляция. Граф ведётся вручную; его изменение — изменение границ модулей
([правила](Rules.md#границы-модулей)).

## Слои

Что можно каждому слою — в [правилах](Rules.md#границы-модулей).

| Слой | Цвет | Модули |
| --- | --- | --- |
| Симуляция | оранжевый | ClassicMD, Generators |
| Инфраструктурные пакеты | фиолетовый | Graphics, Capture, Compute, Geometry (пакет), Nodes, Nodes-cli, Nodes-wgui, WindowManager, Serialization, StdIo, Actions, CLI, Checks, History, Journal, Telemetry, Theme, ParamSettings, Units, Wgui, Rgui, Rgui-dock, Lattice-wgui, Graphics-wgui, Journal-wgui, Terminal-wgui, CLI-wgui, Telemetry-wgui |
| Библиотеки симуляции | зелёный | Integrators, ForceFields, ParticleDynamics, Boundaries |
| Инфраструктура | голубой | Algorithms, Compute, Geometry, Machine, Data, Transfer, Wgpu, Control, Fabric, Topology, Tasks, Async, Json |
| Ядро Lattice | серый пунктир | Lattice — внешний, runtime |

## Граф

- Ребро — между модулями, а не между целями: `Boundaries.wgpu → Wgpu` — ребро
  `Boundaries → Wgpu`. Цели внутри модуля (`<Name>`, `.core`, `.cpu`, `.wgpu`, `.tasks`)
  зависят друг от друга свободно. Цели `.tests` и `.bench` рёбер не дают.
- Транзитивных рёбер нет: если B достижим из A через другие модули, прямой `add_deps` A → B
  на графе не рисуется. Прямые зависимости модуля — в его README.
- Ядро Lattice — runtime: от него зависят только пакеты. Заголовки ядра без runtime
  (`Table`, `Exception`, `Revision`…), которые берут библиотеки, и библиотеки Lattice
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

    ClassicMD --> Integrators & ForceFields & ComputePkg & Lattice
    Generators --> ParticleDynamics & Geometry & Lattice

    Graphics --> WindowManager & Machine & Geometry
    Capture --> Graphics
    ComputePkg["Compute"] --> Compute & Lattice
    GeometryPkg["Geometry"] --> Geometry & Lattice
    Nodes --> Machine & Transfer & Control & Fabric & Topology & Lattice
    Nodes-cli --> Nodes & CLI
    Serialization --> Lattice
    Serialization -. договорённость .-> StdIo
    WindowManager --> Actions & Lattice
    Actions --> Lattice
    StdIo --> Json & Lattice
    Checks & ParamSettings & History & Journal & Units & Telemetry --> Lattice
    Telemetry -. договорённость .-> Units
    Theme --> Lattice
    Wgui --> Actions & Json & Lattice
    Wgui -. договорённость .-> Theme
    Wgui -. договорённость .-> Units
    Rgui --> WindowManager & Machine & Lattice
    Rgui-dock --> Rgui & Lattice
    Lattice-wgui --> Wgui
    Lattice-wgui -. договорённость .-> ParamSettings
    Lattice-wgui & CLI -. договорённость .-> Serialization
    Graphics-wgui --> Wgui & Graphics
    Journal-wgui --> Wgui & Journal
    Telemetry-wgui --> Wgui & Telemetry
    Nodes-wgui --> Wgui & Nodes
    Terminal-wgui --> Wgui
    CLI-wgui --> CLI & Wgui & Terminal-wgui
    CLI --> Async

    %% симуляция над пакетами, инфраструктурные пакеты над библиотеками
    ClassicMD ~~~ Graphics & Nodes
    StdIo & Actions & CLI & Checks & Theme & Wgui ~~~ Integrators & ForceFields & Algorithms & Geometry

    Integrators --> ParticleDynamics & Compute
    ForceFields --> Boundaries
    ParticleDynamics --> Compute
    Boundaries --> ParticleDynamics & Geometry & Compute

    Algorithms --> Tasks
    Compute --> Data & Machine & Topology
    Geometry --> Data & Wgpu
    Machine --> Transfer
    Data --> Transfer
    Transfer --> Wgpu & Fabric
    Wgpu --> Tasks
    Control --> Async
    Fabric --> Async
    Tasks --> Async

    %% ядро внизу, рядом с Async
    Tasks & Json ~~~ Lattice

    class ClassicMD,Generators simulation
    class Graphics,Capture,ComputePkg,GeometryPkg,Nodes,Nodes-cli,Nodes-wgui,WindowManager,Serialization,StdIo,Actions,CLI,Checks,History,Journal,Telemetry,Theme,ParamSettings,Units,Wgui,Rgui,Rgui-dock,Lattice-wgui,Graphics-wgui,Journal-wgui,Terminal-wgui,CLI-wgui,Telemetry-wgui infrapackage
    class Integrators,ForceFields,ParticleDynamics,Boundaries simlib
    class Algorithms,Compute,Geometry,Machine,Data,Transfer,Wgpu,Control,Fabric,Topology,Tasks,Async,Json infra
    class Lattice core
```

## Нарушения

Активных нарушений графа зависимостей нет (ранее зафиксированные рёбра `Graphics → Boundaries`, `Graphics → ParticleDynamics`, `Nodes → CLI`, цикл `StdIo ⇄ Serialization` и прямые зависимости пакетов от `StdIo` разведены через `Lattice::DocumentIO` / `Lattice::FileVariants` и `Json`; см. [план инфраструктуры](plans/Infrastructure.md#границы-модулей)).
