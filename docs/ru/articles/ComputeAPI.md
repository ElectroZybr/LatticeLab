# НЕ МЕНЯТЬ ВО ВРЕМЯ РЕЛИЗАЦИИ

# Целевой API вычислений (`Runtime`, `Buffer`, `Function`)

Проект упрощённой границы вычислительного движка поверх `Data`, `Transfer`, `Machine`, `Topology` и
`Parallel`. Развитие [исполнения шага](StepRuntime.md) и [параллельного кода](ParallelCode.md):
та же версионная модель, но с тремя ортогональными примитивами в ядре, открытыми контрактами данных
и бэкендов, и без зависимости от `Lattice`. Сначала библиотека проектируется и проверяется
автономно, без `Lattice`, затем подключается к пакетам тонким мостом. План перехода —
[новый API вычислений и миграция](../plans/Execution.md#новый-api-вычислений-и-миграция).

Все примеры ещё не написанного API в этой статье помечены `// ориентировочно`.

## Зачем нужен новый API

Сравнение текущей границы `Data` + `Transfer` + `Parallel` с Legion и StarPU на одной задаче
(частицы по частям, две стадии, CPU и GPU) вскрыло пять конкретных шероховатостей:

1. **Двойное объявление доступа.** Поля перечисляются сначала в `StageModelAPI::access()`, затем
   повторно в каждом ядре через `io.read<T>()` / `io.write<T>()`
   ([`libs/parallel/parallel/PartIo.hpp`](../../../libs/parallel/parallel/PartIo.hpp),
   [`libs/boundaries/boundariescpu/Stages.hpp`](../../../libs/boundaries/boundariescpu/Stages.hpp)).
   Расхождение ловится только исключением во время работы.
2. **Налог на неизменяемость (`Data::carry`).** `io.write<Pos>()` всегда отдаёт новый буфер из
   пула, поэтому модифицирующие CPU-ядра начинаются с явного копирования
   `Data::carry(next, io.read<Pos>(), begin, end)` — отсюда лишняя обвязка и просадка половин
   Verlet (~22 % против SoA, см. [Execution.md](../plans/Execution.md#исполнение-шага-на-устройствах-и-нодах)).
   На GPU то же самое раздувает число привязок (в `VerletPredict` 6 storage-буферов вместо 5, в
   `WallConstraint` — 4 вместо 2) и заставляет копировать неизменившиеся строки.
3. **Хардкод `Table`, пары `(cpu, wgpu)` и утечка `Lattice`.** Чтобы запустить
   `Parallel::Hybrid::Program` вне приложения, нужно вручную собрать шесть объектов из пяти
   библиотек (`Transfer::Cpu::Domain`, `Tasks::Pool`/`Team`, `Wgpu::Device`,
   `Transfer::Wgpu::Domain`, `Data::Table`, `PlacementTable`, `HeftPlanner`). Исполнитель жёстко
   завязан на `Data::Table`, пару `cpu + optional<gpu>` (без CUDA/HIP и 2+ GPU) и
   `Lattice::PipelineAPI` ([`Stage.hpp`](../../../libs/parallel/parallel/Stage.hpp),
   [`Program.hpp`](../../../libs/parallel/parallelwgpu/Program.hpp)), из-за чего появились обвязки
   `Parallel::Part`, `Parallel::Body`, `Parallel::Sequence`.
4. **Шум привязок, скрытые ссылки и смешанная таблица графа.** В ядрах лежат боковые ссылки
   (`particles_`, `dt_`) и привязка к одному `wgpuDev` (из-за чего ядро нельзя запустить на 2+ GPU),
   в GPU-классах ([`integratorswgpu/Stages.cpp`](../../../libs/integrators/integratorswgpu/Stages.cpp))
   дублируется поле `params_`, ручной `std::array<::Wgpu::Binding>` и номера `0..N`, а в
   [`ProgramTables.hpp`](../../../libs/parallel/parallel/ProgramTables.hpp) зависимости и диапазоны
   входов склеиваются строками (`formatIdRanges`, `formatInputs`) вместо нормализованных таблиц
   узлов и связей.
5. **Нет чистой модели для нескольких функций.** Две независимые симуляции, асинхронный читатель
   (`render`/`diag`) на другой частоте и вклинивание срочного кадра посреди долгого шага требуют
   явных правил владения и квантования в одном `Runtime`.

## Три базовые сущности, направление зависимостей и глобальная `Program`

Граф зависимостей строго однонаправлен (без цикла `Data ⇄ Compute`):

```text
Transfer  <──  Data (Buffer, Table, Uniform<T>, Tensor, CSR, Exchange)
   ^            ^
   │            │
Machine ◄── Compute (Runtime, Function, Flow, HEFT) ──► Topology
```

- `Data::Table`, `Data::Uniform<T>` и `Data::Buffer` (поверх `Transfer::Versions`) **не требуют
  `Compute::Runtime&` в конструкторе** и зависят только от `Transfer`. Поэтому `Geometry` и
  справочник `ClassicMD::AtomData` не тянут планировщик, устройства и топологию.
- **`Data::Table` остаётся нешаблонным** ([`libs/data/data/Table.hpp`](../../../libs/data/data/Table.hpp)),
  чтобы не ломать `Graphics`, `Data::PublishedSource`, `Data::TableAdapter` и `AtomData`. Типы полей
  добавляются через `atoms.add<Fields::Pos>()`.
- `Compute` не владеет отдельным типом буфера и работает с ресурсами `libs/data` и пользователя
  снаружи через неинтрузивные traits (`ResourceTraits<T>` и `ViewTraits<T, Backend>`) в момент
  `rt.compile(...)` — обратного ребра `Data → Compute` нет.

| Сущность | Роль |
| --- | --- |
| **`Runtime`** | Единый владелец зарегистрированных устройств (CPU, WGPU, CUDA, HIP, позже удалённые ноды), топологии, бюджетов памяти, каталога реализаций `(opKey, backend, variant)`, глобального планировщика и глобальной `Program`. |
| **`Data::Buffer`** | Лёгкий версионный разделённый буфер из `P` частей (`parts = 1` для `Data::Uniform<T>`) в `libs/data` поверх `Transfer::Versions` с версионными метаданными части `PartMeta` (`rows`). Не требует `Runtime&` при создании. |
| **`Function`** | Лёгкий копируемый дескриптор вычислений (без владения буферами, без разделения на `Stage` и `Function`). Бывает атомарным (лист со списком реализаций), составным (`Flow`) и скомпилированным (`Compiled`). |
| **`Program`** | Глобальный план планировщика внутри `Runtime`: раскладка и расписание всех активных `Function` по всем устройствам и нодам. |

Отказ от разделения `Stage` и `Function` убирает отдельный слой понятий:

- **Атомарная `Function` (лист)** хранит контракт доступа и открытый список реализаций
  `(backend, variant, requiredCaps, trampoline)` — служит единицей размещения на устройстве.
- **Составная `Function` (`Flow`)** — обычный список вложенных `Function` (`add(...)`, `repeat`,
  `every`, `publish(...)`), **без** собственного композитора и без `slot`/`extend`.
- **Скомпилированная `Function` (`Compiled`)** привязана `rt.compile(...)` к ресурсам и вызывается
  как обычная функция `step()`. Любую вложенную функцию можно скомпилировать и прогнать отдельно
  (в тесте или бенче), а путь в графе операций формируется автоматически (`step/verlet/forces/walls`).

## Открытый контракт данных (`ViewTraits<Data, Backend>`) и `libs/data`

`Runtime` не знает, что лежит внутри байтов `Buffer`, и не подключает ни `<wgpu>`, ни
`<cuda_runtime.h>`: он управляет только версиями, доменами памяти, `Copy`, `Reduce`, `ReadWrite`
(in-place / CoW), `published()` и бюджетом памяти. Предметные типы живут в `libs/data`
(`Data::Table`, `Data::Uniform<T>`, `Data::Tensor`, `Data::CSR`) и у пользователя (`Grid2D`, `BVH`,
`Octree`, `Mesh`) **на равных правах**.

### Владение и время жизни

- **`Function` / `Flow` не владеют `Buffer` и `Data::Uniform<T>`.** Они лишь ссылаются на ресурсы
  по стабильному хэндлу/ID (без скрытых `std::shared_ptr`, чтобы GPU-буферы не переживали
  `Wgpu::Device` и не нарушали проверки утечек в [`libs/wgpu/wgpu/Device.cpp`](../../../libs/wgpu/wgpu/Device.cpp)).
- Все `Data::Table`, `Data::Uniform<T>` и пользовательские ресурсы живут у своего владельца
  (`main`, узел `Lattice`, объект модели) и должны переживать `Compiled`; нарушение проверяется
  при `close()` через поколение/ID.

### Что задаёт примитив данных

1. **Какие `Data::Buffer` / `Transfer::Versions` внутри** (`ResourceTraits<T>` — для компиляции
   DAG зависимостей, `Copy` и `published()`): 1 буфер для `Uniform<T>` / `Grid2D`, 2 буфера для
   `CSR` (`offsets` + `indices`) или `BVH`, `N` именованных буферов для `Table`.
2. **Единый источник правды о размере части (`PartMeta`):** общий `PartMeta` хранит метаданные
   версии `{owned, total}` (по умолчанию `total == owned`; при использовании хвоста гало
   `[owned .. total)` рендер и сохранение состояния читают строго `[0 .. owned)` без дублей),
   передаётся в `Pass` (`pass.rows()`, `other.rows()`) и едет вместе с версией; 64-байтный
   `FieldSchema::Header` остаётся деталью раскладки внутри `Data::Table` / `Data::FieldView` (для
   `Graphics` и `Data::ColumnsView`) и не протекает в универсальный `Data::Buffer`.
3. **Специализация `ViewTraits<Data, Backend>`** (каждый бэкенд живёт в своём заголовке, поэтому
   CPU-код не видит `Wgpu` или `Cuda`):
   - `libs/data/data/FieldView.hpp` → `Data::Cpu::Field<Tag>`
   - `libs/data/datawgpu/FieldView.hpp` → `Data::Wgpu::Field<Tag>`
   - `libs/data/datacuda/FieldView.hpp` → `Data::Cuda::Field<Tag>`
4. **Межчастный/межстадийный редуктор `(Buffer, Buffer) -> Buffer`** регистрируется на каждом
   бэкенде вместе с `ViewTraits` (для `Data::Field` и скалярного `Data::Uniform` достаточно
   типовых add-ядер по `f32`/`f64`/`u32`).

В предметных заголовках (`particledynamics`) на каждый бэкенд даётся несколько строк алиасов в
своём `namespace` — тогда в коде ядер не видно ни `Field<>`, ни префиксов бэкендов:

```cpp
// ориентировочно
// particledynamics/CpuFields.hpp (знает только о CPU)
namespace ParticleDynamics::Cpu {
    using Pos     = Data::Cpu::Field<Fields::Pos>;
    using Vel     = Data::Cpu::Field<Fields::Vel>;
    using Force   = Data::Cpu::Field<Fields::Force>;
    using InvMass = Data::Cpu::Field<Fields::InvMass>;
}

// particledynamics/WgpuFields.hpp (знает только о WGPU)
namespace ParticleDynamics::Wgpu {
    using Pos     = Data::Wgpu::Field<Fields::Pos>;
    using Vel     = Data::Wgpu::Field<Fields::Vel>;
    using Force   = Data::Wgpu::Field<Fields::Force>;
    using InvMass = Data::Wgpu::Field<Fields::InvMass>;
}
// и аналогично CudaFields.hpp
```

### Доступ к колонкам `Data::FieldView` (однородные и разнородные поля)

Сам `Compute` не привязан к `FieldView` и векторным полям: произвольный шаг может комбинировать
`Data::Table`, `Data::Tensor`, `Data::CSR`, `Data::Array`, `Grid2D` и любые пользовательские типы
через `ResourceTraits` / `ViewTraits`. Эргономика доступа к колонкам живёт только внутри
`Data::Field<Tag>` и `Data::FieldView` (и проксируется обёртками `Write` / `Initial` / `Sum`):

- В `Data::Field<Tag>` добавляются `using ValueType = ...` и `static constexpr bool uniform`
  (истинно для любого однородного поля из `N` колонок одного типа: скаляр `1`, вектор `3`,
  кватернион `4`, тензор `9`, решётка `D3Q19` и т. д.).
- Единый набор перегрузок на `Data::FieldView`:
  - `column<Column>()` — по тегу колонки (любые поля);
  - `column()` (`requires (Field<Tag>::columns == 1)`) — скалярное поле из одной колонки (`invMass.column()`);
  - `column(size_t index)` (`requires Field<Tag>::uniform`) — индексный доступ по осям/компонентам
    (`pos.column(a)`, смещение `index * capacity()` без таблиц и ветвлений);
  - `column<size_t I>()` — compile-time индекс для любых полей, включая разнородные;
  - `columns()` — `std::array<std::span<T>, N>` для однородных полей или `std::tuple<std::span<Ti>...>`
    для разнородных (`const auto [mx, my, mz] = mine.columns();`, `for (auto col : force.columns())`).

Пользовательский примитив создаётся **без `Compute::Runtime&`**:

```cpp
// ориентировочно — пользовательский примитив (вне ядра Compute)
class Grid2D {
public:
    Grid2D(uint32_t w, uint32_t h, size_t tiles)
        : w_(w), h_(h), cells_({.parts = tiles, .bytes = tileBytes(w, h, tiles)}) {}

    Data::Buffer& buffer() { return cells_; }

    struct CpuView {
        float* data;
        uint32_t w, h;
        float& at(uint32_t x, uint32_t y) const { return data[y * w + x]; }
    };
    CpuView view(std::span<std::byte> raw, size_t /*part*/) const {
        return {reinterpret_cast<float*>(raw.data()), w_, h_};
    }

private:
    uint32_t w_, h_;
    Data::Buffer cells_;
};
```

### Состояние vs производный кэш

Для планировщика и `Data::Buffer` механика едина, но в прикладной модели данные делятся на две роли,
которые явно задаются метаданными (`State` / `Transient`) в `Table::add` и `ResourceTraits`:

- **Состояние (State):** `Pos`, `Vel`, `Kind`, `InvMass` — фазовая точка $(q, p)$. Только оно идёт
  в сохранение и контрольные точки при падении ноды.
- **Производный кэш (Derived / Transient):** `Force`, `CellList`, `NeighborList` (`Data::CSR`),
  временные буферы интегратора (`k1..k4`). При восстановлении пересчитываются из состояния; приватный
  кэш живёт внутри своего модуля и не раздувает таблицу `atoms`; для буферов строго внутри одного
  шага пул `Runtime` может переиспользовать память между непересекающимися по времени стадиями.

В Velocity Verlet `Force` переносится с конца шага $N$ в начало $N+1$ (`Initial<Fields::Force>`)
только как оптимизация, чтобы не считать силы дважды; при откате из контрольной точки он
пересчитывается из `Pos`.

### `Data::Uniform<T>` и двухуровневая ленивость

Мелкие разделяемые данные — как параметры шага и алгоритмов (`StepParams{dt}`, `SpaceBox`,
`LennardJones::Params`), так и глобальные редукции (`KineticEnergy`, `max(|v|)`) — реализуются в
`libs/data` одним типом **`Data::Uniform<T>`** поверх 1-частного `Data::Buffer` (не зависит от
`Compute::Runtime&`):

- для совместимости с WGSL `var<uniform>` тип `T` проверяется концептом
  `WgslUniformCompatible<T>` (16-байтное выравнивание `vec3`/вложенных структур, кратность размера,
  запрет плотного `array<f32, N>` без 16-байтного stride);
- на CPU в `run(...)` передаётся `const T&`; на WGPU и CUDA — готовый `const Uniform<T>&`;
- `Transfer` сам доставляет новую версию на все GPU и удалённые ноды (0 байт трафика, пока
  параметры не менялись), полностью без участия `Lattice`;
- все устройства и ноды гарантированно считают шаг `N` с одной и той же версией параметров;
- для редукций поддерживается `Sum<T>` (`Min<T>`, `Max<T>`) и автоматический broadcast при чтении.

При привязке `ke` (`Data::Uniform<KineticEnergy>`) к read-only экспорту `Lattice` работают два
уровня ленивости:

1. **Ленивый readback (GPU → CPU только по спросу).** Если `ke` всё равно считается на GPU (нужен
   термостату), копия на CPU запускается только при чтении параметра или наличии активного
   наблюдателя (график / телеметрия).
2. **Ленивое вычисление (`eliminate_dead_code`).** Если термостат выключен и у `ke.published()`
   нет активных читателей/наблюдателей, компилятор выкидывает `calcKe` из расписания (0 нс). При
   появлении подписчика план пересобирается между шагами.

Приватный ресурс вклада (например, `ke`, которым владеет диагностика) живёт у узла-владельца и
привязывается к функции через `.bind(ke)`.

## API в коде: обычные типы, `Compute::fn<Desc>`, открытые бэкенды

Реализации — обычные свободные C++-функции (без наследования от `StageModelAPI`, `Cpu::KernelAPI`,
`Wgpu::KernelAPI`, без лямбд, без builders и без `std::forward` в лицевом API). Каждое семейство
устройств определяет свой лёгкий контекст исполнения (`Pass`), который передаётся первым аргументом
и задаёт тип бэкенда (`CpuPass`, `WgpuPass`, `CudaPass`, …).

Для произвольных шагов `CpuPass` явно поддерживает **два режима исполнения**:

- **построчный (`element-parallel`)** — рантайм сам режет часть на диапазоны и передаёт
  `pass.begin()` / `pass.end()` (поэлементные ядра вроде `Verlet` и `LennardJones`);
- **почастный (`part-level`)** — рантайм вызывает ядро один раз на часть и отдаёт `pass.team()`
  для внутреннего параллелизма (сортировка `sortCells`, построение `NeighborList`, `Grid2D`, `CSR`,
  CPU-редукции).

### Замороженные (`mobile`) атомы временно убраны

Счётчик `particles_.mobile(part)` намеренно **убирается из ядер целиком**: в `atoms` все атомы
считаются равноправными. `WallConstraint`, `Wrap`, `Verlet` и `LJ` не тянут скрытую ссылку на
`const Particles&` и не ветвятся по `mobile`. Когда замороженные атомы подложки снова понадобятся,
они появятся отдельным общим механизмом (`staticAtoms` или `Part-view`), без правок каждого шейдера.

### Шейдеры и кольцевой uniform-буфер в `libs/wgpu`

- **`Wgpu::ShaderSpec` вместо голой строки пути.** Передаёт путь относительно `<MODULE>_SHADERS`
  (или генератор исходника, как `withGeometry("FieldConstrain.wgsl")`), `workgroupSize`, список
  проверок `requireShaderConstant` и ключ кэша. Кэш скомпилированных пайплайнов держится внутри
  `WgpuPass` по ключу `ShaderSpec`, поэтому ядра остаются stateless и без переписывания работают
  на 2+ GPU.
- **Прогрев при `rt.compile(...)` (по [`Rules.md`](../Rules.md)).** Ошибки компиляции шейдеров и
  `requireShaderConstant` бросают исключение при сборке/компиляции программы, а не в середине
  шага, когда `HEFT` впервые переносит стадию на GPU.
- **Dynamic uniform offsets.** В `Wgpu::DeviceLimits` вычитывается `minUniformBufferOffsetAlignment`
  (256 байт), а в `Wgpu::BindingLayout` / `ComputePass::setBindings` добавляется поддержка dynamic
  offsets — тогда кольцевой uniform-буфер для `PartInfo` не пересоздаёт `WGPUBindGroup` на каждый
  `dispatch`.
- **2D `dispatchCovering` и явная сетка.** `WgpuPass::dispatch` принимает явный размер сетки / число
  вызовов (для `Grid2D`, `CSR` и редукций `N → 1`), а `pass.rows()` служит сокращением для
  1D-построчных ядер. Все вычислительные WGSL-шейдеры вычисляют индекс как
  `id.x + id.y * groups.x * WORKGROUP` (из [`libs/wgpu/wgpu/ComputePass.hpp`](../../../libs/wgpu/wgpu/ComputePass.hpp)),
  чтобы не упираться в лимит 1D `65535 * 64 ≈ 4.19M` атомов.

### 4 режима доступа и канонический порядок обёрток

В аргументах используются обычный `const` из C++ и ровно **4 режима доступа**:

| Форма аргумента | Режим | Поведение рантайма |
| --- | --- | --- |
| `const T&` | `Read` | Только чтение неизменяемой версии; читатели идут параллельно |
| `T&` | `ReadWrite` | Модификация на месте (**in-place** через `Transfer::Versions::acquireInPlace`, когда рабочий буфер шага уже выделен и не удерживается внешним читателем). На GPU — 1 `read_write` привязка вместо 2. Явный `Data::carry` исчезает |
| `Write<T>` | `Write` | Перезапись с нуля: старые данные не читаются и не копируются, компилятор запрещает читать неинициализированный буфер |
| `Sum<T>`, `Min<T>`, `Max<T>` | `Reduce` | Ассоциативно-коммутативный вклад (короткие алиасы `Reduce<T, Op>`); разрешает параллельное выполнение независимых стадий и автоматическую вставку `op(Reduce)` в граф |

- **Канонический порядок обёрток** (единый и в `Signature`, и в реализациях): модификатор доступа
  всегда снаружи, область чтения — внутри (`const Initial<Pos>&`, `const All<Pos>&`, `Write<Pos>`,
  `Sum<Force>`). Передача вида ресурса по значению без `&` (кроме `Write`/`Sum`/`Min`/`Max`) —
  ошибка компиляции (`static_assert`).
- **Граница `.so` и перегруженные функции.** Runtime-сверка type-erased `Signature` через границу
  плагинов использует стабильный ключ `Lattice::typeKey<T>()` вместо `std::type_index`. Для
  перегруженных или шаблонных функций (например, `addPairForces`) предусмотрена явная подсказка
  сигнатуры `fn.impl<Signature>(variant, func)`.
- **Области чтения и каналы обмена:** `Initial<T>` (версия на входе в `Function`, вместо прежнего
  `Parallel::StepStart`), `All<T>` (все части), а для обмена пакетами по направленным рёбрам соседей
  `Data::Exchange` — `Write<Outgoing<T>>` (исходящие пакеты части `p → *`) и `const Incoming<T>&`
  (входящие пакеты части `* → q`); подробнее — [обмен гало и миграция](#обмен-гало-и-миграция-dataexchange-outgoingincoming).
- **Отдельные операции** (`sort`, `scan`, `fft`, `buildNeighbors`) — самостоятельные
  `Compute::Function` в `Flow`, а не режимы доступа:

```cpp
// ориентировочно
void calcCell(CpuPass&,  const Pos& pos, Write<CellIds> cells);
void sortCells(CpuPass&, const CellIds& in, Write<CellIds> sorted);
void buildNL(CpuPass&,   const Pos& pos, const CellIds& sorted, Write<NeighborList> nl);
```

### Единый контракт и две роли `Sum<T>`

Контракт для всех редукций (`Sum<T>`, `Min<T>`, `Max<T>`) един: **рантайм инициализирует буфер
редукции нейтральным элементом операции** (`0` для `Sum`, `±inf` для `Min`/`Max`), а **каждое ядро
строго накапливает свой вклад (`+=` / `min` / `max`)** — без флага перезаписи `first` и без
скрытого обнуления `Force` в предыдущей стадии.

- **Поэлементное сведение буферов между стадиями/частями (`Sum<Force>`):** `LJ`, `Coulomb`,
  `Bonds` и `WallForce` читают `const Pos&` и добавляют вклад в `Sum<Force>`. На разных устройствах
  движок запускает их **параллельно** в приватные буферы (каждый инициализируется нулём) и сам
  вставляет отдельную операцию `op(kind=Reduce)` с редуктором `(Buffer, Buffer) -> Buffer` бэкенда.
  На одном устройстве последовательные стадии могут накапливать в один буфер, обнулённый один раз
  перед первой редуцирующей стадией. Забытый `Sum<Force>` (написано `Force&`) безопасен: стадия
  просто встаёт строго по очереди без гонки.
- **Внутристадийная свёртка `N → 1` (`Sum<KineticEnergy>`):** в WGSL нет `atomicAdd(f32)`, поэтому
  сама реализация GPU-ядра выполняет локальное tree-reduction и пишет частичную сумму своей части
  в 1-элементный `Uniform` части; затем `op(Reduce)` складывает `P` скаляров.

### Пример 1: `VerletPredict` (2 прохода без CoW-регрессии, 4 бэкенда)

Если на `Pos` подписан асинхронный рендер (`Gate`/`published()` держит `N-1`), то `Pos&` на самой
**первой** стадии шага вызвал бы CoW-копию всего `Pos` (`A → B`) *до* ядра, а затем ядро снова
читало и писало бы `B` = **3 прохода по памяти вместо 2**. Поэтому первая стадия шага принимает
**`const Pos&` + `Write<Pos>`** (честные 2 прохода: чтение `A`, запись `B`, без привязки
`Initial<Pos>` к уровню вложенного `Flow`/`repeat`/`RK4`), а последующие `Wrap` и `WallConstraint`
правят уже свежий буфер шага `N` **in-place `Pos&`**. `Initial<T>` остаётся для значений прошлого
шага (`PrevForce = Compute::Initial<Fields::Force>`).

`Write<Fields::Force>` из `VerletPredict` убран: инициализацией `Force` владеет контракт
`Sum<Force>`, а на GPU число storage-буферов `VerletPredict` сокращается с 6 до 5.

```cpp
// ориентировочно — libs/particledynamics/StepParams.hpp
struct StepParams {
    float dt = 0.005f;
};

// ориентировочно — libs/integrators/integrators/VerletPredict.hpp
using PrevForce = Compute::Initial<Fields::Force>;

struct WallConstraint {
    using Signature = void(Fields::Pos&, Fields::Vel&);
};

struct VerletPredict {
    using Signature = void(const Fields::Pos&, Write<Fields::Pos>,
                           const Fields::Vel&, const PrevForce&,
                           const Fields::InvMass&, const StepParams&);
};
```

```cpp
// ориентировочно — libs/integrators/integratorscpu/VerletPredict.cpp
// Однородный доступ Data::Cpu::Field: column() для скаляра и column(a) по осям
using namespace ParticleDynamics::Cpu;

void verletPredictScalar(Compute::CpuPass& pass, const Pos& prevPos,
                         Compute::Write<Pos> pos, const Vel& vel,
                         const PrevForce& prevForce, const InvMass& invMass,
                         const StepParams& p) {
    const size_t begin = pass.begin(), end = pass.end();
    const auto invM = invMass.column();
    const float dt = p.dt, halfDt = 0.5f * dt;

    for (size_t a = 0; a < Pos::ColumnCount; ++a) {
        const auto x0 = prevPos.column(a), v = vel.column(a), f = prevForce.column(a);
        auto x1 = pos.column(a);
        for (size_t i = begin; i < end; ++i)
            x1[i] = x0[i] + (v[i] + f[i] * invM[i] * halfDt) * dt;
    }
}
```

```cpp
// ориентировочно — libs/integrators/integratorscpu/VerletPredictAvx2.cpp
using namespace ParticleDynamics::Cpu;

void verletPredictAvx2(Compute::CpuPass& pass, const Pos& prevPos,
                       Compute::Write<Pos> pos, const Vel& vel,
                       const PrevForce& prevForce, const InvMass& invMass,
                       const StepParams& p) {
    const size_t begin = pass.begin(), end = pass.end();
    const float* invM = invMass.column().data();
    const float dt = p.dt, halfDt = 0.5f * dt;
    const __m256 vDt = _mm256_set1_ps(dt), vHalf = _mm256_set1_ps(halfDt);

    for (size_t a = 0; a < Pos::ColumnCount; ++a) {
        const float* x0 = prevPos.column(a).data();
        const float* v = vel.column(a).data();
        const float* f = prevForce.column(a).data();
        float* x1 = pos.column(a).data();
        size_t i = begin;
        for (; i + 8 <= end; i += 8) {
            __m256 a_i = _mm256_mul_ps(_mm256_loadu_ps(f + i), _mm256_loadu_ps(invM + i));
            __m256 v_h = _mm256_fmadd_ps(a_i, vHalf, _mm256_loadu_ps(v + i));
            _mm256_storeu_ps(x1 + i, _mm256_fmadd_ps(v_h, vDt, _mm256_loadu_ps(x0 + i)));
        }
        for (; i < end; ++i)
            x1[i] = x0[i] + (v[i] + f[i] * invM[i] * halfDt) * dt;
    }
}
```

```cpp
// ориентировочно — libs/integrators/integratorswgpu/VerletPredict.cpp
using namespace ParticleDynamics::Wgpu;

inline constexpr ::Wgpu::ShaderSpec kVerletPredictShader{
    .moduleDir = INTEGRATORS_SHADERS,
    .file = "VerletPredict.wgsl",
    .workgroupSize = 64,
};

void verletPredictWgpu(Compute::WgpuPass& pass, const Pos& prevPos,
                       Compute::Write<Pos> pos, const Vel& vel,
                       const PrevForce& prevForce, const InvMass& invMass,
                       const Uniform<StepParams>& p) {
    struct PartInfo { uint32_t rows, capacity; };
    pass.dispatch(kVerletPredictShader, pass.rows(), prevPos, pos, vel, prevForce, invMass, p,
                  PartInfo{uint32_t(pass.rows()), uint32_t(pos.capacity())});
}
```

```wgsl
const WORKGROUP: u32 = 64u;
struct StepParams { dt: f32 };
struct PartInfo   { rows: u32, capacity: u32 };
@group(0) @binding(0) var<storage, read>       prevPos: array<f32>;
@group(0) @binding(1) var<storage, read_write> pos: array<f32>;
@group(0) @binding(2) var<storage, read>       vel: array<f32>;
@group(0) @binding(3) var<storage, read>       prevForce: array<f32>;
@group(0) @binding(4) var<storage, read>       invMass: array<f32>;
@group(0) @binding(5) var<uniform>             step: StepParams;
@group(0) @binding(6) var<uniform>             part: PartInfo;

@compute @workgroup_size(WORKGROUP)
fn main(@builtin(global_invocation_id) id: vec3<u32>, @builtin(num_workgroups) groups: vec3<u32>) {
    let i = id.x + id.y * groups.x * WORKGROUP; // 2D dispatchCovering
    if (i >= part.rows) { return; }
    for (var a = 0u; a < 3u; a++) {
        let k = a * part.capacity + i;
        pos[k] = prevPos[k] + (vel[k] + prevForce[k] * invMass[i] * 0.5 * step.dt) * step.dt;
    }
}
```

```cpp
// ориентировочно — packages/integrators-cuda/VerletPredict.cu (внешний модуль)
using namespace ParticleDynamics::Cuda;

void verletPredictCuda(Compute::CudaPass& pass, const Pos& prevPos,
                       Compute::Write<Pos> pos, const Vel& vel,
                       const PrevForce& prevForce, const InvMass& invMass,
                       const Uniform<StepParams>& p) {
    pass.launch(verletPredictKernel, prevPos.ptr(), pos.ptr(), vel.ptr(), prevForce.ptr(),
                invMass.ptr(), p.ptr(),
                uint32_t(pass.rows()), uint32_t(pos.capacity()));
}
```

### Пример 2: `LennardJones` (с `SpaceBox` и честным циклом по `All<Pos>` в WebGPU/CUDA)

WebGPU не поддерживает bindless массивы storage-буферов и ограничен `maxStorageBuffersPerShaderStage`
(по умолчанию **8**), поэтому передать `All<Pos>` в один `dispatch` нельзя. `All<Pos>` — это
индексная коллекция частей, и GPU/CUDA-ядро крутит явный цикл `for (size_t k = 0; k < allPos.size(); ++k)`
(по аналогии с реальным [`libs/forcefields/forcefieldswgpu/Stages.cpp`](../../../libs/forcefields/forcefieldswgpu/Stages.cpp)).
Во всех бэкендах `force` (`Sum<Force>`) уже инициализирован нулём рантаймом, поэтому все итерации
`k` строго накапливают вклад (`+=`) без флага `first`:

```cpp
// ориентировочно — libs/forcefields/forcefields/LennardJones.hpp
struct LennardJones {
    struct Params { float epsilon = 1.0f, sigma = 1.0f, cutoff = 2.5f; };
    using Signature = void(const All<Fields::Pos>&, const SpaceBox&,
                           const Params&, Sum<Fields::Force>);
};
```

```cpp
// ориентировочно — реализации (свободные функции, 0 полей)
void ljScalar(Compute::CpuPass& pass, const All<Pos>& allPos, const SpaceBox& space,
              const LennardJones::Params& p, Sum<Force> force) {
    const float cut2 = p.cutoff * p.cutoff, sig2 = p.sigma * p.sigma, eps24 = 24.0f * p.epsilon;
    const Pos& mine = allPos[pass.part()];
    const auto [mx, my, mz] = mine.columns();
    const auto [fxOut, fyOut, fzOut] = force.columns();
    for (size_t i = pass.begin(); i < pass.end(); ++i) {
        float fx = 0, fy = 0, fz = 0;
        for (const Pos& other : allPos) {
            const auto [ox, oy, oz] = other.columns();
            for (size_t j = 0; j < other.rows(); ++j) {
                // minimum image по space
                float dx = mx[i] - ox[j], dy = my[i] - oy[j], dz = mz[i] - oz[j];
                space.wrapDelta(dx, dy, dz);
                const float r2 = dx * dx + dy * dy + dz * dz;
                if (r2 == 0.0f || r2 >= cut2) continue;
                const float invR2 = sig2 / r2, sr6 = invR2 * invR2 * invR2;
                const float mag = eps24 * sr6 * (2.0f * sr6 - 1.0f) / r2;
                fx += mag * dx; fy += mag * dy; fz += mag * dz;
            }
        }
        fxOut[i] += fx; fyOut[i] += fy; fzOut[i] += fz;
    }
}

void ljWgpu(Compute::WgpuPass& pass, const All<Pos>& allPos, const Uniform<SpaceBox>& space,
            const Uniform<LennardJones::Params>& p, Sum<Force> force) {
    struct PairInfo { uint32_t rows, otherRows, capacity, same; };
    const auto& mine = allPos[pass.part()];
    for (size_t k = 0; k < allPos.size(); ++k) {
        const auto& other = allPos[k];
        const PairInfo info{uint32_t(pass.rows()), uint32_t(other.rows()),
                            uint32_t(force.capacity()), k == pass.part() ? 1u : 0u};
        pass.dispatch(kLjPairsShader, pass.rows(), mine, other, force, space, p, info); // 3 storage-буфера
    }
}

void ljCuda(Compute::CudaPass& pass, const All<Pos>& allPos, const Uniform<SpaceBox>& space,
            const Uniform<LennardJones::Params>& p, Sum<Force> force) {
    const auto& mine = allPos[pass.part()];
    for (size_t k = 0; k < allPos.size(); ++k) {
        const auto& other = allPos[k];
        pass.launch(ljPairsKernel, mine.ptr(), other.ptr(), force.ptr(), space.ptr(), p.ptr(),
                    uint32_t(pass.rows()), uint32_t(other.rows()), uint32_t(force.capacity()),
                    k == pass.part());
    }
}
```

### Сборка и автономное использование (без `Lattice`)

Ограничений на число бэкендов и вариантов на одном бэкенде нет (`(backend, variant, requiredCaps, trampoline)`,
где `requiredCaps` — фильтр возможностей из [паспорта железа](../plans/Execution.md#профиль-железа-и-загрузка-блоков)):

```cpp
// ориентировочно — Function не владеет Uniform/Table, все ресурсы живут у вызывающего кода
Data::Table atoms{{.parts = 4, .capacity = 32768}};
atoms.add<Fields::Pos>();
atoms.add<Fields::Vel>();
atoms.add<Fields::Force>();
atoms.add<Fields::InvMass>();

Data::Uniform<StepParams>           stepParams{{.dt = 0.005f}};
Data::Uniform<SpaceBox>             spaceBox;
Data::Uniform<LennardJones::Params> ljParams{{.epsilon = 1.0f, .sigma = 1.0f, .cutoff = 3.0f}};
Data::Uniform<KineticEnergy>        ke;

auto lj = Compute::fn<LennardJones>(); // не требует Runtime&
lj.impl("scalar", ljScalar);
lj.impl("wgpu",   ljWgpu);
lj.impl("cuda",   ljCuda);
lj.bind(ljParams); // привязывает ссылку к внешнему ljParams (живёт дольше step)

auto predict = Compute::fn<VerletPredict>();
predict.impl("scalar", verletPredictScalar);
predict.impl("avx2",   verletPredictAvx2, CpuCaps::AVX2);
predict.impl("wgpu",   verletPredictWgpu);

Compute::Runtime rt; // локальные устройства обнаруживаются и меняются в рантайме
for (auto& dev : Machine::discoverDevices())
    rt.addDevice(dev);

Compute::Flow body("body");
body.add(lj);
Compute::Flow stepFlow("step");
stepFlow.add(predict);
stepFlow.add(std::move(body));
stepFlow.publish(atoms);

// Шейдеры прогреваются и валидируются здесь; ресурсы живут дольше step.
auto step = rt.compile("md.step", stepFlow, atoms, stepParams, spaceBox, ke);
for (int i = 0; i < 100; ++i)
    step();
// Для перекрытия шагов и снижения сетевого RTT на кластере — неблокирующий step.submit() / step.run(N).
```

- По умолчанию имя функции для таблиц `ops`/`placement` и ошибок берётся из `typeName<Desc>()`;
  для нескольких экземпляров (`ljWater`, `ljWall`) передаётся вторым аргументом в
  `Compute::fn<LennardJones>("lj/wall")`.
- Для локальных операций без внешних плагинов описание `Desc` не обязательно:
  `Compute::fn("wrap", wrapCpu, wrapWgpu)` сам выводит сигнатуру из реализаций.
- Ядра остаются stateless: для `WallConstraintWgpu` ресурсы `Geometry::Program` и `Materials`
  передаются через `Signature` как `Data::Buffer`, а кэш скомпилированных шейдеров/пайплайнов
  живёт внутри `WgpuPass` по ключу `ShaderSpec` — тогда `Boundaries` без переписывания работают
  на 2+ GPU и удалённых нодах.

## Автоматические проверки и бенчи паритета

```cpp
// ориентировочно
// Прогоняет fn на эталоне (scalar) и на каждом другом совместимом варианте/бэкенде.
Compute::verifyBackendParity(rt, predict, atoms, stepParams, {.absTol = 1e-5f, .relTol = 1e-5f});

// Прогоняет fn по сетке размеров на всех совместимых (device, variant) для lbm.
Compute::benchBackends(rt, predict, atoms, stepParams, {.sizes = {1000, 10000, 100000, 1000000}});
```

## Несколько функций, буферы пула и прерывание (квантование)

`Runtime` поддерживает произвольное число скомпилированных функций: независимые симуляции
(`simA`, `simB`), `1` писатель + `N` читателей через `published()` (`latest` / `exact`), либо
последовательный вызов двух пишущих функций над общим `Buffer` (параллельная запись в один
`Buffer` из разных потоков — явная ошибка контракта).

### Политика буферов пула (`1 / 2 / 3` и `Data::TableAdapter`)

- **`1` буфер (in-place):** поля без `Initial<T>` и без полноразмерных внешних читателей
  (`InvMass`, `Kind`). Требует `Transfer::Versions::acquireInPlace(Snapshot)` (отделение рабочего
  слота шага от `Gate`/`Source::latest_`).
- **`2` буфера (пинг-понг):** поля, у которых внутри `Function` одновременно нужна входная и
  новая версия (`Initial<Force>` + текущий шаг в Verlet, `Initial<Pos>` + `Write<Pos>` при
  наличии внешнего читателя).
- **`3` буфера (lock-free triple buffering):** выделяется **только** пока на всё поле подписан
  полноразмерный zero-copy читатель (например, 3D-рендер `Pos` прямо из VRAM), и освобождается при
  отписке. Для гигантских полей допустим жёсткий лимит `maxBuffers = 2` (честный backpressure).
- **Оконное чтение в GUI (`0` лишних буферов):** скроллируемая таблица строк продолжает
  использовать существующий `Data::TableAdapter` (стриминг видимого окна строк без пересоздания
  `Transfer::Projection` на каждый сдвиг); точечный снимок для CLI/инспектора копирует нужные
  строки в собственный мини-буфер на границе шага.

### Остановка и квантование (`batchBudgetUs` + `requestPreempt()`)

- **Штатная остановка и перекомпиляция** происходят **на границе шага**. При закрытии приложения
  посреди многосекундного шага диспетчер прекращает выдачу оставшихся `ops` — без обещания отката
  `Vel` на `N-1` при `1` буфере (откат при падении ноды в кластере идёт из контрольной точки).
- **Интерактивный рендер посреди долгого шага:** пока `Graphics` пишет напрямую в
  `Wgpu::CommandList` мимо `Compute::Runtime`, рендер выставляет явный сигнал
  `deviceQueue.requestPreempt()`. Очередь устройства дробит выдачу на кванты в пределах
  `batchBudgetUs` (например, `4000 us`) и делает паузу только когда выставлен флаг ожидания кадра —
  никаких пузырей простоя на каждом 4-мс рубеже и никакой блокировки кадра на 500 мс. На быстрых
  шагах (`< batchBudgetUs`) накладные расходы нулевые.

## Кластер и удалённые ноды (отдельный этап)

Указатель на C++-функцию (`fn.impl("cuda", ljCuda)`) действителен только в локальном процессе.
Поэтому:

- **Этап 1 (локальный `Runtime`):** все реализации вызываются напрямую в процессе (CPU Scalar,
  AVX2/AVX-512, 1+ WGPU, 1+ CUDA/HIP).
- **Этап 2 (кластер / удалённые ноды):** на каждой воркер-ноде заводится **каталог реализаций внутри
  `Runtime`/`Worker`** (без глобальных синглтонов — наполняется пакетами `Lattice` при загрузке) по
  стабильному строковому ключу `(opKey, backend, variant)`. Все входы ядра, включая
  `Geometry::Program` и `Materials` для `WallConstraint`, обязаны быть `Data::Buffer`
  (никаких ссылок на `Cpu::WallLaws&` вне буферов).

### Обмен гало и миграция (`Data::Exchange`, `Outgoing`/`Incoming`)

Вместо предметного режима `Neighbors<T>` обмен между соседними частями строится на одном
транспортном примитиве **`Data::Exchange`** — по одному `Transfer::Versions` на каждое направленное
ребро графа соседей `p → q` — и двух симметричных видах доступа: `Write<Outgoing<T>>` и
`const Incoming<T>&`. Для планировщика `Compute` каждое ребро является обычным `Transfer::Versions`:
`Copy` вставляется только при `device(p) != device(q)` (на одном устройстве — 0 копий, без
глобального барьера по кластеру), а по сети/PCIe едет фактический объём `actualBytes`, а не вся
ёмкость пула. На том же примитиве работает и 3-проходный обмен `X → Y → Z` (6 сообщений вместо 26).

| Слой | Что знает | Что делает |
| --- | --- | --- |
| **`Compute`** | Граф рёбер `p → q`, `Outgoing` / `Incoming` | Вставляет `Transfer::Copy` между доменами и нодами |
| **`Data`** | `FieldSchema`, `SendLists` (`uint32_t[]`), `Exchange` | Обобщённые `packField`/`unpackField` и `packSlice`/`unpackSlice` (0 знаний о `Pos` и `SpaceBox`) |
| **`Boundaries` / `ParticleDynamics`** | `Pos`, `SpaceBox`, `cutoff`, боксы частей | По триггеру строит `SendLists` и мигрирует атомы; `shiftGhostPos` сдвигает хвост `[owned .. total)` |
| **`ForceFields` (`LJ`, `Coulomb`, …)** | Только физика формулы | Читает `Pos` (+ опциональный `NL`) и пишет `Sum<Force>` |

- **Две общие пары функций в `libs/data` (один раз на все алгоритмы):**
  1. `packField<Tag>` / `unpackField<Tag>` для любых полей `Data::Table` по `FieldSchema` и
     `Data::SendLists` (на GPU — один универсальный шейдер `GatherRows.wgsl` в `libs/data/shaders/`);
     распаковка дописывает призрачные строки in-place в хвост `[owned .. total)`, поэтому силы
     (`LJ`, `Coulomb`) выполняют 1 `dispatch` на часть и занимают 3 storage-буфера WebGPU вместо
     привязки 26 соседей. Тот же механизм обслуживает миграцию всех `State`-полей;
  2. `packSlice` / `unpackSlice` для регулярных сеток (`Data::Tensor`, `Grid2D`/`3D`).
- **Опциональные операции по триггеру.** Пространственная сетка, `NeighborList`, миграция и
  пересборка `SendLists` **не входят в каждый шаг** — они выносятся в отдельную скомпилированную
  функцию `rebuild`, вызываемую по триггеру (`maxDisplacement > skin / 2`). На обычном шаге (`step`)
  `packField` обновляет только координаты по сохранённым `SendLists` с уже известными размерами
  пакетов (0 readback с GPU).

```cpp
// ориентировочно — libs/data (0 знаний о Pos, координатах и SpaceBox)
template<class Tag>
void packFieldCpu(Compute::CpuPass&, const Data::Cpu::Field<Tag>& src,
                  const Data::SendLists& lists,
                  Compute::Write<Compute::Outgoing<Data::FieldPacket<Tag>>> outbox) {
    for (size_t e = 0; e < outbox.size(); ++e) {
        const auto indices = lists.indices(e);
        auto dst = outbox[e].resize(indices.size());
        Data::gatherRows(src, indices, dst);
    }
}

template<class Tag>
void unpackFieldCpu(Compute::CpuPass&,
                    const Compute::Incoming<Data::FieldPacket<Tag>>& inbox,
                    Data::Cpu::Field<Tag>& dst) {
    size_t writeAt = dst.ownedRows();
    for (size_t e = 0; e < inbox.size(); ++e) {
        Data::appendRows(inbox[e], dst, writeAt);
        writeAt += inbox[e].rows();
    }
    dst.setTotalRows(writeAt);
}

// ориентировочно — libs/boundaries (только для Pos и только при периодических осях)
void shiftGhostPos(Compute::CpuPass&, Pos& pos,
                   const GhostEdgeRanges& ranges, const SpaceBox& space) {
    auto [x, y, z] = pos.columns();
    for (const auto& r : ranges) {
        if (!r.hasPeriodicShift()) continue;
        const auto s = space.shift(r.wrapDir);
        for (size_t i = r.begin; i < r.end; ++i) {
            x[i] += s.x; y[i] += s.y; z[i] += s.z;
        }
    }
}
```

## Граница с `Lattice` и таблицы наружу

### Мост с `Lattice` (`ComputeSlotNode` и `Ref<Compute::Runtime>`)

В ядре `Lattice` ([`NodeViews.hpp:1121`](../../../../Lattice/kernel/NodeViews.hpp)) стоит жёсткий
`static_assert(std::is_convertible_v<T*, Bases*>)`, поэтому `Compute::Fn<Desc>` из автономной
библиотеки не может напрямую наследовать предметный `ContributionAPI` (`ForceAPI`, `BoundaryAPI`,
`DiagnosticAPI`). В `packages/` используется один тонкий шаблонный мост
`ComputeSlotNode<Desc, SlotAPI>`, а сторонние бэкенд-плагины регистрируют свои реализации напрямую
в единый каталог `Compute::Runtime` по ключу `(opKey, backend, variant)` — тот же самый, который
на Этапе 2 работает на воркер-нодах:

```cpp
// ориентировочно — packages/forcefields/compose.cpp
auto composeLj(Lattice::NodeBuild& slot) {
    Lattice::Ref<Compute::Runtime> rt = slot.mount<Compute::Runtime>();
    auto node = slot.construct<ComputeSlotNode<LennardJones, ForceAPI>>(rt);
    node->impl("scalar", ForceFields::Cpu::ljScalar);
    node->impl("wgpu",   ForceFields::Wgpu::ljWgpu);
    node.executeOn(slot.require<Tasks::Queue>("commands"));
    // Изменение параметра публикует новую версию Data::Uniform<Params> на потоке симуляции:
    node.param("epsilon", ...).setter([](auto& self, float v) { self.setEpsilon(v); });
    return node;
}

// ориентировочно — packages/forcefields-cuda/compose.cpp (сторонний плагин)
void registerForceFieldsCuda(Compute::Runtime& rt) {
    rt.registerImpl<LennardJones>("cuda", ForceFields::Cuda::ljCuda);
}
```

### Отказ от `Lattice::Pipeline` / `PipelineAPI`

- В дереве `Lattice` остаются только плоские смысловые слоты предметной модели (`integrator`,
  `boundaries`, `forces`, `controls`, `diagnostics`) и общие параметры уровня симуляции (`dt` в
  `Data::Uniform<StepParams>` — выше `Verlet`).
- Скелет шага живёт в предметной модели (`packages/classicmd/compose.cpp` собирает `Compute::Flow`
  из активных слотов в `configure`).
- Вместе с `Tasks::Loop` (переводится на `std::function<void()>`) с `Lattice::PipelineAPI`
  снимаются `Telemetry::StepSampler`, `Boundaries::Cpu::BoundaryPublisher`,
  `ParticleDynamics::ParticleSource` и ветка `publish` в `ClassicMD`.

### Разделение таблиц без дублирования с `Nodes` и `Scheduler`

| Владелец | Таблицы | Колонки |
| --- | --- | --- |
| **`Nodes/topology`** (единственный владелец железа) | `devices`, `links` | `device_id`, `node`, `backend`, `batch_budget_us`, `mem_used`, `mem_budget`, `load`; `from_device`, `to_device`, `transport`, `bw_gbps`, `latency_us` |
| **`Scheduler` / `Compute`** (владеет `Compute::Runtime` и слотом `policy: Manual \| HEFT`) | `functions`, `placement`, `ops`, `edges`, `model` | `functions`: `fn_id`, `name`, `priority`, `step_us`, `hz`; `placement`: `fn_id`, `path`, `part`, `device_id`, `impl`, `source`; `ops`: `op_id`, `fn_id`, `kind`, `path`, `part`, `device_id`, `impl`, `est_us`, `fact_us`; `edges`: `from_op`, `to_op`, `kind`, `resource`, `part`, `bytes` |

Пакеты симуляции (`ClassicMD`, `FluidLBM` и др.) **не экспортируют** таблицы графа.

## Осознанные ограничения

Из Legion и StarPU **не переносятся**:

- **Динамические `EquivalenceSet` и произвольно перекрывающиеся логические регионы** — регулярный
  шаг над `(part, buffer)` компилируется на порядок проще и дешевле.
- **Распределённый GC** — время жизни версий детерминировано пулом буферов и `ReadLease`.
- **Произвольные runtime-перестановки layout (AoS/SoA/аффинные аксессоры)** — жёсткий SoA
  (`FieldView`) естественно ложится на SIMD и GPU-шейдеры.
- **`void*`-интерфейс уровня C и `va_args`** — доступ и типы проверяются на этапе компиляции C++.

## Ссылки

- [Исполнение шага на устройствах и нодах](StepRuntime.md) — алгоритмы переносов, моделей стоимости, HEFT, балансировки и отказов.
- [Ресурсы и размещение](Placement.md) — два уровня разбиения, маршруты, трасса и виртуальные ноды.
- [Параллельный код и данные](ParallelCode.md) — исходный проект API стадий и данных.
- [План миграции](../plans/Execution.md#новый-api-вычислений-и-миграция) — пошаговый переход с текущего API.
