# ClassicMD

Пакет Lattice: `compose.cpp` собирает ветку классической MD. Остальное — обычные классы.

```text
ClassicMD:<name> [service]     Tasks::Loop — шагает step; action run <steps> (работа: run 100 --watch); экспорты steps (read-only count), sim_time (read-only)
├── Queue:commands             очередь потока симуляции
├── Team:threads               потоки cpu0 для стадий шага: workers (0 — по одному на ядро), grain — строк на поток
├── AtomData:data              Data::Rows — справочник элементов: одно поле, Table (view/addRow)
├── Atoms:atoms                поля частей (4 части): Pos, Vel, Force, InvMass, DataId; экспорты таблицы (TableAdapter)
├── space                      Boundaries::Cpu::Domain: SDF-форма сосуда (shape); коробка и периодичность — из формы
│   └── laws                   Boundaries::Cpu::WallLaws: law ∈ {hard, soft, open}; hard — restitution [0..1], soft — stiffness, range, exponent
├── interactions               стадии между половинами интегратора, по порядку дерева
│   ├── boundary
│   │   ├── wrap               Boundaries::Wrap (StageModelAPI) — заворот по периодическим осям; cpu — ядро
│   │   └── walls              Boundaries::WallConstraint — выталкивание и отражение; cpu
│   └── forces
│       ├── walls              Boundaries::WallForce — мягкий слой стенок; cpu
│       └── lj                 ForceFields::Pairs — Леннард-Джонс: epsilon, sigma, cutoff; cpu
├── step                       Pipeline: шаг целиком, по порядку детей
│   ├── integrator             слот IntegratorAPI: Integrators::Scheme (dt, по умолчанию 0.002), половины first и second — стадии с ядром cpu
│   ├── program                Parallel::Cpu::Executor: программа шага — first, interactions, second над всеми частями
│   └── publish                Pipeline: публикация полей частей после завершения шага
│       ├── particles          ParticleDynamics::ParticleSource<DataId> (shared ParticleSourceAPI): поля Pos и DataId частей — читателям, без копии
│       └── boundaries         Boundaries::Cpu::BoundaryPublisher (shared BoundarySourceAPI)
└── StepClock:clock            lock-free счётчик шагов и симуляционного времени (через afterRun-хук step; уведомляет Exports::markChanged)
```

Пакет — только композиция: классы шага лежат в библиотеках, `compose.cpp` описывает дерево. В
пакете остались данные атомов (`Atoms`, `AtomData`) и начальное заполнение
(`fillRegion` — временно, до генераторов). `compose()` — оглавление из `compose<Ветка>`; параметр — одна строка: поле и
сеттер-метод класса через `checked`, который переводит отказ сеттера (`std::expected`) в
отказ параметра. Умолчания — в классах, стартовые значения — в `config/ClassicMD.toml`.

Шаг — конвейер `step` (`Lattice::Pipeline`, ядро): программа шага, затем публикация. Стадия —
узел, чей объект — модель (`Parallel::StageModelAPI`: какие поля читает и пишет), а ребёнок
`cpu` — её ядро. Программа ([исполнение шага](../../docs/ru/articles/StepRuntime.md#программа-шага))
— стадии над каждой частью атомов: первая половина схемы, стадии ветки в порядке дерева
(`interactions`: граничные условия, затем силы), вторая половина. Новая сила — узел в
`forces`. Интегратор — слот: реализации объявляют пакеты (`Verlet`, `KDK` — этот), выбор —
`step.integrator` в конфигурации. `configure` пакета: конвейеры берут стадии из своих детей
(`configurePipelines`), программа — из дерева; новая схема попадает в программу до ухода старой.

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

Публикация исключает рабочие версии середины шага, но поля и части доставляются независимо:
общего атомарного набора одного шага у читателя пока нет. Согласованные наборы — отдельная
[задача](../../docs/ru/plans/Execution.md#исполнение-шага-на-устройствах-и-нодах).

```toml
[Startup]
ClassicMD.Universe1 = "on"
```

## Использование вне runtime

```cpp
ClassicMD::Atoms atoms{{.parts = 4, .capacity = 256}};
ClassicMD::fillRegion(atoms, memory, domain, 1000, 0.05f, 1.0f); // memory — Transfer::Cpu::Domain
float dt = 0.002f;
Integrators::VerletPredict predict{dt};
Integrators::Cpu::VerletPredict predictCpu{predict, atoms};
// … wrap, стенки, силы и вторая половина так же: модель и её ядро
Parallel::Cpu::Executor program{atoms.parts(), memory, team};
program.setStages({{&predict, &predictCpu}, /* … */ {&correct, &correctCpu}});
ParticleDynamics::ParticleSource<ClassicMD::DataId> particles{atoms, memory};
Lattice::Pipeline publish, step;
publish.setStages({&particles});
step.setStages({&program, &publish});
Tasks::Queue commands;
Tasks::Loop loop{step, commands};
loop.runSteps(10); // без запущенного цикла — сразу у вызывающего
```

Тест `Compose_tests` собирает ветку настоящими пакетами (StdIo, Nodes, ClassicMD) и
проверяет, что программа шага собрана из дерева в нужном порядке, а шаги цикла публикуют
частицы. `ClassicMD_tests` сверяет программу по четырём частям с прежним конвейером над одной
таблицей побитово.

```sh
xmake build ClassicMD.tests && xmake run ClassicMD.tests
```
