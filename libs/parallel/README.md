# Parallel: области и зависимости операций

Первый общий контракт вычислений поверх Transfer, без runtime и автоматического выбора
устройства. `Parallel` — декларации Region/Access/Dependency; `Parallel.cpu` — явный
CPU-исполнитель через существующий `Tasks::Pool`. Ни Transfer, ни Data не зависят от Parallel.
Geometry использует этот контракт как внешний предметный потребитель.

## Стадии

`<parallel/Stage.hpp>`: стадия конвейера, которая объявляет, какие колонки читает и какие
пишет (`StageAPI` — `Lattice::PipelineAPI` с `access()`). Две стадии конфликтуют, если одна
пишет колонку, которую другая читает или пишет; тогда важен их порядок в конвейере.
`waves(stages)` раскладывает стадии по волнам: стадия идёт на волну позже последней более
ранней, с которой конфликтует, — стадии одной волны независимы и могут идти одновременно.

```cpp
Parallel::StageAccess access() const override {
    return {.reads = Parallel::columns<Pos::X, Pos::Y, Pos::Z>(), .writes = Parallel::columns<Force::X, Force::Y, Force::Z>()};
}
```

## Модель стадии и ядра

Модель стадии (`StageModelAPI`) говорит, какие поля она читает и пишет (`Parallel::fields<Pos,
Vel>()`) и какие строки видит (`Reach`: только себя, соседей в радиусе, все). Ядро на
устройстве — отдельный тип рядом с моделью: `Parallel::Cpu::KernelAPI::run(io, begin, end)` —
строки `[begin, end)` одной части. `PartIo` даёт ядру версии полей, которые оно читает
(`read<Tag>()`, чужой части — `read<Tag>(part)`), и буфер новой версии (`write<Tag>()`);
заполняет его исполнитель, прочитанные версии не меняются. `Parallel::Cpu::run(team, kernel, io)`
— все строки части, поделённые между потоками доли пула. На GPU — `Parallel::Wgpu::KernelAPI::record(commands,
io)`: работа над всеми строками части пишется в команды, `Parallel::Wgpu::PartIo` даёт поля
привязками (`Data::Wgpu::FieldView`), цель `Parallel.wgpu`; `timer`, если задан, меряет проходы
ядра на GPU. `Parallel::Wgpu::Uniforms` —
параметры на каждый запуск в буфере команд: записи буферов выполняются до submit, общий буфер
дал бы всем запускам значения последнего. Проект —
[исполнение шага](../../docs/ru/articles/StepRuntime.md#стадии-и-ядра).

```cpp
struct Drift final : Parallel::StageModelAPI {
    Parallel::StageAccess access() const override {
        return {.reads = Parallel::fields<Pos, Vel>(), .writes = Parallel::fields<Pos>()};
    }
};
struct CpuDrift final : Parallel::Cpu::KernelAPI {
    void run(const Parallel::Cpu::PartIo& io, size_t begin, size_t end) override {
        const auto pos = io.read<Pos>(), vel = io.read<Vel>();
        const auto next = io.write<Pos>();
        for (size_t i = begin; i < end; ++i) next.column<Pos::X>()[i] = pos.column<Pos::X>()[i] + dt * vel.column<Vel::X>()[i];
    }
};
```

## Программа шага

`Parallel::build(stages, parts)` превращает доступ стадий в программу: по инструкции на
стадию и часть, в порядке стадий. Вход инструкции — поле части и `producer`: инструкция этого
шага, записавшая версию, или `Input::StepStart` — версия, с которой шаг начался. Поле, которое
стадия пишет, она читает в своей части, только читаемое — во всех частях охвата (`All`, пока и
`Neighbors`). `StepStart<T>` в доступе — версия `T` начала шага, даже если поле уже переписали
(прошлые силы Verlet). Стадия без доступа (`std::nullopt`) — непрозрачная: одна инструкция-барьер
(`barrier`), она ждёт все инструкции до себя, все после ждут её. `Name` поля — тип тега (для исполнителя) и имя (для людей).

`Parallel::Cpu::Executor` (`PipelineAPI`) исполняет программу на одной дорожке CPU прямыми
вызовами: по инструкции берёт последние версии входов (`Data::Table`, домен `memory`), буферы
новых версий, вызывает ядро на строках части через долю пула и публикует выходы. Стадии —
пары модель и ядро или непрозрачная стадия `{.opaque = &publish}` — её `run()` на месте барьера
(`setStages`, из `configure`; ждёт конца шага), программа строится заново на
следующем шаге, `prepare()` модели — раз за шаг.

Гетерогенная перегрузка `Parallel::build(specs, parts, context)` принимает размещение частей
стадий по устройствам, список активных частей (`BuildContext::activeParts`) и множество доменов,
где уже резидентна начальная версия (`BuildContext::resident`), вставляя дедуплицированные
`InstructionKind::Copy` при реальном отсутствии версии в домене назначения, и отделяет точку
публикации `InstructionKind::Publish` (`publishReads`, без глобального барьера и `Copy`) от
жёстких барьеров `InstructionKind::Barrier` (`barrierReads`). Прозрачные таблицы
`<parallel/ProgramTables.hpp>` (`PlacementTable` с правилами `stage | parts | device` и
диапазонами `A..B`, и read-only `ProgramTable` с `readBinaryWindow` и замером `us` по инструкциям)
позволяют инспектировать и менять размещение в реальном времени. `Parallel::Hybrid::Program`
(`Parallel.wgpu`) исполняет программу по `cpu0` и `gpu0` поверх `Transfer::Versions` (без
отдельных самодельных пулов копирования, так что read-only поля вроде `InvMass` копируются один
раз), отправляет готовые GPU-стадии неблокирующим `Wgpu::CommandList`, параллельно исполняет
готовые CPU-инструкции (`cpu0 ∥ gpu0`), штампует заголовок `FieldSchema::Header` на GPU (при
смене буфера/строк), измеряет время стадий через `Wgpu::Timer`, поддерживает динамическое
переразбиение частей через `setRebalancer` (1 часть на устройство — BSP внутри устройства, DAG
между устройствами) и перестраивает программу только при смене стадий, версии `PlacementTable`
или `BuildContext`. Кроме того, `<parallel/Heft.hpp>` и `<parallel/Planner.hpp>` дают чистый
алгоритм `planHeft` (upward rank + insertion-based EFT), скользящую модель стоимости `CostModel`
(медианное окно по замерам `(stage, device, rows)` и `Copy`), профилирование установившегося
шага `evaluateSteadyStateProfile` / `evaluateSteadyStateMakespan`, политику `PlannerAPI`
(`ManualPlanner` / `HeftPlanner` с поддержкой внешней нагрузки устройств) и контракт
`SchedulableAPI` (`Parallel::Hybrid::Program`), позволяющий внешнему пакету `Scheduler`
наблюдать за всеми программами и управлять их `PlacementTable`.

```cpp
Parallel::Cpu::Executor program{atoms.parts(), memory, team};
program.setStages({{&predict, &predictCpu}, {&walls, &wallsCpu}, {&correct, &correctCpu}});
program.run(); // шаг
```

Узлы, которые видит программа в дереве, дают `Parallel::Part`: модель стадии и `Body` — место тела,
которое обёртка (схема интегратора) ставит между своими стадиями. Тело — подпрограмма
`Parallel::Sequence`: стадии её поддерева в порядке дерева встают на место `Body`. Обход дерева —
в `configure` пакета ([декоратор](../../docs/ru/articles/StepRuntime.md#программа-шага)).

## Проверки

```sh
xmake build -y Parallel.tests
xmake run Parallel.tests
```

Тесты: границы и конфликт областей, отображение в байты, существующая Replica и точная
версия, задержанный producer и доставка между CPU-доменами, отказ producer/worker/binder,
backpressure, пустой набор, публикация после всех частей, прежнее чтение при ReadWrite
и внешнее представление Geometry без изменения исполнителя.

`Operation/SumOperation`: float C=A+B, размеры — число элементов. Direct — прямой цикл
с готовыми spans, tasks4 — тот же kernel через Pool на 4 потоках, execute1/execute4 — полный
вызов с получением leases, проверкой/mapping, выделением/повторным использованием выхода
и публикацией. Подготовка входов и создание Pool вне измерения. `AcquireOperation` отдельно
измеряет получение двух точных leases, приватной записи и native views без kernel/publish.
Все варианты обхода используют один SumKernel без проверок на элемент.

Контрольный прогон `r0016` (`1415596d35`, 2026-10-28), медианы для 1 млн float:
direct 127.36 us, execute1 129.34 us, tasks4 62.35 us, execute4 46.14 us.
Получение двух leases/записи/native views — 227.96 ns; полный вызов для пустого ресурса —
474.93 ns (1 worker). Малые задачи существенно чувствительны к цене Pool: для 1000 float
direct 97.31 ns, execute1 534.17 ns, execute4 8.66 us. Число workers пока выбирается явно,
автоматического порога нет. Различие tasks4/execute4 не доказывает ускорение обёрткой:
выходные allocation и cache-поведение различаются, в замер входит шум планирования.
