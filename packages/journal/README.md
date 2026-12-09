# Journal

Инфраструктурный пакет журнала сообщений и уведомлений для LatticeLab. Подписывается на
`Lattice::Message`, накапливает события в кольцевом буфере со склейкой повторов, ведёт
счётчики непрочитанных ошибок/предупреждений, состояние всплывающих плашек и фильтры.

## Граница

Слой — инфраструктурные пакеты. Зависит только от **Lattice** (`Journal.core` и `Journal`).
Не зависит от `Wgui`, `Shell`, `CLI`, `Serialization`, `History` и симуляции. Остальные
модули публикуют сообщения напрямую в `Lattice::Message`, не зная о `Journal`.

Подключение в C++: `#include <journal/Journal.hpp>`, в xmake — `add_deps("Journal.core")`.

```cpp
struct Journal::Entry;                                     // запись журнала с count, unread, active
class Journal::JournalTable final : public Lattice::Table; // read-only таблица с readBinaryWindow
class Journal::Manager;                                    // подписчик Lattice::Message и буфер
```

## Устройство

```text
Journal   params:   limit, deduplicate, includeScopes,
                    logLevels, notifyLevels, systemLevels,
                    mutedSources, allowedSources
          readonly: totalCount, unreadCount, unreadWarnings, unreadErrors, activeCount
          actions:  markRead, dismiss(id), dismissAll, clear, active, recent(limit?), post(level, text, source?)
          table:    Lattice::exportTable (id, time, level, source, text, code, location, count, state)
```

### Потоки, дедупликация и фильтры

- `onMessage(...)` может вызываться с любого потока и только копирует событие в очередь
  под мьютексом; разбор, дедупликация и обновление счётчиков выполняются в `onMaintain()`.
- Маска подписки `Lattice::MessageSubscription` равна объединению `logLevels | notifyLevels | systemLevels`
  (и `MessageKindMask::All` при `includeScopes = true`, иначе `MessageKindMask::Event`): уровни,
  на которые не подписаны фильтры, даже не форматируются на стороне отправителя.
- `logLevels`, `notifyLevels` и `systemLevels` задаются ступенчатыми `choices`:
  `none`, `exception`, `errors` (`error` + `exception`), `problems` (`warning` + `error` + `exception`),
  `info` (всё кроме `trace`), `all`.
- `mutedSources` и `allowedSources` принимают список тегов через запятую/пробел (поддерживается
  префиксная маска вида `Wgui*` без учёта регистра).
- При `deduplicate = true` подряд идущие совпадения `(level, source, text, code)` увеличивают
  `count`, обновляют время и снова помечают запись как `unread` (и `active`, если уровень входит
  в `notifyLevels`).

```sh
xmake build -y Journal Journal.tests && xmake run Journal.tests -w .
```
