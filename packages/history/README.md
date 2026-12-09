# History

Инфраструктурный пакет журнала undo/redo для Lattice. Маршрутизирует изменения из `Lattice::Mutations`
в независимые строгие стеки по доменам (`History → Stack:*`) с явным курсором и read-only таблицей
`Lattice::Table` на каждом стеке.

## Граница

Слой — инфраструктурные пакеты. Зависит только от **Lattice** (`History.core` и `History`).
Не зависит от `Serialization`, `Wgui`, `Actions`, `CLI` и симуляции; остальные пакеты не
знают о `History` и используют только примитивы ядра (`Exports`, `Builder::move`,
`MutationsView`).

Подключение: `#include <history/History.hpp>`, `#include <history/Stack.hpp>`, в xmake —
`add_deps("History.core")`.

```cpp
struct History::Summary;                                 // строка журнала для CLI/инспекции
class History::StackTable final : public Lattice::Table; // read-only таблица стека с readBinaryWindow
class History::Stack;                                    // строгий стек домена с курсором и jump(cursor)
class History::Manager;                                  // координатор стеков и подписчик Lattice::Mutations
```

## Устройство

```text
History                History::Manager: limit, active (ro), undoCount/redoCount (активного стека), stacks;
                       actions: select(stack), add(name), remove(name), clear(stack?)
                       globalActions: undo(stack?), redo(stack?), history(stack?)
├── Stack:default      History::Stack (param, tree, table, default, пустая категория)
│                      params: limit, cursor, undoCount, redoCount
│                      actions: undo, redo, jump(cursor), clear; Lattice::exportTable (read-only)
├── Stack:layout       лениво создаваемый стек при мутации категории "layout"
└── Stack:scene        лениво создаваемый стек при мутации категории "scene"
```

### Маршрутизация и строгий стек

- Категории `"param"`, `"tree"`, `"table"`, `"default"` и пустая категория попадают в `Stack:default`,
  сохраняя единый причинный порядок зависимых правок (перенос узла, переключение слота, параметр, ячейка таблицы).
- Любая другая явная доменная категория (`"scene"`, `"layout"`, …) маршрутизируется в одноимённый
  стек `Stack:<категория>` (реализация каталога `History::UndoStack`, создаёт узел типа `Stack`).
  Доменные стеки независимы: отмена и новая запись в одном стеке не затрагивают остальные.
- `select(stack)` переключает активный стек (`active`, по умолчанию `"default"`): `undo`/`redo`/`history`
  без явного аргумента и `/History/undoCount`/`redoCount` работают с текущим активным стеком.
- Если в `onMutation` приходит новая доменная категория, запись сразу сохраняется в буфер
  соответствующего стека (доступный для `undo`/`redo`/`list` немедленно), а дочерний узел
  `Stack:<имя>` материализуется на ближайшем `maintain()`.
- Внутри каждого `History::Stack` поддерживается строгий курсор `0 <= cursor <= entries.size()`:
  `[0..cursor)` — `applied`, `[cursor..size)` — `undone`. Новая запись обрезает хвост после
  курсора (или склеивается с верхней записью при совпадающих `coalesceKey` и `category`).
- `jump(cursor)` последовательно откатывает или повторяет шаги до выбранной позиции без дыр и
  перескоков; при удалённом узле или отказе правил невалидная запись удаляется с предупреждением
  в лог (`History`).

### Таблица `StackTable`

Каждый узел `Stack:*` экспортирует read-only `Lattice::Table` (`columns`, `rows`, `view`, `readBinaryWindow`
со штампом):

| Колонка | Тип | Описание |
| --- | --- | --- |
| `id` | `int64_t` (`I64`) | Монотонный идентификатор записи |
| `state` | `std::string` (`Utf8`) | `"applied"` (`row < cursor`) или `"undone"` (`row >= cursor`) |
| `category` | `std::string` (`Utf8`) | Категория записи (`"param"`, `"tree"`, `"table"`, `"atoms"`, …) |
| `target` | `std::string` (`Utf8`) | Цель первого шага (путь узла/экспорта/ячейки) |
| `label` | `std::string` (`Utf8`) | Человекочитаемая метка действия или группы |
| `steps` | `int64_t` (`I64`) | Число объединённых шагов в записи |

```sh
xmake build -y History History.tests && xmake run History.tests -w .
```
