# ClassicMD

Пакет Lattice: `compose.cpp` собирает ветку классической MD. Остальное — обычные классы.

```text
ClassicMD:<name> [service]     Tasks::Loop — цикл шага; actions step, run <steps> (работа: run 100 --watch)
├── Queue:commands             очередь потока симуляции
├── Team:threads               потоки cpu0 для стадий шага: workers (0 — по одному на ядро), grain — строк на поток
├── AtomData:data              NamedSoA, Table (view/addRow)
├── AtomStorage:atoms          ParticleStorage, Table (view/addRow)
├── space                      Domain: коробка (origin, size) и SDF-форма сосуда
│   └── laws                   WallLaws: закон стенок law ∈ {hard, soft, open}; hard — restitution [0..1], soft — stiffness, range, exponent — данные
├── step                       Pipeline: всё между половинами интегратора, по порядку детей
│   ├── boundary               Pipeline
│   │   ├── wrap               Boundaries::Cpu::PeriodicWrap (BoundaryCondition) — заворот по периодическим осям
│   │   └── walls              HardWalls (BoundaryCondition) — выталкивание и отражение
│   └── forces                 Pipeline
│       ├── walls              SoftWalls (ForceField) — мягкий слой стенок
│       └── lj                 ForceFields::Cpu::PairForces (ForceField) — Леннард-Джонс между атомами: epsilon, sigma, cutoff
├── integrator                 слот IntegratorAPI: Verlet (dt, по умолчанию 0.002) — predict → step.run() → correct
└── simulation                 ClassicMD (shared ParticleSourceAPI, BoundarySourceAPI): шаг интегратора и публикация
```

Шаг ведёт интегратор: его схема решает, когда двигать частицы, а когда выполнить `step`.
`step` — конвейер узлов (`Lattice::Pipeline`, ядро). Его стадии реализуют контракты
`ParticleDynamics`: граничные условия (`BoundaryCondition`) — в `boundary`, силы
(`ForceField`, например стенки) — в `forces`; новая сила — узел в `forces`,
порядок — порядок детей. Интегратор — слот: реализации объявляют пакеты (`Verlet` — этот), одна
заполняет его сама, несколько — выбор `integrator`. `configure` пакета назначает стадии
(`Lattice::configurePipelines`) и отдаёт симуляции интегратор слота (`setIntegrator`):
симуляция от него не зависит, смена слота её не останавливает.

Объект ветки — цикл `Tasks::Loop`, сервис ветки: шагает `simulation` с периодом (по
умолчанию 16 мс) до остановки и между шагами выполняет команды очереди `commands`
(`Tasks::Queue`); `run <steps>` — работа из шагов подряд, без периода: её прогресс показывает
`run <steps> --watch`. Поток цикла —
единственный владелец состояния. Экспорты привязаны к очереди (`executeOn(commands)`). Без
цикла команды выполняются сразу у вызывающего.

Симуляция не знает о рендере и WGPU. Читателям она отдаёт опубликованные данные
(`Transfer::Source` в host-памяти домена `Nodes/self/cpu0`): после каждого шага — позиции
(колонки x, y, z) и виды (`DataId`, только при изменении), при смене коробки или формы —
границы (`Boundaries::Published`). Контракты — `ParticleDynamics::ParticleSourceAPI` и
`Boundaries::BoundarySourceAPI`; кто читает и где, симуляция не знает, в её поток читатели
не заходят.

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
Transfer::Cpu::Provider host{{1}};
ClassicMD::ClassicMD simulation{atoms, commands, host};
simulation.setIntegrator(&verlet);
Tasks::Loop loop{simulation, commands};
loop.runSteps(10); // без запущенного цикла — сразу у вызывающего
```

Тест `Compose_tests` собирает ветку настоящими пакетами (StdIo, Nodes, ClassicMD) и
проверяет, что шаги цикла двигают атомы и публикуют их.

```sh
xmake build ClassicMD.tests && xmake run ClassicMD.tests
```
