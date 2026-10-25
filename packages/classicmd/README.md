# ClassicMD

Пакет Lattice: `compose.cpp` собирает ветку классической MD. Остальное — обычные классы.

```text
ClassicMD:<name> [service]     ClassicMD (shared ParticleSystemAPI) → atoms, commands, space
│                              param cell_size, action step
├── Queue:commands             очередь потока симуляции
├── AtomData:data              NamedSoA, Table (view/addRow)
├── AtomStorage:atoms          ParticleStorage, Table (view/addRow)
├── space                      Domain: коробка (origin, size) и SDF-форма сосуда
│   └── laws                   BoundaryLaws: законы стенок (restitution [0..1])
├── step                       Pipeline: всё между половинами интегратора, по порядку детей
│   ├── boundary               Pipeline
│   │   └── walls              CallStage<BoundaryLaws>::constrain — заворот, выталкивание
│   └── forces                 Pipeline
│       └── walls              CallStage<BoundaryLaws>::addForces — мягкие стенки
└── integrator                 слот IntegratorAPI: Verlet (dt) — predict → step.run() → correct
```

Шаг ведёт интегратор: его схема решает, когда двигать частицы, а когда выполнить `step`.
`step` — конвейер узлов (`Lattice::Pipeline`, ядро): новая сила — узел в `forces`, порядок —
порядок детей. Интегратор — слот: реализации объявляют пакеты (`Verlet` — этот), одна
заполняет его сама, несколько — выбор `integrator`. `configure` пакета назначает стадии
(`Lattice::configurePipelines`) и отдаёт симуляции интегратор слота (`setIntegrator`):
симуляция от него не зависит, смена слота её не останавливает.

`ClassicMD::run()` шагает симуляцию с периодом (по умолчанию 16 мс) до `requestStop` и
между шагами выполняет команды очереди `commands` (`Tasks::Queue`). Поток `run` —
единственный владелец состояния. Экспорты привязаны к очереди (`executeOn(commands)`).
Копия частиц и границ для рендера — тоже команды. Без `run` команды выполняются сразу
у вызывающего.

Симуляция не знает о рендере и WGPU. Для читателей она публикует себя как
`ParticleSystemAPI`: частицы и `boundaries()` (коробка, программа, версия).

```toml
[Startup]
ClassicMD.Universe1 = "on"
```

## Использование вне runtime

```cpp
ClassicMD::AtomStorage atoms;
Integrators::Verlet verlet{atoms};
Lattice::CallStage<Integrators::Verlet> predict{verlet, &Integrators::Verlet::predict};
Lattice::CallStage<Integrators::Verlet> correct{verlet, &Integrators::Verlet::correct};
Lattice::Pipeline step;
step.setStages({&predict, &correct});
Tasks::Queue commands;
ClassicMD::ClassicMD simulation{atoms, step, commands};
simulation.step();
```

```sh
xmake build ClassicMD.tests && xmake run ClassicMD.tests
```
