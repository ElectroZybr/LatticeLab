# Async

Завершение асинхронной работы и её ленивый прогресс: обычный C++ без runtime, ниже Tasks и
Transfer. Подключение: `#include <async/Completion.hpp>`, в xmake — `add_deps("Async")`.

| Заголовок | Что внутри |
| --- | --- |
| `Completion.hpp` | `CompletionSource` / `Completion` (Pending/Ready/Failed), `Subscription` на уведомление, `retain` — удержание ресурса до конца работы |
| `Observer.hpp` | Наблюдатель с callback для подписок владельцев событий (Source, Replica, Link) |
| `Progress.hpp` | `Progress` (фаза, сделано, объём — 0, если неизвестен, единица) и `ProgressAPI::progress()` — ответ строится по запросу из состояния работы, без своих счётчиков |

Семантика Completion — в [Transfer](../transfer/README.md); Transfer использует эти
типы под своими именами (`Transfer::Completion`).
