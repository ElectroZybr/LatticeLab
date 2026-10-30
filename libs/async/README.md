# Async

Завершение асинхронной работы и её ленивый прогресс: обычный C++ без runtime, ниже Tasks и
Transfer. Подключение: `#include <async/Completion.hpp>`, в xmake — `add_deps("Async")`.

| Заголовок | Что внутри |
| --- | --- |
| `Completion.hpp` | `CompletionSource` / `Completion` (Pending/Ready/Failed), `Subscription` на уведомление, `retain` — удержание ресурса до конца работы |
| `Result.hpp` | `Result<T>` — Completion со значением (`get` отдаёт значение или пробрасывает ошибку), `ResultSource<T>::run` разрешает его результатом или исключением работы |
| `Observer.hpp` | Наблюдатель с callback для подписок владельцев событий (Source, Replica, Link) |
| `Progress.hpp` | `Progress` (фаза, сделано, объём — 0, если неизвестен, единица) и `ProgressAPI::progress()` — ответ строится по запросу из состояния работы, без своих счётчиков; `ProgressInterest`/`ProgressWatch` — флаг наблюдения: пока жив хоть один watch, исполнитель вправе дробить работу, без него платит одно atomic-чтение |

Семантика Completion — в [Transfer](../transfer/README.md); Transfer использует эти
типы под своими именами (`Transfer::Completion`).
