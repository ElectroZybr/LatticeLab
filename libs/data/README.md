# Data: базовые структуры данных

Целевая граница библиотеки — базовые примитивы Array, Tensor, Table, CSR, Graph и другие
структуры без предметной семантики. Graph здесь пока не реализован. Предметные
представления (например, Mesh) принадлежат библиотекам своих доменов поверх Data/Transfer.
Меш реализован в [Geometry](../geometry/README.md).

Библиотека типизированных данных (`libs/`, цель `Data`) поверх Transfer. Реализация
заголовочная, цель подключает `Transfer.cpu`; runtime Lattice и GPU не требуются.
Все владеющие контейнеры доменно-независимы и работают поверх `Transfer::Versions` —
память (CPU или GPU) выбирается при `write(domain)`. Единственная точка CPU-доступа к
lease — `<data/Cpu.hpp>`, единственная точка GPU-доступа — `<datawgpu/Wgpu.hpp>` (цель `Data.wgpu`).

Типы данных разложены по симметричным ролям, каждая роль — свой файл:

| Роль | Что это | Массив | Таблица | Тензор |
|---|---|---|---|---|
| Схема | чистая математика раскладки, без `Transfer` storage | `ArrayView.hpp` | `Schema.hpp` | `TensorView.hpp` |
| View | доступ к одной версии в памяти, ничем не владеет | `ArrayView.hpp` | `FieldView.hpp` | `TensorView.hpp` |
| Владелец | доменно-независимые версии (`Transfer::Versions`) | `Array.hpp` | `Table.hpp` | `Tensor.hpp` |
| Input | последняя версия чужих данных (`Transfer::Input`) | `Input.hpp` | `Input.hpp` | — |
| Публикация | группа `Transfer::Gate` для согласованного среза | — | `Publication.hpp` | — |
| Доступ CPU | открытие `ReadLease`/`WriteLease` в CPU-view и `grow` | `Cpu.hpp` | `Cpu.hpp` | `Cpu.hpp` |
| Доступ GPU | открытие `ReadLease`/`WriteLease` в GPU-view и `binding` | `datawgpu/Wgpu.hpp` | `datawgpu/Wgpu.hpp` | — |

| Класс / заголовок | Назначение |
|---|---|
| `Schema.hpp` | `TypeDesc`, `typeDesc<T>()`, `columnName<Tag>()`, `ColumnSchema`, `FieldSchema`, `Schemas`, `Field<Tag>` (включая `rowBytes()` и `rowOffset<At>()`) |
| `ArrayView<T>` | Невладеющий типизированный CPU-доступ (`std::span<T>`), проверка схемы/границ/выравнивания один раз в `fromBytes()`, `layout(count)` |
| `TensorView<T, Rank>` | Невладеющий N-мерный CPU-вид: форма и шаги в элементах, row-major, `slice()`, `values()`, `layout(shape)` |
| `FieldView<Tag, Byte>`, `ColumnsView<Byte>` | Колонки поля одной версии по тегам или по номеру и типу, `carry<Tag>()` |
| `CSR<T, Offset>` | Сжатые строки переменной длины поверх `std::vector`: `assign(lengths)` строит смещения префиксной суммой |
| `Array<T>` | Доменно-независимый владеющий массив поверх `Transfer::Versions`: `write(domain)`, `publish()`, `read()`, `read(version, domain)`, `relayout(count)` |
| `Tensor<T, Rank>` | Тонкая обёртка фиксированной формы поверх `Array<T>`: `shape()`, `relayout(shape)` |
| `Table` | Многочастная таблица полей поверх `Transfer::Versions`: `add<Tag>()`, `add(name, columns)`, `field(...)`, `relayout(capacity)` (без CPU-копирования внутри) |
| `Publication` | Группа `Transfer::Gate` по `(field, part)` для согласованной публикации без копирования и без привязки к домену |
| `ArrayInput<T>`, `FieldInput` (`Input.hpp`) | Чтение последней доставленной версии в домене читателя через `Transfer::Input`; единый метод `read()` |
| `Data::Cpu::*` (`Cpu.hpp`) | Открытие `ReadLease`/`WriteLease` в `ArrayView`, `TensorView`, `FieldView`, `ColumnsView`; `Cpu::latest()` и `Cpu::grow(table, capacity, domain)` |
| `Data::Wgpu::*` (`datawgpu/`) | `ArrayView<T>`, `FieldView<Tag>` (любые типы колонок: `byteOffset<Col>()`, `offset<Col>()`, `dataBytes()`, `headerOffset()`), `Wgpu::read/write/binding`, `Wgpu::run` |

Библиотека `Data` не зависит от `Lattice::Table`, `TableAPI`, `Value`, типов рендера (`Color`, `ColumnType`) и `PublishedSource`.

## Массив на CPU и GPU

Один класс `Data::Array<T>` работает в любом домене — память выбирается в `write(domain)`:

```cpp
#include <array>
#include <data/Array.hpp>
#include <data/Cpu.hpp>
#include <data/Input.hpp>
#include <transfercpu/Domain.hpp>

using Coordinate = std::array<float, 3>;
Transfer::Cpu::Domain host{{1}, executor};
Data::Array<Coordinate> coordinates{1024};

if (auto lease = coordinates.write(host)) {
    for (auto& p : Data::Cpu::write<Coordinate>(*lease).values()) p = {1, 2, 3};
    coordinates.publish(std::move(*lease));
}
if (auto lease = coordinates.read()) {
    auto values = Data::Cpu::read<Coordinate>(*lease).values(); // span<const Coordinate>
}
coordinates.relayout(2048); // новые версии получат новую длину
```

Тот же `coordinates` читается и пишется на GPU через `<datawgpu/Wgpu.hpp>`:

```cpp
#include <datawgpu/Wgpu.hpp>

Data::ArrayInput<Coordinate> input{coordinates, gpuDomain};
if (auto lease = input.read()) {
    auto native = Data::Wgpu::read<Coordinate>(*lease);
    // native.buffer(), native.size(), native.size_bytes(), native.stride()
    lease->releaseAfter(commandsDone);
}
```

## Таблица и согласованная публикация

```cpp
#include <data/Cpu.hpp>
#include <data/Input.hpp>
#include <data/Publication.hpp>
#include <data/Table.hpp>

Data::Table table{{.parts = 2, .capacity = 128}};
const auto pos = table.add<Pos>();
Data::Publication published{table, {pos}};
Data::FieldInput input{published, pos, 0, gpuDomain};

table.setRows(0, 10);
if (auto lease = table.field<Pos>(0).write(host)) {
    auto view = Data::Cpu::write<Pos>(*lease, 10);
    view.column<Pos::X>()[0] = 1.0f;
    table.field<Pos>(0).publish(std::move(*lease));
}
published.publish();                 // фиксирует последние версии без копирования
if (auto v = input.read()) {         // схема доставленной версии, offset(col), header()
    // ...
}
Data::Cpu::grow(table, 256, host);   // перенос существующих строк в новую ёмкость на CPU
```

## Проверки и замеры

```sh
xmake build -y Data.tests Data.bench
xmake run Data.tests
# Включить GPU-сценарии (сама цель Data остаётся CPU-only):
xmake f -y --data_gpu=y --transfer_gpu=y
xmake build -y Data.tests Data.bench
xmake run Data.tests
```
