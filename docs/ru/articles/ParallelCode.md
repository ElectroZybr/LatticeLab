# Параллельный код и данные

Проект того, как читается код, который считает параллельно и передаёт данные между
памятью устройств. Цель — подключение в несколько строк у потребителя и алгоритм, в котором
видна только арифметика над массивами. Примеры помечены «ориентировочно»: это намерение,
а не контракт. Устройство передачи — [DataTransfer](DataTransfer.md), правила кода —
[Rules](../Rules.md#внутри-класса).

## Кто за что отвечает

| Библиотека | Отвечает за | Пользователь видит |
| --- | --- | --- |
| `Tasks` | потоки устройства и доля задачи в них | `Team` |
| `Algorithms` | параллельные примитивы над массивами | `Algorithms::Cpu::reduce`, `exclusiveScan`, `copy` с `Team` первым аргументом; `team.forRows` — в Tasks |
| `Transfer` | версии данных, память устройств, копии между ними | таблица или массив владельца, `Input` читателя, версия |
| `Wgpu` | ядра и проходы на GPU | `Kernel`, запуск ядра |
| `Parallel` | доступ стадий и зависимости операций для планировщика | `Reads`/`Writes` стадии тегами столбцов; автор алгоритма — ничего |

Внутренняя механика — `Link`, `Transport`, `Executor`, `Provider`, `Stamp`, аренды, `Changes`,
`Completion` — уровень адаптеров и устройств. Её не видит тот, кто пишет или читает данные.
Обслуживание (`progress` памяти, освобождение входа после GPU, рост пула) делает устройство,
которому принадлежит память.

## Публикация

Владелец данных пишет версию в буфер своего пула и публикует её. Столбцы добавляются
тегами и дальше адресуются номером (`Column<Tag>`). Нет свободного буфера — шаг ничего не
публикует: читатели ещё держат прежние версии.

```cpp
Data::Table published{dataset, host, capacity};
const auto x = published.add<Pos::X>();

if (auto write = published.tryWrite(atoms.size())) {
    Algorithms::Cpu::copy(team, atoms.span<Pos::X>(), write->column(x)); // atoms.span — ориентировочно
    write->publish();
}
```

## Чтение

Читатель выбирает колонки — по тегам (`projection(x, y, z)`) или по именам из конфигурации,
как рендер, — и держит `Data::TableInput`: последнюю версию этих колонок в своей памяти.
Копию между памятью делает устройство; читатель не знает, была ли она, и не следит за
раскладкой — смещения колонок версии даёт вход.

```cpp
Data::TableInput particles{source.particles(), source.particleColumns(), gpu.memory()};

void Spheres::render(RenderPass& pass) {
    // renderer.draw — условно: буфер версии, смещение колонки x и ёмкость
    if (auto version = particles.latest()) renderer.draw(pass, version->lease(), version->offset(0), version->capacity());
}
```

В память читателя копируются только выбранные колонки.

## Алгоритм на CPU

Алгоритм — функция над `span` с `Team` первым аргументом. Ядро обрабатывает строки
`[begin, end)` и пишет только свои строки; общая запись — явная редукция или примитив
`Algorithms`. Версий и аренд внутри нет.

```cpp
// ориентировочно: сетка ячеек сортировкой подсчётом
void CellGrid::build(const Tasks::Team& team, Positions positions) {
    team.forRows(positions.size(), [&](size_t begin, size_t end) {
        for (size_t i = begin; i < end; ++i) cellOf[i] = cell(positions[i]);
    });
    Algorithms::Cpu::countingSort(team, cellOf, cellStart, order);
}
```

Если алгоритм читает и пишет версии, он берёт их на границе и дальше работает с `span`:

```cpp
// ориентировочно
if (auto in = lengths.latest())
    if (auto out = offsets.write(in->size())) {
        Algorithms::Cpu::exclusiveScan(team, in->values(), out->values());
        out->publish();
    }
```

## Ядро на GPU

Ядро — шейдер и его точка входа. Привязки группы 0 и размер рабочей группы ядро читает из
самого WGSL: раскладку руками не описывают. Запуск над версиями записывает проход, отправляет
его, держит входы до конца работы GPU и публикует выход, когда GPU закончит.

```cpp
Wgpu::Kernel scale{device, shaders / "ArrayScale.wgsl"};

if (auto in = coordinates.tryRead())
    if (auto out = scaled.tryWrite()) Data::Wgpu::run(scale, in->size(), *out, std::move(*in)); // входы — 0…n−1, выход — n
```

Ядро без версий — `scale.record(commands, count, buffers)`: так стадии пишут несколько
ядер в один пакет команд. Запуск — свободная функция Data, а не метод устройства: он знает
версии, а Wgpu от них не зависит. Вход отдаётся запуску (`std::move`), потому что живёт до
конца работы GPU; выход публикует сам запуск — момент окончания знает только он.

## Стадия

Стадия — алгоритм, обёрнутый объявлением доступа: какие столбцы она читает и какие пишет.
Она не знает, какие стадии идут до и после, где лежат данные и копировались ли они. По
объявлению исполнитель строит зависимости, запускает независимые стадии параллельно и
вставляет переносы, если стадия выполняется на другом устройстве; `Region` и `Dependency`
автор не пишет. Сам алгоритм — функция над `span`, как выше, и от размещения не меняется.

```cpp
// ориентировочно: алгоритм
void addPairForces(const Tasks::Team& team, const LennardJones& lj, const Boundaries::Space& space,
                   Data::Spans<const Pos::X, const Pos::Y, const Pos::Z> positions,
                   Data::Spans<Force::X, Force::Y, Force::Z> forces);

// ориентировочно: модель стадии — доступ и параметры, без исполнения (forcefields/)
struct PairForces {
    using Reads = Data::Columns<Pos::X, Pos::Y, Pos::Z>;
    using Writes = Data::Columns<Force::X, Force::Y, Force::Z>;
    LennardJones potential;
    const Boundaries::Space* space;
};

// реализации — отдельные типы рядом, по одной на устройство или вариант
struct PairForcesCpu {           // forcefieldscpu/
    void run(const PairForces& stage, const Tasks::Team& team, PairForces::Reads::Spans in,
             PairForces::Writes::Spans out) const;
};
struct PairForcesWgpu {          // forcefieldswgpu/
    void run(const PairForces& stage, Wgpu::Queue& gpu, PairForces::Reads::Buffers in,
             PairForces::Writes::Buffers out) const;
};
```

Модель и реализации не смешиваются в одном классе. Новая реализация — для того же
устройства (другой алгоритм, сетка вместо перебора) или для нового типа устройства — это
новый тип и адаптер исполнения устройства, а модель и соседние реализации не меняются.
Реализации — варианты: исполнитель или планировщик выбирает между ними, бенч сравнивает их
под теми же именами.

Объявление доступа — в `libs/parallel`: конвейер ядра —
упорядоченный список `PipelineAPI::run()`, он не знает данных и не может знать — ядро не
зависит от Data и Transfer. Стадия с доступом — `PipelineAPI` с объявлением колонок поверх
`Parallel::Access`; порядок стадий по-прежнему даёт дерево (`configurePipelines`), исполнитель
читает объявления детей конвейера. Ядро Lattice не меняется.

Стадии, которые пишут в одни колонки (силы стенок и пар), идут по порядку детей; редукция
таких записей — когда она понадобится планировщику. Готово: `Parallel::StageAPI` с `access()`,
конфликт стадий и раскладка по волнам — стадии одной волны независимы.

## Шаг из стадий

Шаг — конвейер дерева, а не список в коде. Композиция задаёт его форму: слот интегратора и
вложенные конвейеры; состав приходит из конфигурации и меняется на ходу — другой
интегратор, новая сила, другой закон стенок. Порядок детей — смысл шага.

```cpp
// ориентировочно
auto step = node.pipeline("step");
step.slot<Integrator>("integrator");   // реализации — стадии вокруг forces: Verlet — predict, correct
step.pipeline("boundary");             // граничные условия
step.pipeline("forces");               // силы
step.observable("end");                // согласованная точка для читателей
node.construct<Runner>(step);          // поток, очередь, период, run N, прогресс
```

```toml
# ориентировочно
[ClassicMD]
step.integrator.Verlet.dt = 0.002

[ClassicMD.interactions.boundary.PeriodicWrap.wrap]

[ClassicMD.interactions.forces.PairForces.lj]
epsilon = 1.0
sigma = 1.0
```

Исполнитель (`Runner`) держит программу шага: стадии, их доступ, размещение и переносы. Он
пересобирает её, когда меняется состав конвейера, а не на каждой итерации; изменение
вступает в силу между итерациями — командой очереди, как любое изменение чужого состояния.
Читатель берёт согласованную точку, а не версию посреди шага:

```cpp
// ориентировочно
Data::TableInput positions{step.at("end"), atoms.projection(x, y, z), gpu};
```

Схема, которая считает силы несколько раз за шаг, — составная стадия: интегратор получает
`forces` входом и сам решает, сколько раз его выполнить.

## Что остаётся видимым

- Пустой `write()` и пустой `latest()` — нормальные состояния: нет свободного буфера, ещё
  нет версии.
- Ошибка доставки — у `Input` (`error()`), ошибка ядра — исключение при создании.
- Точная версия вместо последней, частичные изменения (`Changes`) и ожидание конкретной
  версии — необязательные параметры для тех, кому они нужны, а не обязательные шаги.
