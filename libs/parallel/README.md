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

## Области и версии

`Region::whole(extent)` и `Region::range(extent, offset, count)` описывают логические
записи. Диапазоны полуоткрытые, пустые допустимы, выход за extent и переполнение отклоняются.
`Region::unknown(extent)` обозначает ещё не разрешённую выборку: пересечение считается
возможным. Это не готовый индексный view. Смещения здесь не являются байтами.

`Access` содержит DatasetId ресурса, schema, Region, режим Read/Write/ReadWrite и,
для чтения, точный Stamp. Декларация ReadWrite задаёт входную версию и запись в приватный
результат, а не разрешение менять опубликованную Replica. Reduce пока не реализован:
для него нужен контракт оператора, начального значения и порядка/воспроизводимости.

Read/Read совместимы. Для одного Dataset потенциальное пересечение с записью означает
конфликт; разные schema не доказывают непересечение. `validateConcurrentWrites()` отвергает
пересекающиеся или неизвестные области писателей. Эта проверка не строит DAG, не назначает
workers и не сливает результаты разных Source. Доступы относятся к одному контексту
декларации; сравнение консервативно и не оптимизирует зависимости разных immutable версий.

`Dependency{snapshot, region}` удерживает точный вход, даже если его producer ещё Pending.
`acquire()` возвращает пустой результат до готовности и сообщает Failed исключением.
`acquire(deliveredSnapshot)` принимает другое размещение только с теми же Stamp/Layout.
Это проверка уже доставленного снимка, а не новый транспорт или exact-запрос к Link.
Готовый lease существующей Replica проверяется через `dependency.access().validate(lease)`.
Новый latest не подменяет выбранный вход. Сам lease удерживается вызывающим кодом;
для асинхронного потребителя используется существующий `releaseAfter(completion)`.

Тип данных отображает области в native-представление или байты: например,
`Data::ArrayView<T>::byteRange(extent, offset, count)` проверяет границы и выдаёт ByteRange.
Parallel не знает размеров элементов, колонок, геометрии или сетевого формата. Schema
сейчас — native-идентификатор раскладки Transfer/Data; переносимая схема и изменение формы
остаются отдельной работой. Частичных Replica/версий отдельных областей пока нет.

## Явное CPU-исполнение

```cpp
#include <parallelcpu/Execute.hpp>
#include <data/Array.hpp>

// aSnapshot/bSnapshot уже выбраны владельцем операции; c — Data::Array<float>.
std::array inputs{
    Parallel::Dependency{aSnapshot, Parallel::Region::whole(c.size())},
    Parallel::Dependency{bSnapshot, Parallel::Region::whole(c.size())}
};
auto output = Parallel::Access::write(c.source().dataset(), c.layout().schema,
                                      Parallel::Region::whole(c.size()));
auto result = Parallel::Cpu::execute(pool, 4, c.source(), output, inputs,
    [&](std::span<const Transfer::ReadLease> reads, Transfer::WriteLease& write) {
        auto a = Data::Cpu::ArrayAccess<float>::read(reads[0]).values();
        auto b = Data::Cpu::ArrayAccess<float>::read(reads[1]).values();
        auto out = Data::Cpu::ArrayAccess<float>::write(write).values();
        if (a.size() != c.size() || b.size() != c.size() || out.size() != c.size())
            throw std::runtime_error("sum shape mismatch");
        return [=](size_t begin, size_t end) {
            for (size_t i = begin; i < end; ++i) out[i] = a[i] + b[i];
        };
    });
```

Результат — WaitingInputs, Backpressure или Published со Snapshot. При ожидании входа
исполнитель не выделяет выход, не вызывает binder и не блокирует поток. Ошибка готового
входа сообщается даже при другом Pending входе. При нехватке буферов следует повторить
операцию после существующего `Source::whenWritable()`; это подсказка, не резервирование. Закрытый Source отклоняется ошибкой.

Когда входы готовы, исполнитель закрепляет их leases, получает приватный Write Source
и один раз вызывает binder. Binder устанавливает native-доступ, проверяет тип/форму и
соответствие объявленным областям. Возвращённое ядро принимает `[begin,end)`; уже существующий
Tasks::Pool делит работу. Ядро с `run(pool, workers)` делит работу само, например scan или
reduce из [Algorithms](../algorithms/README.md). Ядро обязано соблюдать заявленные области, ограничения backend
на параллельную запись и полностью заполнить выход. Декларации не являются защитой памяти.

Первый исполнитель принимает только whole-resource Write выхода; диапазоны уже участвуют
в декларациях и проверках конфликтов. ReadWrite исполняется как явный Read старого снимка
и Write полного нового результата того же Dataset; сохранение остальных данных делает
ядро/binder. Частичная запись с автоматическим сохранением базы пока не поддержана.
Если типу нужна проверка перед публикацией, возвращённое ядро предоставляет `validate()`.
Geometry-тест проверяет индексы меша таким способом; executor не знает о мешах.

`execute` вызывается в контексте владельца Source. Готовое CPU-вычисление синхронно:
Pool возвращает управление после всех workers, затем вызывается validate и publish.
При ошибке начатые части дожидаются, не начатые пропускаются; приватная запись освобождается, прежняя
версия остаётся опубликованной. Leases живут до завершения всех частей, отдельные потоки,
Replica, версии, очереди и искусственный Completion здесь не создаются. Долгое вычисление
нельзя выполнять из `maintain`; запуск в очереди владельца остаётся ответственностью композиции.

Этот executor не переносит данные и не читает чужое устройство неявно. Другой CPU-домен
должен сначала доставить снимок через Transfer, после чего проверяется точный вход.
Неподдерживаемое native-хранилище отклоняется binder, без скрытого readback. Планировщик,
GPU executor, зависимости от ещё не опубликованного выхода DAG и Reduce — следующие этапы.

## Проверки и замеры

```sh
xmake build -y Parallel.tests Parallel.bench
xmake run Parallel.tests
lbm run Parallel Operation --save -m "Explicit CPU access and execution"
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
