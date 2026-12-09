# Data: базовые структуры данных

Целевая граница библиотеки — базовые примитивы Array, Tensor, Table, CSR, Graph и другие
структуры без предметной семантики. Graph здесь пока не реализован. Предметные
представления (например, Mesh) принадлежат библиотекам своих доменов поверх Data/Transfer.
Меш реализован в [Geometry](../geometry/README.md).

Библиотека типизированных данных (`libs/`, цель `Data`) поверх Transfer. Реализация
заголовочная, цель подключает `Transfer.cpu`; runtime Lattice и GPU не требуются.
Подключение: `#include <data/Array.hpp>`, в xmake — `add_deps("Data")`.
GPU-доступ подключается отдельно: `<datawgpu/Array.hpp>`, `<datawgpu/ArrayInput.hpp>`, цель `Data.wgpu`.

Типы данных разложены по ролям, каждая роль — свой файл:

| Роль | Что это | Массив | Таблица | Тензор |
|---|---|---|---|---|
| Владелец | хранит версии и публикует новую (`write` → `publish`) | `Array.hpp` | `Table.hpp` | `Tensor.hpp` |
| View | доступ к одной версии в своей памяти, ничем не владеет | `ArrayView.hpp` | `Field.hpp` | `TensorView.hpp` |
| Input | последняя версия чужих данных в памяти читателя | `ArrayInput.hpp` | `FieldInput.hpp` | — |

`Read` и `Write` владельца — view версии, которая живёт, пока жив Read или Write. GPU-варианты
массива — те же три файла в `datawgpu/`. Output — запись в чужую память, которая становится
новой версией владельца, — появится вместе с исполнителем конвейера.

| Класс | Назначение |
|---|---|
| `Array<T>` | Владеющий массив фиксированного размера: пул версий, типизированные Read/Write и публикация через Transfer |
| `ArrayInput<T>` | Типизированное чтение последней доставленной версии массива в выбранном домене через `Transfer::Input` |
| `Data::Wgpu::Array<T>`, `Data::Wgpu::ArrayInput<T>` | Те же ресурсы и входы с native GPU-view вместо CPU span; цель `Data.wgpu` |
| `ArrayView<T>` | Невладеющий типизированный доступ к непрерывному CPU-массиву; прямой span или проверка байтов при получении доступа |
| `Table` | Единственная таблица библиотеки — и для состояния шага, и для справочников. Строки разрезаны на части (у справочника одна), колонки объединены в поля — колонки, которые пишутся вместе. Поле объявляет тег (`add<Pos>()`: `using Columns = std::tuple<X, Y, Z>`, тег без `Columns` — одна колонка, типы колонок любые) или список колонок во время работы (`add(name, columns)`). У каждого поля каждой части свои версии `Transfer::Versions`: пишутся в домене писателя, читаются точно в любом ([проект](../../docs/ru/articles/StepRuntime.md#данные-поля-частей)). `reserve(capacity, memory)` — больше строк: последние версии переписываются в новую раскладку, читатели находят схему любой версии (`schemas(field)`) |
| `FieldSchema` | Раскладка буфера поля: колонки подряд блоками по ёмкости (кратна 64 строкам), затем заголовок в 64 байтах — строки, ёмкость, ключ схемы. GPU-ядра читают колонки со смещений `k × capacity`, читатель без общего кода — строки из заголовка |
| `FieldView`, `Cpu::read<Tag>`/`write<Tag>` | Колонки поля по тегам: `column<Tag::X>()` — `span` строк; `write` пишет заголовок |
| `ColumnsView`, `Cpu::columns` | Колонки поля по номеру и типу — для колонок, известных только во время работы; `setRows` — заголовок новой версии |
| `Rows` | Таблица из одной части как `Lattice::Table`: справочники, CLI и инспектор (`view`/`addRow`/`columns`/`rows`/`set`), загрузчик. Запись ячейки — новая версия её поля; рост — `reserve`; строки по тексту колонки-ключа (`setKey<Tag>()`, `addRow(name)`, `requireRow(name)`), `set<Tag>(row, value)`, `at<Tag>(row)` |
| `TableAdapter` | Общий адаптер любой `Data::Table` к `Lattice::Table` (`<data/TableAdapter.hpp>`): склеивает части по порядку, читает окна и ячейки через `Transfer::Versions::read` в `host` (без копии для CPU, через транспорт для GPU/удалённых доменов) и публикует новую версию при правке |
| `Color` | Цвет 8 бит на канал; как ячейка таблицы — значение `"#rrggbb"` или `"#rrggbbaa"` (`Lattice::CellTraits<Data::Color>`), принимает их же или `[r, g, b(, a)]` в 0..1 |
| `Publication` | Поля таблицы для читателей в согласованной точке (конец шага): доменно-независимый шлюз `publish()` фиксирует последние версии без копирования в их текущем домене (`cpu0` или `gpu0`); `FieldInput` на том же GPU берёт zero-copy alias, на другом домене — переносит напрямую; рабочие версии середины шага читатели не видят |
| `FieldInput` | Последняя версия поля одной части в домене читателя (рендер) — рабочая или опубликованная (`Publication`): схема версии из реестра поля по ключу раскладки, `offset(column)` и `header()` — где колонки и строки этой версии |
| `Data::Wgpu::FieldView`, `read`/`write`, `binding` | Поле на GPU: одна привязка на поле, `offset<Column>()` — начало колонки в элементах для шейдера; цель `Data.wgpu` |
| `CSR<T, Offset>` | Сжатые строки переменной длины: `assign(lengths)` строит смещения префиксной суммой, отказ при переполнении типа смещения не меняет строки; `offsets()` — `rows + 1` значений |
| `TensorView<T, Rank>` | Невладеющий N-мерный вид: форма и шаги в элементах, row-major из непрерывных значений; `t(i, j, k)`, `t[i]` — вид меньшего ранга, `slice(axis, begin, count)` сохраняет шаги родителя; `values()` — только для непрерывного вида |
| `Tensor<T, Rank>` | Ресурс фиксированной формы с CPU-доступом: Array всех элементов в row-major и форма; версии и доставка — как у Array, GPU-варианта пока нет; читатель доставленного lease задаёт форму сам (`Read{lease, shape}`), lease другого размера отклоняется |

`Lattice::Table` — header-only контракт. Действия `view`/`addRow` объекту даёт
композиция: `Lattice::exportTable(obj)`.

Общий минимальный контракт Region/Access реализован в [Parallel](../parallel/README.md)
и проверен на Array и доменном Mesh, до добавления новых контейнеров.
Размещения и согласованность обеспечивает существующая Replica Transfer; Parallel описывает вычислительные зависимости.
[Целевой контракт и ограничения текущей реализации](../../docs/ru/articles/Placement.md#контракт-данных-и-вычислительных-зависимостей).

## Локальный массив

`ArrayView` хранит только `std::span`: типизированный локальный доступ не создаёт запросов,
очередей, копий или выделений памяти. Проверок на элемент нет, алгоритм получает обычный span.

```cpp
#include <array>
#include <vector>
#include <data/ArrayView.hpp>

using Coordinate = std::array<float, 3>;
std::vector<Coordinate> coordinates(1024);
Data::ArrayView<Coordinate> local{std::span<Coordinate>{coordinates}};
for (auto& p : local.values()) p = {1, 2, 3};
```

Владелец массива обеспечивает время жизни памяти и исключительный доступ для записи.
Resize/переразмещение владельца инвалидирует полученные представления. `fromBytes(bytes, schema)`
проверяет схему типа, кратность размера и фактическое выравнивание один раз при получении
доступа; пустой массив допустим. Представление не создаёт C++-объекты в переданных байтах:
они должны существовать в хранилище. Элементы — trivially copyable standard-layout значения;
в переносимых данных нет указателей и ссылок на локальные ресурсы процесса.

`ArrayView<T>::byteRange(extent, offset, count)` отображает логический непрерывный
диапазон записей в ByteRange Transfer с проверкой границ и переполнения. Data не зависит
от Region/Access Parallel; интерпретация вычислительных зависимостей остаётся у вызывающего кода.

`ArrayView<T>::schema()` учитывает полный ключ C++-типа, размер, выравнивание и формат массива;
`const` схему не меняет. Это идентификатор native-раскладки совместимой сборки, не описание
полей или сетевой формат для разных ABI/endian. Такой перенос требует явной схемы и преобразования.

## Владеющий CPU-массив

`Array<T>` создаёт `Transfer::Source` с ограниченным пулом allocation. Размер и схема
фиксируются при создании; версии, готовность, backpressure и время жизни памяти ведёт
Transfer. Постоянной отдельной копии данных в Array нет. Типизированный CPU-доступ входит
в основной контракт библиотеки, отдельного адаптера или цели сборки не требуется.

```cpp
#include <array>
#include <data/Array.hpp>

using Coordinate = std::array<float, 3>;
Transfer::Cpu::Provider host{{1}};
Data::Array<Coordinate> coordinates{Transfer::uniqueDataset(), host, 1024};
if (auto write = coordinates.write()) {
    auto values = write->values();
    for (auto& p : values) p = {1, 2, 3};
    write->publish(); // выдаёт Transfer::Snapshot, mutable span больше не используется
}
if (auto read = coordinates.read()) {
    auto values = read->values(); // span<const Coordinate>, версия закреплена Read
    // Обычный локальный цикл; checks/Transfer-вызовов на элемент нет.
}
```

Provider живёт до уничтожения ресурса; писатель вызывается из контекста владельца.
`write()` возвращает пустой результат при занятых allocation или закрытом ресурсе.
`whenWritable()` — существующее событие Transfer: после готовности следует повторить
попытку записи. Полученный allocation нужно заполнить целиком, его прежнее содержимое
не определено. Отказ от Write освобождает allocation без публикации.

`read()` не блокирует: до первой публикации и при Pending producer результат пустой,
Failed producer сообщает ошибку. Старый Read сохраняет прежнюю версию во время подготовки
и публикации новой. Пул и бюджет берутся из `Transfer::PoolLimits`; политика снятия cached
latest при нехватке памяти совпадает с [Source](../transfer/README.md).

Read и Write перемещаемые. После перемещения, публикации Write или `releaseAfter` повторный
вызов `values()` у потреблённого handle отклоняется. Получать span из временного handle
нельзя; уже выданные span остаются невладеющими и не должны переживать свой доступ.
Проверка действительности handle выполняется при получении span, а цикл работает напрямую.

Для асинхронного потребителя `read.releaseAfter(done)` передаёт удержание памяти completion
его работы. Ранее полученный span допустим для этой работы до её физического завершения.
Старый Read может пережить ресурс и provider; Write после уничтожения ресурса не может
опубликоваться. `close()` прекращает новые записи и чтение latest, сохраняя существующих читателей.

`source()` открывает исходный Source для Link/Input и метаданных без второй системы версий.
Полученный извне готовый lease можно превратить в типизированное чтение:

```cpp
Data::Array<Coordinate>::Read received{snapshot.read()};
auto values = received.values(); // схема и CPU-доступ проверены при создании Read
```

`values()` рассчитан на CPU-хранилище. Общий `view()` возвращает native-представление
бэкенда: CPU `ArrayView` или GPU-view, описанный ниже. Изменение размера ресурса остаётся
следующим этапом. Массив не запрашивает междоменную передачу при локальном доступе.

## Массив в домене потребителя

`ArrayInput<T>` явно создаёт `Transfer::Input` для чтения массива в выбранном домене.
Он принимает `Array<T>&` либо `Transfer::Source&` и готовый `DomainAPI`; транспорт,
контекст доставки, backpressure и выбор последней версии остаются в Transfer.

```cpp
#include <data/ArrayInput.hpp>
#include <transfercpu/Domain.hpp>

// source — Array<Coordinate>, executor/events — контекст потребителя.
Transfer::Cpu::Domain consumer{{2}, executor, &events};
Data::ArrayInput<Coordinate> input{source, consumer};
consumer.serve();
if (auto read = input.read()) {
    auto values = read->values(); // тот же Array<Coordinate>::Read и span<const Coordinate>
    auto version = read->stamp(); // версия источника сохраняется при передаче
    auto domain = read->domain(); // размещение в домене потребителя
}
input.close();
// Обслуживать домен до input.idle(), затем закрыть общий транспорт его владельцем.
```

Схема, размер элементов, CPU-доступ и выравнивание проверяются при получении Read.
В цикле по span нет запросов или проверок на элемент. В совместимом локальном домене
Transfer может использовать alias без копии; в разных CPU-доменах текущий CPU-транспорт
копирует данные. Прямой `Array::read()` не создаёт Input и не запускает передачу.

До первой доставки и после close `read()` пуст. Пока новая версия ожидает producer,
копирование или доставку, доступна последняя доставленная версия. Отказ передачи виден
через `error()` и не повреждает прежнюю версию. Несовместимая схема доставленного массива
отклоняется исключением при `read()`; готовность байтов сама по себе не доказывает их тип.

Read из Input сохраняет lease, которую отслеживает `Transfer::Input`, без выделения новой
памяти для владения доступом. Поэтому `releaseAfter()` удерживает и данные, и учёт читателя
до completion потребителя. После close `idle()` ждёт физическое завершение передачи и
всех выданных чтений, включая переданные в `releaseAfter()`. Close не закрывает общий домен
или его транспорт. Вызовы и уничтожение Input идут в контексте домена; источник и домен
живут до close + idle. Уже полученный Read сохраняет свои данные независимо от последующих
публикаций; напрямую записывать в реплику нельзя.

## Таблица в домене потребителя

Читатель берёт одно поле одной части и получает его последнюю версию в своём домене. Таблица
растёт — раскладка меняется, а номера колонок нет: где они лежат в каждой версии, `FieldInput`
находит по ключу раскладки в реестре схем поля.

```cpp
#include <data/FieldInput.hpp>

Data::FieldInput particles{table, table.find("particles").value(), 0, gpu.memory()};
const auto x = particles.schema().find("x").value();   // номер колонки — один раз
if (auto version = particles.latest()) {
    const auto& lease = version->lease();               // буфер для привязки к шейдеру
    uint64_t at = version->offset(x);                   // байтовое смещение x в этой версии
    uint64_t rows = version->header();                  // где в буфере число строк
}
particles.close();
// Обслуживать домен до particles.idle().
```

## Ядро над версиями на GPU

`<datawgpu/Run.hpp>`: `Data::Wgpu::run(kernel, count, write, reads…)` записывает ядро
(`Wgpu::Kernel`) над версиями — входы на привязках 0…n−1, выход на n, — отправляет его,
держит входы до конца работы GPU и публикует выход, когда GPU закончит.

## Native GPU-массив

`Data::Wgpu::Array<T>` и `Data::Wgpu::ArrayInput<T>` — aliases общих Array/ArrayInput
с `Data::Wgpu::ArrayAccess<T>`. Выбор доступа статический: CPU-методы не получили
виртуальных вызовов или проверки backend на элемент. Схема и размер одинаковы для CPU/GPU.

```cpp
#include <datawgpu/ArrayInput.hpp>

Data::Wgpu::ArrayInput<Coordinate> input{coordinates, gpuDomain};
if (auto read = input.read()) {
    auto native = read->view();
    // native.buffer(): const Wgpu::Buffer&, native.size(): число Coordinate,
    // native.size_bytes(): логические байты, native.stride(): sizeof(Coordinate).
    // Передать buffer и раскладку в dispatch/draw, затем:
    read->releaseAfter(commandsDone);
}
```

GPU Read не имеет `values()`: получение view не делает readback, staging или CPU-зеркало.
View невладеющий; lease удерживается до completion использующих буфер команд. Шейдер
должен соответствовать native-раскладке POD и stride; адаптер не меняет формат элементов.
Логический размер не включает padding allocation: для 5 байт элементов буфер может иметь
8 байт, для пустого массива — 4. Размер и выравнивание native binding/copy выбираются
потребителем по требованиям GPU; padding не превращается в дополнительные элементы.

Для данных, которыми владеет GPU, создаётся `Data::Wgpu::Array<T>` с GPU-провайдером.
`write()->view()` даёт mutable buffer для команд записи; `publish(changes, produced)`
публикует версию с completion GPU-работы. До его завершения `read()` пуст. Read-only
реплика не становится писателем: вычисление читает вход и пишет allocation своего ресурса.
Локальный Input совместимого GPU-домена использует alias, без копирования или чтения на CPU.
Device живёт до завершения всех GPU-работ и освобождения внешних GPU leases.

`Read::snapshot()` возвращает ту же версию для следующего Transfer, сохраняя shared-владельца
входа. Так CPU→GPU→CPU сохраняет Stamp; возвращённый готовый lease открывается обычным
`Data::Array<T>::Read`. `Transfer::Cpu::Domain` сам по себе не является маршрутом readback:
для GPU→CPU используется `Transfer::Wgpu::Transport` с CPU-провайдером назначения.

## Проверки и замеры

```sh
xmake build -y Data.tests Data.bench
xmake run Data.tests
lbm run Data ArrayAccess --save -m "CPU array view and lease access"
# Дополнительно включить GPU-сценарии (сама цель Data остаётся CPU-only):
xmake f -y --data_gpu=y --transfer_gpu=y
xmake build -y Data.tests Data.bench
lbm run Data ArrayGpu --save -m "Typed CPU-GPU-CPU and native access"
```

`ArrayAccess/Traverse`: одинаковая сумма координат через span, локальный view и Read массива.
`Acquire`: отдельно прямой span, локальный view, cached-доступ Read массива, отображение
существующего lease и получение нового типизированного Read из снимка или ArrayInput.
`Traverse/input` обходит уже полученный Read из Input на тех же данных, что span/view/array.
`Publish`: заполнение/получение allocation — Prepare, публикация — Issue.
`PublishRaw` выполняет ту же работу через Source ресурса напрямую для сравнения стоимости типизированной записи.
Размеры включают пустой массив, одну запись и большие массивы. Тесты проверяют схему,
размер, выравнивание, старого читателя и reuse только после завершения consumer.
CPU-междоменные проверки включают задержку producer/копирования/доставки, старого читателя,
заполненный пул назначения, отказ передачи и close с незавершённым копированием и потреблением.
GPU-проверки включают пустой и нечётный размер, хвост workgroup, GPU-вычисление,
сохранение Stamp при возврате на CPU, alias без передачи, старый native-view и pins до completion.
`ArrayGpu/RoundtripTyped` и `RoundtripRaw` используют одинаковые пулы и данные; фазы
Prepare/TransferIn/TransferOut и время полного вызова измеряются отдельно. Размер — число
координат по 12 байт. NativeRaw/NativeTyped и AcquireGpu измеряют доступ к готовому GPU-ресурсу
без передачи. При отсутствии GPU тесты пропускаются; GPU-бенчи требуют доступного устройства.
