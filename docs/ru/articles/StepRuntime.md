# Исполнение шага на устройствах и нодах

Проект собственного исполнения шага. Стадия идёт там, где планировщик посчитает выгоднее с
учётом перемещений. Программа шага строится один раз и повторяется. Работа перераспределяется
по реальной нагрузке и переживает потерю ноды. Целевое устройство ресурсов и маршрутов описано
в [Placement](Placement.md); эта статья — конкретная сборка: решения, API (ориентировочно),
чьи алгоритмы берём и где лежит их код. Ход работ —
[план](../plans/Execution.md#исполнение-шага-на-устройствах-и-нодах).

Runtime свой, алгоритмы чужие. Charm++, StarPU, Legion и PaRSEC не встраиваются: у каждого свой
планировщик и потоки, а GPU-бэкенды — CUDA, HIP или OpenCL; WGPU нет ни у одного
([сравнение](DataTransferAlternatives.md), [PaRSEC и WGPU](PaRSECWgpu.md)). Их проверенные
алгоритмы переписываются на наши типы. Ссылки на код закреплены коммитами
([источники](#источники)), локальные копии лежат в `experiments/`.

## Цель

- Стадия идёт на CPU, GPU или другой ноде — там, где раньше закончится с учётом довоза входов.
- Разные стадии режут данные на части разного размера.
- Переносы идут параллельно с расчётом.
- Программа шага строится один раз, повторяется тысячи шагов и подстраивается по замерам.
- Перегруженное устройство отдаёт работу, а не задерживает шаг.
- Падение ноды не останавливает симуляцию: работа продолжается с последней контрольной точки.

## Опорные контракты

| Часть | Где | Что даёт |
| --- | --- | --- |
| Версии и удержание | [Source.hpp:11](../../../libs/transfer/transfer/Source.hpp#L11) | неизменяемые версии, `ReadLease`, `releaseAfter` |
| Размещение в домене | [Replica.hpp:12](../../../libs/transfer/transfer/Replica.hpp#L12) | видимая версия, пул буферов домена, внешний кандидат без копии |
| Точная версия | [Link.hpp:55](../../../libs/transfer/transfer/Link.hpp#L55) | `request(snapshot)`: доставка именно этой версии, очередь, отмена |
| Транспорт | [Transport.hpp:25](../../../libs/transfer/transfer/Transport.hpp#L25) | `start(TransferJob)`: CPU↔CPU, CPU↔GPU, GPU↔GPU, full и delta |
| Проекция | [Projection.hpp:15](../../../libs/transfer/transfer/Projection.hpp#L15) | часть версии: колонки, строки |
| Точные зависимости | [Access.hpp:69](../../../libs/parallel/parallel/Access.hpp#L69) | `Dependency` держит точный снимок, даже пока он Pending |
| Массив на CPU и GPU | [Array.hpp:27](../../../libs/data/data/Array.hpp#L27) | одна версия, разный доступ (`Cpu`/`Wgpu::ArrayAccess`) |
| Ядро GPU над версиями | [Run.hpp:24](../../../libs/data/datawgpu/Run.hpp#L24), [Kernel.hpp:20](../../../libs/wgpu/wgpu/Kernel.hpp#L20) | выход публикуется, когда GPU закончит |
| Время GPU | [Timer.hpp:21](../../../libs/wgpu/wgpu/Timer.hpp#L21) | timestamp queries |
| Завершение GPU | [Device.hpp:96](../../../libs/wgpu/wgpu/Device.hpp#L96) | `onSubmittedWorkDone` без ожидания |
| Пул CPU | [Pool.hpp:33](../../../libs/tasks/tasks/Pool.hpp#L33) | `forPartitions` — блокирующий: ждёт все части |
| Работа | [Job.hpp:14](../../../libs/async/async/Job.hpp#L14) | завершение, прогресс, отмена |
| Устройства | [CpuDevice.hpp:32](../../../libs/machine/machine/CpuDevice.hpp#L32), [GpuDevice.hpp:28](../../../libs/machine/machinewgpu/GpuDevice.hpp#L28) | домен памяти и исполнитель устройства |
| Связь нод | [Channel.hpp:35](../../../libs/control/control/Channel.hpp#L35) | запросы и события по ZeroMQ |
| Доступ стадий | [Stage.hpp:13](../../../libs/parallel/parallel/Stage.hpp#L13) | колонки чтения и записи |

## Решения

1. **Стадия — задача над версиями.** Она читает точные версии и пишет новые, опубликованное не
   меняется. Поэтому задачу можно поставить на любое устройство, запустить повторно в другом
   месте (медленный сервер, упавшая нода) и перекрыть переносы с расчётом по завершениям.
2. **Единица версии — поле части.** Поле — колонки, которые всегда пишутся вместе: `Pos`
   (x, y, z), `Vel`, `Force`, `PrevForce`; скалярные поля — `Kind`, `InvMass`. Часть — диапазон
   строк. Буфер поля части — блоки колонок по ёмкости части: `[x…][y…][z…]`. Неизменённое поле
   сохраняет версию: стадия, которая пишет силы, не копирует позиции. На GPU поле — одна
   привязка.
3. **Дом версии — домен, где она записана.** Обратно её никто не копирует; копии в других
   доменах — кэш.
4. **Реализации стадии — отдельные типы рядом с моделью:** `Boundaries::WallConstraint` (что
   читает и пишет), `Boundaries::Cpu::WallConstraint`, `Boundaries::Wgpu::WallConstraint`.
   Планировщик видит все.
5. **Частей больше, чем устройств,** 4–8 на устройство. Балансировка переносит части, а не
   переразбивает данные; пока одна часть едет, другая считается.
6. **Программа строится один раз и повторяется.** Пересборка — при изменении композиции и по
   замерам с гистерезисом. По правилу [Placement](Placement.md#когда-пересчитывать) автоматическая пересборка
   разрешена с порогом выигрыша и минимальным интервалом.

## Данные: поля частей

```cpp
Data::Table atoms{{.parts = 8, .capacity = 16384}};
atoms.add<Pos>();                                // поле: Transfer::Versions на каждую часть
atoms.setRows(part, rows);                       // строки части, без новой эпохи
auto write = atoms.field<Pos>(part).write(cpu);  // буфер в домене писателя
auto pos = Data::Cpu::write<Pos>(*write, atoms.rows(part)); // pos.column<Pos::X>() — span
auto version = atoms.field<Pos>(part).publish(std::move(*write));
auto there = atoms.field<Pos>(part).read(version, gpu);     // именно эта версия на GPU
```

- `Data::Table` — единственная таблица: та же для справочников (одна часть, `Data::Rows` как
  `Lattice::Table`) и для данных рендера. Колонки поля объявляет его тег
  (`using Columns = std::tuple<X, Y, Z>`) или список во время работы; Data их только
  раскладывает: блоками по ёмкости, заголовок со строками — в конце буфера. Подвижные строки —
  понятие частиц, оно в ParticleDynamics, не в Data.
- На пару (часть, поле) — `Transfer::Versions`: один `Source` (порядок версий), пул буферов в
  каждом домене-писателе и на каждую пару доменов `Replica` с `Link` только точных запросов
  (`LinkOptions::latest = false`). Везёт транспорт домена читателя, а если он не умеет эту
  пару — домена версии (GPU → CPU).
- Ёмкость части задаёт программа, число строк хранится у части. Смена числа строк —
  не новая эпоха ([ёмкость вместо размера](Placement.md#что-для-этого-нужно)).
- Пул на (часть, поле, домен): 2 буфера — пишется новая версия, читается прошлая; 3 — если
  читатель держит версию дольше шага (рендер). Бюджет домена —
  [память под неизменяемость](../plans/Data.md#передача-данных).
- Виды: на CPU — `span` колонок поля, ядра остаются как сейчас; на GPU — привязка буфера и
  смещения колонок.
- Лимит `maxStorageBuffersPerShaderStage` адаптера должен покрывать поля стадий: Verlet
  `correct` читает и пишет `Vel`, `Force`, `PrevForce`, `InvMass` — четыре привязки.

## Что, когда и куда копируется

| Что | Когда | Куда | Как | Образец |
| --- | --- | --- | --- | --- |
| Вход задачи, которого нет в её домене | как только производитель опубликовал версию, до начала задачи | Replica домена задачи | `TransferJob` транспорта пары доменов из самой дешёвой копии | StarPU: выбор источника [`_starpu_select_src_node`](https://github.com/starpu-runtime/starpu/blob/5d217c323bb38257c3007eef58bc2f236b257a1d/src/datawizard/coherency.c#L39), предвыборка при назначении [dmda :355](https://github.com/starpu-runtime/starpu/blob/5d217c323bb38257c3007eef58bc2f236b257a1d/src/sched_policies/deque_modeling_policy_data_aware.c#L355), [`starpu_prefetch_task_input_for_prio`](https://github.com/starpu-runtime/starpu/blob/5d217c323bb38257c3007eef58bc2f236b257a1d/src/datawizard/coherency.c#L1107) |
| Гало | так же | так же | только строки у границы: Region → Projection | [соседство и halo](Placement.md#соседство-и-halo) |
| Результат задачи | не копируется | остаётся в домене записи | — | StarPU: запись делает копию единственной (OWNER), [coherency.h:39](https://github.com/starpu-runtime/starpu/blob/5d217c323bb38257c3007eef58bc2f236b257a1d/src/datawizard/coherency.h#L39) |
| Старые копии | при нехватке бюджета | вытесняются | LRU; закреплённые и единственная копия нужной версии не трогаются | StarPU [`_starpu_memchunk_recently_used`](https://github.com/starpu-runtime/starpu/blob/5d217c323bb38257c3007eef58bc2f236b257a1d/src/datawizard/memalloc.c#L1881), [reclaim](https://github.com/starpu-runtime/starpu/blob/5d217c323bb38257c3007eef58bc2f236b257a1d/src/datawizard/memalloc.c#L1169) |
| Публикация для читателей | в согласованной точке, обычно конец шага | домены читателей | набор версий всех частей шага N; Link exact или latest | [согласованные наборы](../plans/Data.md#передача-данных) |
| Контрольная точка | раз в K шагов | нода-приятель | все поля частей; держится до следующей точки | Charm++ [`ckmemcheckpoint.C`](https://github.com/charmplusplus/charm/blob/01b5fd7bb858b24bce6f297973ce700b55ca4304/src/ck-core/ckmemcheckpoint.C#L1-L37) |
| Переезд части | после балансировки | новый дом | обычный довоз входа: следующая задача части читает версию из старого дома | — |
| Длинная копия | всегда | по маршруту | кусками; куски идут по переходам одновременно | Realm: IB по 64 КБ [transfer.cc:49](https://github.com/StanfordLegion/legion/blob/aea587e157abff12f7d089c81f29cd3a8b993a2b/realm/src/realm/transfer/transfer.cc#L49), учёт кусков [`update_bytes_read`/`write`](https://github.com/StanfordLegion/legion/blob/aea587e157abff12f7d089c81f29cd3a8b993a2b/realm/src/realm/transfer/channel.cc#L1846-L1880) |

Маршрут — прямой транспорт пары доменов, если он есть; иначе через host-память или staging.
Образцы: StarPU [`_starpu_determine_request_path`](https://github.com/starpu-runtime/starpu/blob/5d217c323bb38257c3007eef58bc2f236b257a1d/src/datawizard/coherency.c#L308)
(переход через отображаемую память); Realm [`find_shortest_path`](https://github.com/StanfordLegion/legion/blob/aea587e157abff12f7d089c81f29cd3a8b993a2b/realm/src/realm/transfer/lowlevel_dma.cc#L666)
и [`find_best_channel_for_memories`](https://github.com/StanfordLegion/legion/blob/aea587e157abff12f7d089c81f29cd3a8b993a2b/realm/src/realm/transfer/transfer.cc#L2678)
по полосе и задержке каналов ([`SupportedPath`](https://github.com/StanfordLegion/legion/blob/aea587e157abff12f7d089c81f29cd3a8b993a2b/realm/src/realm/transfer/channel.h#L768)).

## Стадии и ядра

```cpp
// libs/parallel
struct StageModelAPI {                      // что стадия читает и пишет
    virtual StageAccess access() const = 0; // поля и соседство: Rows | Neighbors(r) | All
    virtual void prepare() {}               // раз за шаг, до ядер
};
namespace Cpu  { struct KernelAPI { virtual void run(const PartIo&, size_t begin, size_t end) = 0; }; }
namespace Wgpu { struct KernelAPI { virtual void record(::Wgpu::CommandList&, const PartIo&) = 0; }; }
```

```cpp
// compose.cpp ClassicMD: стадия — узел, чей объект — модель; ядра — её дети
auto walls = boundary.branch("walls");
auto model = walls.construct<Boundaries::WallConstraint, Parallel::StageModelAPI>(laws);
walls.emplace<Boundaries::Cpu::WallConstraint, Parallel::Cpu::KernelAPI>("cpu", model, atoms);
```

- Ядро CPU — функция над строками части, пул делит их как сейчас (`Team`). Ядра уже работают над
  колонками: [`Walls::Columns`](../../../libs/boundaries/boundariescpu/Walls.hpp#L45),
  [`addPairForces`](../../../libs/forcefields/forcefieldscpu/Pairs.hpp#L22).
- Ядро GPU записывает команды; выход публикуется по завершению очереди, как в
  [`Data::Wgpu::run`](../../../libs/data/datawgpu/Run.hpp#L24).
- Интегратор отдаёт стадии до и после `interactions` (Verlet: `predict` | `correct`; KDK:
  `kickDrift` | `kick`) и сам их не вызывает. Иначе половины нельзя разместить отдельно. Схема
  (`ParticleDynamics::IntegratorAPI`) — узел слота, половины — её дети; первые `before()` идут
  до остальных стадий шага.
- Соседство: `Rows` — строка видит только себя (стенки, интегратор, wrap); `Neighbors(r)` —
  гало в радиусе (сетка соседей); `All` — все части (Леннард-Джонс перебором).
- Состояние шага — поля частей, генерация пишет поля. `ParticleStorage` и стадии над одной
  таблицей удалены; их замеры — прогоны `r0019`–`r0021` в `lbm`.

Половины Verlet и KDK, wrap, жёсткие и мягкие стенки, Леннард-Джонс перебором работают над
полями частей на CPU и GPU ([`Boundaries::Wgpu`](../../../libs/boundaries/boundarieswgpu/Stages.hpp)).
Читатели получают поля частей, опубликованные
в конце шага (`Data::Publication`), без копии; рендер рисует по частям. Поля доставляются
независимо: общий атомарный набор шага — целевой контракт публикации, а не гарантия
текущей `Publication` ([план](../plans/Execution.md#исполнение-шага-на-устройствах-и-нодах)).

## Программа шага

Программа — шаблон из инструкций, как `PhysicalTemplate` Legion
([template.h:110](https://github.com/StanfordLegion/legion/blob/aea587e157abff12f7d089c81f29cd3a8b993a2b/runtime/legion/tracing/template.h#L110);
виды инструкций — [instructions.h:86–431](https://github.com/StanfordLegion/legion/blob/aea587e157abff12f7d089c81f29cd3a8b993a2b/runtime/legion/tracing/instructions.h#L86-L431)).

```text
# ориентировочно
run     walls.cpu  part 3  in Pos@2 Vel@0  out Pos Vel
copy    Pos part 3  cpu0 → gpu0             after run walls part 3
run     lj.wgpu    part 3  in Pos@3[all]    out Force
publish particles  Pos Kind  all parts      end of step
```

Программа — данные, а не текст: планировщик строит объект, исполнитель его выполняет, текст
выше — только печать (CLI `program`). Своего языка нет, инструкции — структуры.

**Программа — компиляция поддерева, а не второй способ его описать.** Порядок задаёт дерево, как
у конвейера ядра: он даёт смысл «как если бы стадии шли подряд». Исполняется программа по
зависимостям из доступа стадий — так устроены Legion и процессор с внеочередным исполнением.
Автор пишет дерево, слоты и реализации; программу руками не пишут, иначе порядок, замена
реализаций, retire и пересборка велись бы второй раз рядом с Lattice.

```text
interactions                           ← тело шага, его привязывает модель (ClassicMD)
├── boundary: wrap, walls
└── forces: walls, lj
Program:step                           ← сам шаг и его исполнитель
├── IntegratorAPI:integrator::Verlet   ← декоратор
│   ├── VerletPredict:predict          → Run: доступ известен — части, размещение, копии
│   ├── Body:body                      → здесь встраиваются стадии тела
│   └── VerletCorrect:correct
└── Pipeline:publish                   → непрозрачная стадия: барьер
    ├── particles
    └── boundaries
```

- **Узел `Program`** — реализация `PipelineAPI` в `libs/parallel`, как `Pipeline` ядра, и
  выбирается так же. Ядро не меняется; обычный `Pipeline` остаётся там, где программа не нужна.
- **Стадия с объявленным доступом** (`StageModelAPI`) — полноценная инструкция: части,
  размещение, перекрытие.
- **Непрозрачная стадия** (только `run()`) — инструкция с доступом «всё», то есть барьер: всё до
  неё закончилось, после — не началось. Любой конвейер работает без изменений; выигрыш растёт по
  мере того, как стадии объявляют доступ, а барьеры видны в трассе.

**Схема интегратора — декоратор:** оборачивает тело своими стадиями.

```text
Verlet(body) = predict; body; correct
KDK(body)    = kick+drift; body; kick
RK4(body)    = body; комбинация; body; комбинация; body; комбинация; body; итог
```

Схема не знает, что оборачивает: она ставит узел `Body` там, где идёт тело, и получает тело
через Context по роли; модель привязывает к шагу своё (`interactions` у ClassicMD). Программа при
сборке разворачивает `Body` в стадии тела — в каждом месте, где он стоит. Отдельного контракта
вроде `before()` нет: порядок — дерево.

Почему тело не вложено в схему:

- **Кто собирает.** Поддерево слота собирает реализация: вложенные силы собирала бы Verlet и
  знала бы стенки и Леннард-Джонса, каждая схема — заново. Вклиниться в чужую реализацию модель в
  Lattice не может.
- **Смена схемы.** Verlet → KDK отправляет поддерево слота в retire: вложенные силы
  пересоздавались бы с параметрами, буферами и GPU-ресурсами. Схема — численный метод, силы —
  физика модели; это разные оси.
- **Несколько пересчётов.** RK4 считает силы четыре раза, RESPA быстрые чаще медленных: вложенное
  тело — четыре копии поддерева с параметрами, которые надо держать одинаковыми; `Body` — одно
  описание и четыре места.
- **Свой композиции нет.** Зависимость `Body` от тела записывает ядро: удалили тело — `Body` в
  retire, программа пересобирается.

Тем же способом — другие обёртки без нового механизма: подшаги (тело ×N), раз в K шагов
(термостат, контрольная точка), гало вокруг расчёта (обмен до тела, сборка после). В «языке»
программы три вещи: последовательность (порядок дерева), тело (подстановка) и барьер
(непрозрачная стадия).

```cpp
// libs/parallel/parallel/Program.hpp — сейчас: только run, одна дорожка
struct Input { Name name; uint32_t part; uint32_t producer; }; // producer — инструкция или StepStart
struct Instruction {
    uint32_t stage, part;
    std::vector<Input> inputs;
    std::vector<Name> outputs;
    std::vector<uint32_t> after;         // номера инструкций, которых ждёт
};
struct Program { std::vector<Instruction> instructions; size_t parts; };
Program build(std::span<const StageAccess> stages, size_t parts);
```

Дальше инструкция — работа на ресурсах: что исполнить, зависимости и прогноз (начало и
длительность), у программы — условия верности и ревизия.

```cpp
// ориентировочно
struct Instruction {
    std::variant<Run, Copy> what;        // Run — стадия; Copy — поле части по маршруту Topology
    uint32_t part;
    std::vector<Input> inputs;
    std::vector<uint32_t> after;
    Estimate estimate;                   // у Copy — по звеньям
};
```

- **Копия в расписании — такая же работа**, как задача: входы, зависимости, ресурсы, прогноз и
  факт. Планировщик и трасса видят их одинаково.
- **Но копия — не стадия.** Её никто не объявляет: она следует из размещения (поле записано в
  `cpu0`, читают на `gpu0`), и узлы-копии в дереве пришлось бы пересобирать при каждой смене
  размещения — вторая композиция поверх Lattice. Новой версии она не создаёт, а кладёт ту же в
  другой домен: копию можно выбросить, вытеснить или начать заранее. Цена — из Topology по байтам
  и рёбрам, а не из истории реализации.
- **Ресурсы.** Где идёт `Run`, задаёт размещение: исполнитель своего устройства. `Copy`
  раскладывается на звенья маршрута, у звена — отправка и приём на исполнителях своих сторон
  ([трасса](Placement.md#трасса-и-временная-диаграмма)). Поэтому копия идёт параллельно
  вычислениям, если движок копирования свой, и не идёт, если копия занимает ту же очередь.
- **Публикация — не работа на ресурсе**, а точка программы: после неё набор версий шага виден
  читателям.

Поэтому программу можно нарисовать. Ожидаемое расписание даёт сам HEFT — начало и конец
каждой задачи и звена копии на ресурсах нод и устройств. Фактические интервалы трасса пишет с
номером инструкции и ревизией программы. Отсюда диаграмма «план против факта» по каждому шагу
или в среднем за N шагов, стрелки зависимостей, критический путь, простои, байты и полоса на
рёбрах, разница двух ревизий после пересборки. Та же программа, построенная для виртуальных нод
([планирование кластера](Placement.md#планирование-кластера)), — прогноз для железа, которого
нет. На нескольких нодах каждая исполняет свою часть одной программы: копия между нодами —
отправка на одной стороне и приём на другой (у Legion — шардированный шаблон,
[shard.cc](https://github.com/StanfordLegion/legion/blob/aea587e157abff12f7d089c81f29cd3a8b993a2b/runtime/legion/tracing/shard.cc)).

- **Сборка** — в `configure`, общей функцией для всех узлов `Program`, как
  `configurePipelines`: стадии поддерева в порядке дерева (модели и реализации), части,
  размещение (сначала из конфигурации, затем от планировщика), маршруты копий.
- **Ссылки на версии** — «поле части после инструкции k этого шага» или версия начала шага
  (`StepStart<T>`). При повторе они разрешаются в точные снимки; `Parallel::Dependency` уже держит снимок, пока он Pending
  ([Access.hpp:69](../../../libs/parallel/parallel/Access.hpp#L69)).
- **Повтор.** Инструкции выдаются асинхронно. CPU-задача уходит в пул, когда готовы входы: нужен
  неблокирующий `Pool::submit` с `Completion`, сейчас
  [`forPartitions`](../../../libs/tasks/tasks/Pool.hpp#L33) ждёт. GPU-задача пишется в очередь,
  выход публикуется по [`onSubmittedWorkDone`](../../../libs/wgpu/wgpu/Device.hpp#L96). Копия —
  `TransferJob`. Поток исполнителя только выдаёт инструкции и ждёт конца шага.
- **Без лишних накладных.** Программа одной дорожки без копий исполняется прямыми вызовами по
  порядку, как нынешний конвейер: без завершений и очередей. Подряд идущие GPU-инструкции одной
  очереди пишутся в один буфер команд и уходят одним submit.
- **Шаги перекрываются по данным.** `predict` части p шага N+1 ждёт только `correct` части p шага
  N. В полёте не больше двух шагов.
- **Условия верности** — как `TraceConditionSet`
  ([template.h:30](https://github.com/StanfordLegion/legion/blob/aea587e157abff12f7d089c81f29cd3a8b993a2b/runtime/legion/tracing/template.h#L30)):
  состав и порядок стадий, их доступ, размещение, части, эпохи раскладок, топология. Изменение —
  пересборка между шагами. Повтор подряд идёт без проверок, как recurrent replay
  ([template.h:120](https://github.com/StanfordLegion/legion/blob/aea587e157abff12f7d089c81f29cd3a8b993a2b/runtime/legion/tracing/template.h#L120)).
- **Оптимизации при сборке** (template.cc):
  [`transitive_reduction`](https://github.com/StanfordLegion/legion/blob/aea587e157abff12f7d089c81f29cd3a8b993a2b/runtime/legion/tracing/template.cc#L1704) — лишние зависимости;
  [`propagate_copies`](https://github.com/StanfordLegion/legion/blob/aea587e157abff12f7d089c81f29cd3a8b993a2b/runtime/legion/tracing/template.cc#L2181) и
  [`eliminate_dead_code`](https://github.com/StanfordLegion/legion/blob/aea587e157abff12f7d089c81f29cd3a8b993a2b/runtime/legion/tracing/template.cc#L2431) — лишние копии и неиспользуемые выходы;
  [`elide_fences`](https://github.com/StanfordLegion/legion/blob/aea587e157abff12f7d089c81f29cd3a8b993a2b/runtime/legion/tracing/template.cc#L1030) — лишние барьеры.
- **Публикация** — инструкция в согласованной точке: набор версий частей шага N для читателей.
  `ParticleSourceAPI` становится набором частей, рендер рисует по частям без сборки в одну
  таблицу.

## Замеры и модели стоимости

- **Трасса.** Каждая инструкция пишет интервал на своих ресурсах с номером и ревизией, звено
  копии — отправку и приём с байтами. Время GPU берётся из
  `Wgpu::Timer`, экспорт — в Perfetto ([трасса операций](../plans/Execution.md#ресурсы-и-маршруты)).
- **Модель задачи по истории** (StarPU `perfmodel_history.c`). Ключ — реализация стадии,
  устройство, размер части по корзинам; среднее и разброс считаются по Велфорду. Отклонение
  больше 50 % — ошибка; когда ошибок не меньше, чем образцов, модель сбрасывается и учится заново:
  [`_starpu_update_perfmodel_history`](https://github.com/starpu-runtime/starpu/blob/5d217c323bb38257c3007eef58bc2f236b257a1d/src/core/perfmodel/perfmodel_history.c#L1855),
  [порог](https://github.com/starpu-runtime/starpu/blob/5d217c323bb38257c3007eef58bc2f236b257a1d/src/core/perfmodel/perfmodel_history.c#L119),
  [умолчание 50](https://github.com/starpu-runtime/starpu/blob/5d217c323bb38257c3007eef58bc2f236b257a1d/configure.ac#L3485).
  Так модель замечает, что сервер стал занят другим. Для размеров, которых ещё не было, —
  регрессия a·n^b + c
  ([`_starpu_non_linear_regression_based_job_expected_perf`](https://github.com/starpu-runtime/starpu/blob/5d217c323bb38257c3007eef58bc2f236b257a1d/src/core/perfmodel/perfmodel_history.c#L1618)).
  Модель хранится в `user/` между запусками.
- **Модель рёбер** (StarPU `perfmodel_bus.c`). Полоса и задержка пары доменов меряются бенчем при
  первом запуске
  ([`measure_bandwidth_between_host_and_dev`](https://github.com/starpu-runtime/starpu/blob/5d217c323bb38257c3007eef58bc2f236b257a1d/src/core/perfmodel/perfmodel_bus.c#L486)),
  кэшируются на диске
  ([загрузка](https://github.com/starpu-runtime/starpu/blob/5d217c323bb38257c3007eef58bc2f236b257a1d/src/core/perfmodel/perfmodel_bus.c#L2937)),
  прогноз — задержка + байты / полоса
  ([`starpu_transfer_predict`](https://github.com/starpu-runtime/starpu/blob/5d217c323bb38257c3007eef58bc2f236b257a1d/src/core/perfmodel/perfmodel_bus.c#L3021)).
  Замеры копий программы уточняют модель.
- **Ожидаемая диаграмма** строится по моделям и показывается рядом с фактической
  ([программа перемещений](Placement.md#программа-перемещений)).

## Планировщик

Задачи шага — граф «стадия × часть» с рёбрами по полям. Шаг повторяется, поэтому размещение
считается для всего графа сразу (HEFT), по тем же оценкам, что dmda StarPU даёт одной задаче.

- **Оценка.** Начало = max(устройство свободно, входы довезены), конец = начало + время задачи;
  берётся минимум конца. Образец:
  [`compute_all_performance_predictions`](https://github.com/starpu-runtime/starpu/blob/5d217c323bb38257c3007eef58bc2f236b257a1d/src/sched_policies/deque_modeling_policy_data_aware.c#L411-L602)
  и выбор в [`_dmda_push_task`](https://github.com/starpu-runtime/starpu/blob/5d217c323bb38257c3007eef58bc2f236b257a1d/src/sched_policies/deque_modeling_policy_data_aware.c#L604-L751);
  время довоза —
  [`starpu_data_expected_transfer_time`](https://github.com/starpu-runtime/starpu/blob/5d217c323bb38257c3007eef58bc2f236b257a1d/src/core/perfmodel/perfmodel.c#L444-L488).
- **HEFT** (Topcuoglu, Hariri, Wu, 2002). Порядок задач — по рангу вверх: средняя стоимость
  задачи плюс максимум по потомкам с переносом. Устройство — минимум раннего окончания со
  вставкой в простои.
- **Устойчивость.** Часть остаётся на устройстве своих данных, если выигрыш переезда меньше 20 %:
  PaRSEC [`parsec_select_best_device`](https://github.com/ICLDisco/parsec/blob/6f4418b6646d7a1543f159d2a1c88259cfb7c8a1/parsec/mca/device/device.c#L133-L320),
  [перекос](https://github.com/ICLDisco/parsec/blob/6f4418b6646d7a1543f159d2a1c88259cfb7c8a1/parsec/mca/device/device.c#L56).
- **Обучение.** У пары (реализация, устройство) без модели задача первые шаги идёт туда
  принудительно, пока не наберёт 10 образцов — как
  [принудительный выбор dmda](https://github.com/starpu-runtime/starpu/blob/5d217c323bb38257c3007eef58bc2f236b257a1d/src/sched_policies/deque_modeling_policy_data_aware.c#L540-L566).
- **Части.** Сначала — по ёмкости и числу устройств, 4–8 частей на устройство. Для строковых
  стадий — делёж пропорционально измеренной скорости устройств. Разные части для разных стадий —
  позже, вместе с переразбиением.
- **Пересборка по замерам.** Раз в M шагов факт сравнивается с прогнозом. Новый план
  принимается, если его выигрыш больше порога (10 %) и с прошлой смены прошло не меньше M шагов.
- **Интерфейс политики** — по образцу mapper Legion:
  [`select_task_options`](https://github.com/StanfordLegion/legion/blob/aea587e157abff12f7d089c81f29cd3a8b993a2b/runtime/mappers/default_mapper.cc#L372),
  [`map_task`](https://github.com/StanfordLegion/legion/blob/aea587e157abff12f7d089c81f29cd3a8b993a2b/runtime/mappers/default_mapper.cc#L1170),
  [`default_policy_select_target_memory`](https://github.com/StanfordLegion/legion/blob/aea587e157abff12f7d089c81f29cd3a8b993a2b/runtime/mappers/default_mapper.cc#L2089).

## Балансировка и отстающие задачи

- **Нагрузка устройства** — время наших задач, простой и фон, то есть всё остальное. У Charm++
  фон = всё − простой − объекты
  ([LBDatabase.C:229–241](https://github.com/charmplusplus/charm/blob/01b5fd7bb858b24bce6f297973ce700b55ca4304/src/ck-ldb/LBDatabase.C#L229-L241)).
  Высокий фон значит, что сервер занят чужой работой.
- **Раз в K шагов — двухуровневый greedy-refine** (Charm++
  [GreedyRefineCentralGPULB](https://github.com/charmplusplus/charm/blob/01b5fd7bb858b24bce6f297973ce700b55ca4304/src/ck-ldb/GreedyRefineCentralGPULB.h#L7-L26)).
  Цель — максимальная нагрузка жадного решения × 1.001
  ([допуск](https://github.com/charmplusplus/charm/blob/01b5fd7bb858b24bce6f297973ce700b55ca4304/src/ck-ldb/GreedyRefineCentralGPULB.C#L433-L437),
  [цель](https://github.com/charmplusplus/charm/blob/01b5fd7bb858b24bce6f297973ce700b55ca4304/src/ck-ldb/GreedyRefineCentralGPULB.C#L547-L560)).
  Сначала части раскладываются между GPU по GPU-времени, затем между CPU по CPU-времени; часть
  остаётся на месте, пока её место в допуске
  ([назначение](https://github.com/charmplusplus/charm/blob/01b5fd7bb858b24bce6f297973ce700b55ca4304/src/ck-ldb/GreedyRefineCentralGPULB.C#L604-L690)).
  Несколько допусков считаются параллельно, лучший выбирается по паре «максимальная нагрузка /
  число переносов»
  ([`receiveSolutions`](https://github.com/charmplusplus/charm/blob/01b5fd7bb858b24bce6f297973ce700b55ca4304/src/ck-ldb/GreedyRefineCentralGPULB.C#L759)).
  Затем пересборка программы.
- **Уточнение без жадного шага** — тяжёлые отдают лёгким:
  [`Refiner::refine`](https://github.com/charmplusplus/charm/blob/01b5fd7bb858b24bce6f297973ce700b55ca4304/src/ck-ldb/Refiner.C#L160-L256),
  [`multirefine`](https://github.com/charmplusplus/charm/blob/01b5fd7bb858b24bce6f297973ce700b55ca4304/src/ck-ldb/Refiner.C#L257-L319).
- **Отстающая задача в шаге.** Если задача идёт дольше прогноза вдвое, а её входы есть на
  свободном устройстве, там запускается копия. Первое завершение побеждает, второе
  отбрасывается: версии неизменяемы, гонки нет. Образец кражи работы —
  [`select_steal_targets`](https://github.com/StanfordLegion/legion/blob/aea587e157abff12f7d089c81f29cd3a8b993a2b/runtime/mappers/default_mapper.cc#L3983).
- **Много нод без центра** — распределённый вариант Charm++:
  [обмен нагрузкой](https://github.com/charmplusplus/charm/blob/01b5fd7bb858b24bce6f297973ce700b55ca4304/src/ck-ldb/DistributedLB.C#L161),
  [вероятность приёма обратно нагрузке](https://github.com/charmplusplus/charm/blob/01b5fd7bb858b24bce6f297973ce700b55ca4304/src/ck-ldb/DistributedLB.C#L611-L622).
- **Прогноз периодической нагрузки** по истории —
  [`FuturePredictor`](https://github.com/charmplusplus/charm/blob/01b5fd7bb858b24bce6f297973ce700b55ca4304/src/ck-ldb/CentralPredictor.C#L198), если понадобится.

## Ноды и сеть

- Управление идёт по Control Channel (ZeroMQ), он уже есть. Для данных предусмотрен сетевой
  транспорт Transfer: базовый TCP на всех ОС, UCX — дополнительный бэкенд для Linux там,
  где он даёт выигрыш. Контракт и выбор транспорта — в [Cluster](Cluster.md#передача-данных-между-нодами)
  и [плане бэкендов](../plans/Cluster.md#бэкенды-транспорта).
- Удалённое устройство — цель размещения: сводка ноды уже отдаёт её устройства; память удалённого
  домена — Replica на той ноде.
- Маршрут GPU A → host A → сеть → host B → GPU B — цепочка переходов с кусками, как в Realm
  (см. [копирование](#что-когда-и-куда-копируется)). Планировщик маршрутов —
  [ресурсы и маршруты](../plans/Execution.md#ресурсы-и-маршруты).

## Отказы

- **Двойная контрольная точка в памяти** (Charm++ `ckmemcheckpoint.C`,
  [описание](https://github.com/charmplusplus/charm/blob/01b5fd7bb858b24bce6f297973ce700b55ca4304/src/ck-core/ckmemcheckpoint.C#L1-L37)).
  Раз в K шагов поля всех частей копируются на ноду-приятеля — тот же ранг на следующей
  физической ноде
  ([`BuddyPE`](https://github.com/charmplusplus/charm/blob/01b5fd7bb858b24bce6f297973ce700b55ca4304/src/ck-core/ckmemcheckpoint.C#L143)).
  Своя копия тоже держится. Точка готова, когда пришли все копии; тогда отпускается предыдущая.
- **Падение ноды** — обрыв связи Control. Все возвращаются к последней точке, части упавшей ноды
  берутся из копий у приятелей, программа пересобирается без неё, шаги повторяются. Образец:
  [`restart`](https://github.com/charmplusplus/charm/blob/01b5fd7bb858b24bce6f297973ce700b55ca4304/src/ck-core/ckmemcheckpoint.C#L894),
  [`recoverBuddies`](https://github.com/charmplusplus/charm/blob/01b5fd7bb858b24bce6f297973ce700b55ca4304/src/ck-core/ckmemcheckpoint.C#L980),
  [`recoverArrayElements`](https://github.com/charmplusplus/charm/blob/01b5fd7bb858b24bce6f297973ce700b55ca4304/src/ck-core/ckmemcheckpoint.C#L1071).
- **Ограничения те же, что у Charm++:** одно падение за раз, не во время контрольной точки,
  приятель жив.
- **Потеря GPU на своей ноде** — тот же откат из host-копии
  ([потеря GPU](../plans/Execution.md#ресурсы-и-маршруты)).

## Порядок сборки

1. Поля частей и версии в доменах.
2. Стадии с ядрами CPU и GPU.
3. Программа шага и исполнитель; размещение из конфигурации.
4. Трасса и модели стоимости.
5. Планировщик.
6. Балансировка и отстающие задачи.
7. Ноды.
8. Отказы.

Каждый этап даёт рабочий результат. Первые три — заменяемость CPU и GPU на любой стадии.

## Источники

| Проект | Коммит | Лицензия | Локально | Что берём |
| --- | --- | --- | --- | --- |
| [StarPU](https://github.com/starpu-runtime/starpu) | `5d217c32` | LGPL-2.1 или новее | `experiments/starpu/.build/starpu` | оценка и выбор устройства, предвыборка, вытеснение, модели задач и шины |
| [Charm++](https://github.com/charmplusplus/charm) | `01b5fd7b` | Apache-2.0 + LLVM exception | `experiments/reference/charm` | балансировка, фон, контрольные точки |
| [Legion/Realm](https://github.com/StanfordLegion/legion) | `aea587e1` | Apache-2.0 | `experiments/reference/legion` | шаблон программы и его оптимизации, политика размещения, каналы и куски копий |
| [PaRSEC](https://github.com/ICLDisco/parsec) | `6f4418b6` | BSD-3-Clause (вариант Open MPI) | `experiments/parsec-wgpu/.build/source` | порог устойчивости размещения |

Все лицензии совместимы с GPL-3.0. Файл с адаптированным алгоритмом начинается строкой
«адаптировано из <проект> <файл>, коммит …» и сохраняет уведомление об авторах; для Apache-2.0
ещё отметка об изменениях. Локальные копии — только для чтения, их сборку не запускаем.
