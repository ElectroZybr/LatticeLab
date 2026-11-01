# ClassicMD

Пакет Lattice: `compose.cpp` собирает ветку классической MD. Остальное — обычные классы.

```text
ClassicMD:<name> [service]     Tasks::Loop — шагает step; action run <steps> (работа: run 100 --watch)
├── Queue:commands             очередь потока симуляции
├── Team:threads               потоки cpu0 для стадий шага: workers (0 — по одному на ядро), grain — строк на поток
├── AtomData:data              NamedSoA, Table (view/addRow)
├── AtomStorage:atoms          ParticleStorage, Table (view/addRow)
├── space                      Boundaries::Cpu::Domain: коробка (origin, size) и SDF-форма сосуда (shape)
│   └── laws                   Boundaries::Cpu::WallLaws: law ∈ {hard, soft, open}; hard — restitution [0..1], soft — stiffness, range, exponent
├── interactions               Pipeline: всё между половинами интегратора, по порядку детей
│   ├── boundary               Pipeline
│   │   ├── wrap               Boundaries::Cpu::PeriodicWrap (BoundaryCondition) — заворот по периодическим осям
│   │   └── walls              Boundaries::Cpu::HardWalls (BoundaryCondition) — выталкивание и отражение
│   └── forces                 Pipeline
│       ├── walls              Boundaries::Cpu::SoftWalls (ForceField) — мягкий слой стенок
│       └── lj                 ForceFields::Cpu::PairForces (ForceField) — Леннард-Джонс: epsilon, sigma, cutoff
└── step                       Pipeline: шаг целиком, по порядку детей
    ├── integrator             слот IntegratorAPI, сам стадия: Verlet (dt, по умолчанию 0.002) — predict → interactions → correct
    └── publish                Pipeline: точка, где читатели получают согласованные данные
        ├── particles          ParticleDynamics::ParticlePublisher<DataId> (shared ParticleSourceAPI)
        └── boundaries         Boundaries::Cpu::BoundaryPublisher (shared BoundarySourceAPI)
```

Пакет — только композиция: классы шага лежат в библиотеках, `compose.cpp` описывает дерево. В
пакете остались данные атомов (`AtomStorage`, `AtomData`) и начальное заполнение
(`fillRegion` — временно, до генераторов). `compose()` — оглавление из `compose<Ветка>`; параметр — одна строка: поле и
сеттер-метод класса через `checked`, который переводит отказ сеттера (`std::expected`) в
отказ параметра. Умолчания — в классах, стартовые значения — в `config/ClassicMD.toml`.

Шаг — конвейер `step` (`Lattice::Pipeline`, ядро): сначала интегратор, затем публикация. Схема
интегратора решает, когда двигать частицы и когда выполнить `interactions`. Стадии
`interactions` реализуют контракты `ParticleDynamics`: граничные условия (`BoundaryCondition`)
— в `boundary`, силы (`ForceField`) — в `forces`. Новая сила — узел в `forces`, порядок —
порядок детей. Интегратор — слот: реализации объявляют пакеты (`Verlet`, `KDK` — этот), выбор —
`step.integrator` в конфигурации. `configure` пакета — одна строка `configurePipelines`: каждый
конвейер берёт стадии из своих детей, новая реализация слота попадает в `step` до ухода старой.

Объект ветки — цикл `Tasks::Loop`, сервис ветки: шагает `step` с периодом (по умолчанию 16 мс)
до остановки и между шагами выполняет команды очереди `commands` (`Tasks::Queue`);
`run <steps>` — работа из шагов подряд, без периода: её прогресс показывает
`run <steps> --watch`. Поток цикла — единственный владелец состояния. Экспорты привязаны к
очереди (`executeOn(commands)`). Без цикла команды выполняются сразу у вызывающего.

Симуляция не знает о рендере и WGPU. Читателям она отдаёт опубликованные данные
(`Transfer::Source` в host-памяти домена `Nodes/self/cpu0`): стадии `publish` в конце шага —
позиции (колонки x, y, z) и виды (`DataId`, только при изменении), при смене коробки или формы —
границы (`Boundaries::Published`). Контракты — `ParticleDynamics::ParticleSourceAPI` и
`Boundaries::BoundarySourceAPI`; кто читает и где, симуляция не знает, в её поток читатели не
заходят. Публиковать после другой стадии — переставить узел.

```toml
[Startup]
ClassicMD.Universe1 = "on"
```

## Использование вне runtime

```cpp
ClassicMD::AtomStorage atoms;
Lattice::Pipeline interactions, publish, step;
Integrators::Verlet verlet{atoms, interactions, team};
Transfer::Cpu::Provider host{{1}};
ParticleDynamics::ParticlePublisher<ClassicMD::DataId> particles{atoms, host};
publish.setStages({&particles});
step.setStages({&verlet, &publish});
Tasks::Queue commands;
Tasks::Loop loop{step, commands};
loop.runSteps(10); // без запущенного цикла — сразу у вызывающего
```

Тест `Compose_tests` собирает ветку настоящими пакетами (StdIo, Nodes, ClassicMD) и
проверяет, что `step` получил интегратор слота и публикацию, а шаги цикла публикуют частицы.

```sh
xmake build ClassicMD.tests && xmake run ClassicMD.tests
```
