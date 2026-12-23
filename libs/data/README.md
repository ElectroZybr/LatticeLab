# Data: базовые структуры данных

Целевая граница библиотеки — базовые примитивы Array, Tensor, Table, CSR, Graph и другие
структуры без предметной семантики. Graph здесь пока не реализован. Предметные
представления (например, Mesh) принадлежат библиотекам своих доменов поверх Data/Transfer.
Меш реализован в [Geometry](../geometry/README.md).

Библиотека разделена на чистую модель (`Data`, `data/`) и зеркальные бэкенды (`Data.cpu`,
`data-cpu/` и `Data.wgpu`, `data-wgpu/`). Все цели заголовочные и не зависят от runtime Lattice;
`Data` зависит только от `Transfer`, `Data.cpu` — от `Transfer.cpu`, `Data.wgpu` — от `Transfer.wgpu`.
Владеющие контейнеры доменно-независимы и работают поверх `Transfer::Versions` —
память (CPU или GPU) выбирается при `write(domain)`. Точка CPU-доступа — `<data-cpu/Cpu.hpp>`,
точка GPU-доступа — `<data-wgpu/Wgpu.hpp>`.

Типы данных разложены по симметричным ролям, каждая роль — свой файл:

| Роль | Что это | Массив | Таблица | Буфер / Uniform | Сетка / Граф / Обмен |
|---|---|---|---|---|---|
| Схема | чистая математика раскладки, без `Transfer` storage | `data/Schema.hpp` (`ArraySchema`) | `data/Schema.hpp` | — | `data/Halo.hpp` (`FieldPacket`, `SlicePacket`) |
| Владелец | доменно-независимые версии (`Transfer::Versions`) | `data/Array.hpp` | `data/Table.hpp` | `data/Buffer.hpp`, `data/Uniform.hpp` | `data/Tensor.hpp`, `data/CSR.hpp`, `data/Exchange.hpp`, `data/SendLists.hpp` |
| Input | последняя версия чужих данных (`Transfer::Input`) | `data/Input.hpp` | `data/Input.hpp` | — | — |
| Публикация | группа `Transfer::Gate` для согласованного среза | — | `data/Publication.hpp` | — | — |
| Доступ CPU | `Data.cpu`: views, `ReadLease`/`WriteLease`, `sync`/`read`, `grow` | `data-cpu/Array.hpp`, `data-cpu/Cpu.hpp` | `data-cpu/Field.hpp`, `data-cpu/Cpu.hpp` | `data-cpu/Uniform.hpp` | `data-cpu/{Tensor,CSR,Halo}.hpp` |
| Доступ GPU | `Data.wgpu` (`Wgpu`): views, `ReadLease`/`WriteLease`, `binding` | `data-wgpu/Array.hpp`, `data-wgpu/Wgpu.hpp` | `data-wgpu/Field.hpp`, `data-wgpu/Wgpu.hpp` | `data-wgpu/Uniform.hpp` | `data-wgpu/{Tensor,CSR,Halo}.hpp` |

| Цель / каталог | Заголовки |
|---|---|
| `Data` (`data/`) | `Schema.hpp` (`PartMeta`, `ResourceRole`, `TypeDesc`, `FieldSchema`, `Field<Tag>`, `ArraySchema<T>`), `Buffer.hpp`, `Uniform.hpp`, `Array.hpp`, `Table.hpp`, `Tensor.hpp`, `CSR.hpp`, `Exchange.hpp`, `SendLists.hpp`, `Halo.hpp` (`FieldPacket`, `SlicePacket`), `Publication.hpp`, `Input.hpp` |
| `Data.cpu` (`data-cpu/`) | `Array.hpp` (`Array`), `Field.hpp` (`Columns`, `Field`, `carry`), `Tensor.hpp` (`Tensor`, `packSlice`, `unpackSlice`), `CSR.hpp` (`CSR`), `Halo.hpp` (`SendLists`, `writeSendLists`, `FieldPacket`, `gatherRows`, `appendRows`), `Uniform.hpp`, `Cpu.hpp`, `TableView.hpp` (read-only проекция многочастной `Data::Table` в `Lattice::Table` с ленивой доставкой не-CPU частей) |
| `Data.wgpu` (`data-wgpu/`) | `Array.hpp` (`Array`), `Field.hpp` (`Field`), `Tensor.hpp` (`Tensor`), `CSR.hpp` (`CSR`), `Halo.hpp` (`SendLists`, `FieldPacket`, `kGatherRowsShader`, `kAppendRowsShader`), `Uniform.hpp`, `Wgpu.hpp`, `shaders/{GatherRows,AppendRows}.wgsl` |

Библиотека `Data` не зависит от `Lattice::Table`, `TableAPI`, `Value`, типов рендера (`Color`, `ColumnType`) и `PublishedSource`.

## Массив на CPU и GPU

Один класс `Data::Array<T>` работает в любом домене — память выбирается в `write(domain)`:

```cpp
#include <array>
#include <data/Array.hpp>
#include <data/Input.hpp>
#include <data-cpu/Cpu.hpp>
#include <transfer-cpu/Domain.hpp>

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

Тот же `coordinates` читается и пишется на GPU через `<data-wgpu/Wgpu.hpp>`:

```cpp
#include <data-wgpu/Wgpu.hpp>

Data::ArrayInput<Coordinate> input{coordinates, gpuDomain};
if (auto lease = input.read()) {
    auto native = Data::Wgpu::read<Coordinate>(*lease);
    // native.buffer(), native.size(), native.size_bytes(), native.stride()
    lease->releaseAfter(commandsDone);
}
```

## Таблица и согласованная публикация

```cpp
#include <data/Input.hpp>
#include <data/Publication.hpp>
#include <data/Table.hpp>
#include <data-cpu/Cpu.hpp>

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
# Включить GPU-сценарии (сама цель Data остаётся без GPU):
xmake f -y --data_gpu=y --transfer_gpu=y
xmake build -y Data.tests Data.bench
xmake run Data.tests
```
