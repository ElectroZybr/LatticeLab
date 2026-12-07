# Telemetry

Инфраструктурный пакет наблюдения за параметрами, статусами узлов и шагами конвейеров.
Источники данных ничего не знают о телеметрии; история рядов живёт в дереве Lattice вне UI.

## Граница

Слой — инфраструктурные пакеты. Зависит только от **Lattice** (`Telemetry.core` и `Telemetry`).
Не зависит от `ClassicMD`, `Graphics`, `Nodes`, `Wgui`, `CLI` и `StdIo`. Нативные единицы параметров объявляет через интернированные `.unit("...")` ядра, а по договорённости при наличии `/Units` выводит производную (`rate`) через действие `divide`.

Подключение: `#include <telemetry/TimeSeries.hpp>`, `#include <telemetry/StepQueue.hpp>`,
`#include <telemetry/Channel.hpp>`, в xmake — `add_deps("Telemetry.core")`.

Чего не делает: не рисует графики (это задача будущего адаптера `Telemetry-wgui`) и не переносит
многомерные сетки через `Lattice::Value` (для них предусмотрен отдельный путь поверх `Data`/`Transfer`).

```cpp
struct Telemetry::Sample { double x; double y; };                  // 1D-наблюдение на произвольной шкале X
struct Telemetry::Stats { uint64_t count; double last, min, max, avg, rate; };
class Telemetry::TimeSeries;                                       // SoA кольцевой буфер: push, clear, setCapacity, at, stats, downsample
class Telemetry::TimeSeriesTable final : public Lattice::Table;    // таблица (x, y) с 8-байтно выровненным readBinaryWindow и правкой ячеек
class Telemetry::StepQueue;                                        // lock-free SPSC-очередь для снятия замеров из рабочего потока без блокировки host
class Telemetry::StepSampler final : public Lattice::PipelineAPI;  // стадия конвейера: пишет (x, y) в StepQueue в потоке сервиса
class Telemetry::SinkAPI;                                          // точка расширения потоковых приёмников (FileSink, удалённая пересылка)
class Telemetry::Channel;                                          // узел канала: periodic / on_change / step, экспорт, сводка, Lattice::Table
class Telemetry::Manager;                                          // корень ветки Telemetry: тикает дочерние Channel в onMaintain
```

## Устройство

```text
Telemetry                     Manager: onMaintain, param channels (ro), actions add(name, source, mode?), remove(name)
└── Channel:<имя>             source, x_source, x_scale, mode, period_ms, capacity, enabled; Lattice::Status
                              params: count, dropped, last, min, max, avg, rate
                              actions: clear, export(path), view/columns/rows (Lattice::Table)
                              └── SinkAPI:* (необязательные потоковые приёмники из configure)
```

- **Шкала X произвольна:** при заданном `x_source` ось X берётся из любого числового параметра
  (например, `sim_time`, `step` или другого параметра), иначе — `x_scale` (`"time"` в секундах от
  старта/сброса либо `"index"` — монотонный счётчик).
- **Реализация каталога:** `Telemetry::Series` (создаёт узел типа `Channel`).
- **Режимы семплирования:**
  - `periodic` — опрос `source` в `onMaintain` не чаще `period_ms`;
  - `on_change` — запись при изменении параметра (`observeParameters`) или статуса (`observeStatus`);
  - `step` — чтение из lock-free `StepQueue` (заполняемой `StepSampler` в потоке `PipelineAPI` без пропусков шагов и без блокировки host).
- **Адресация `source` / `x_source`:** путь к числовому параметру (`/Node/param`), компоненту
  вектора (`/Node/pos.x` … `.w`) или статусу узла (`status:/Node` / `status:/Node.latency` в мс,
  `status:/Node.state`). При удалении наблюдаемого узла канал сохраняет накопленный ряд и
  автоматически переподключается при возврате узла.

## Проверка

```sh
xmake build -y Telemetry Telemetry.tests && xmake run Telemetry.tests
```
