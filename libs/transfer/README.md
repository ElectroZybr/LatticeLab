# Transfer

Базовый слой согласованных версий данных. `Transfer` использует заголовочный
`Lattice::Exception`, `Transfer.cpu` добавляет host-память. Runtime Lattice, пакеты,
WGPU и фоновые потоки не подключаются. Проект расширения —
[DataTransfer](../../docs/ru/articles/DataTransfer.md),
[план](../../docs/ru/plans/DataTransfer.md).
Публичная граница описана в [контрактах внешних адаптеров](../../docs/ru/articles/DataTransferAdapters.md),
одинаково используемых напрямую и через compose.cpp пакета Lattice.

## Что работает

- `DatasetId`, `DomainId`, `Stamp` и `Layout`: версии `(epoch, revision)`, новая эпоха при
  изменении размера, alignment или schema. Идентичности назначает владелец; они ненулевые
  и не переиспользуются другим источником/после перезапуска.
- `RangeSet`: проверка границ без переполнения, сортировка и объединение соседних областей.
- `WriteLease` → `Source::publish` → `Snapshot` → `ReadLease`: передача владения allocation,
  неизменяемые опубликованные байты и удержание старых читателей.
- Ограниченный числом публикаций журнал `Source`; `changesSince(base, target)` объединяет
  dirty ranges, а при недоступной цепочке, чужой базе или смене эпохи возвращает full.
- `CompletionSource` / `Completion`: Pending/Ready/Failed, уведомления без polling,
  отменяемые подписки и закрепление storage до завершения производителя/потребителя.
- `Replica`: alias снимка в том же домене и атомарная публикация только готовой версии;
  поздний старый результат не откатывает реплику. Отказ сохраняет предыдущий результат.

Публичные контракты адаптеров находятся в самой цели `Transfer`:

| Заголовок | Содержимое |
| --- | --- |
| `<transfer/Storage.hpp>` | StorageAPI, StorageProviderAPI, backend-defined StorageRequirementsAPI |
| `<transfer/Snapshot.hpp>` | Snapshot/ReadLease и Candidate с сохранением исходного Stamp |
| `<transfer/TransferJob.hpp>` | Проверенная move-only задача full/delta с pin источника и базы |
| `<transfer/Operation.hpp>` | Operation и backend-owned OperationSource, результат/completion/статистика/advisory cancel |
| `<transfer/Transport.hpp>` | TransferIntent/TransportSupport, TransportAPI::inspect/start/close/drain |
| `<transfer/Executor.hpp>` | ExecutorAPI::post и необязательный ProgressAPI::progress |

Types, Completion, Source и Replica также имеют отдельные публичные заголовки;
`<transfer/Transfer.hpp>` подключает весь API. `Transfer.cpu` реализует StorageProviderAPI
классом `Cpu::Provider`; неизвестные native requirements отклоняются.

Candidate создаётся из целевого Snapshot и WriteLease назначения. `std::move(candidate).seal()`
возвращает снимок с исходными Stamp/Layout и доменом нового storage. Это размещение той же
версии, а не публикация новой revision. После seal mutable-доступ закрыт.

Transport inspect — предварительная проверка; start обязан проверить фактические ресурсы.
Native capabilities расширяются типизированными контрактами адаптера, без перечисления
всех будущих устройств в базовом enum. Первая OperationSource проверяет host-готовность
producer/base перед успешным завершением; native queue dependency пока не реализована.

Backend держит OperationSource до фактического окончания native-работы. Его job удерживает
source, base и destination независимо от пользовательских Operation. requestCancel только
ставит флаг; backend подтверждает остановку вызовом fail либо завершает уже начатую работу.
После успеха Operation::result возвращает точную версию. Потеря публичного Operation не
отменяет работу. Разрушение OperationSource до quiescence является ошибкой backend,
аналогично преждевременному разрушению CompletionSource.

Проверочный сторонний адаптер — `tests/ExternalAdapter.cpp`, отдельная единица трансляции:
только публичные заголовки, собственные storage/provider/transport, без CPU backend и
friend-доступа. Проверяются full/delta, подготовка базы, перестановки завершений, producer
pending, отмена, close/drain и удержание памяти при потере публичного Operation.

Это основа, а не готовая система доставки между устройствами. `Link`, exact/followLatest,
события публикации Source, производственные copy/full/delta-исполнители, общий
лимит памяти, backpressure, адаптер Tasks::Queue и общий close/drain Link ещё впереди.
Сейчас `changesSince` планирует
диапазоны; сам не копирует байты. `Replica::publish` не делает перенос между доменами.

## CPU-пример

```cpp
#include <transfer/Transfer.hpp>
#include <transfercpu/Storage.hpp>
#include <algorithm>

const Transfer::DatasetId dataset{1, 42};
const Transfer::DomainId host{1};
Transfer::Source source{dataset, 64};
Transfer::Replica replica{dataset, host};

auto write = Transfer::Cpu::allocate(host, {1024, 64, 1});
std::ranges::fill(Transfer::Cpu::map(write), std::byte{7});
auto snapshot = source.publish(std::move(write)); // Completion по умолчанию Ready
replica.publish(snapshot);                       // alias; без копии payload

auto read = replica.tryRead();
auto bytes = Transfer::Cpu::map(*read);           // const span; живёт не дольше read
```

Следующая запись получает отдельный `WriteLease`. Чтобы объявить patch, передай
`Changes::since(previous.stamp(), ranges)`; base обязан быть последней успешно готовой
публикацией с той же раскладкой. Candidate всегда содержит **весь** результат: производитель
сам сохраняет неизменённые байты. Библиотека доверяет dirty ranges и не сканирует память.
Полученный mutable span и любые сырые ссылки на запись нельзя использовать после publish.

`Source::latest()` может вернуть снимок с Pending/Failed producer. `Snapshot::read()`
не ждёт: для Pending бросает исключение, для Failed перебрасывает причину отказа.
Метаданные снимка доступны до готовности. Full-публикация может обогнать Pending-версию;
delta от неё в этом срезе запрещена.

## Асинхронное владение и callbacks

Производитель передаёт `producer.completion()` в `publish`. Опубликованный allocation
удерживается событием до завершения, даже если Source и все Snapshot уже уничтожены.
После отправки чтения `read.releaseAfter(consumed)` передаёт pin событию потребителя;
сам lease становится пустым. Завершённый consumer освобождает pin сразу. Успех и отказ
события означают, что работа больше не обращается к памяти.

`CompletionSource` должен жить **до фактического окончания** работы backend. Его деструктор
помечает незавершённое событие ошибкой и освобождает pins; это не отмена выполняющейся GPU
или сетевой операции. Адаптер обязан держать источник завершения до quiescence устройства.
Ни один деструктор здесь не ждёт устройство.

`subscribe(callback)` вызывает callback один раз на завершающем потоке либо синхронно
на вызывающем, если событие уже завершено. Callback проверяет статус и причину через
Completion; пользовательский код исполняется вне блокировок. Токен `Subscription` нужно
сохранять: его уничтожение или `reset()` отменяет ещё не захваченный callback. Уже
исполняющийся callback не останавливается; получатель защищает собственное время жизни,
например `weak_ptr`. Перемещение токена переносит подписку.

Исключение callback сохраняется в `Completion::observerError()` и не препятствует другим
уведомлениям; оно не меняет результат завершённой операции. Для доставки в поток владельца
адаптер может вызвать существующий `Tasks::Queue::post`; своей очереди у Transfer нет.
Остановка сервиса и ожидание исполняющихся callbacks относятся к будущему Link/адаптеру.

Публикации Source сериализует его владелец. Метаданные Source/Replica и Completion защищены
для конкурентных читателей. Shared ownership используется только для закреплённых ресурсов
и состояний операций; объекты дерева Lattice этим механизмом не создаются и не удерживаются.

## Проверка

```sh
xmake build -y Transfer.tests Transfer.bench
xmake run -y Transfer.tests
xmake run -y Transfer.bench --tsv /tmp/transfer-core.tsv
```

Тесты проверяют цепочки/потерю журнала, эпохи, границы и пустой payload, старых читателей,
готовность/отказ/заброшенное завершение, callbacks до/после завершения, отмену, reentrancy,
гонку регистрации, несколько читателей, pins и позднюю старую публикацию.

Бенчи `TransferCore/NormalizeRanges` и `TransferCore/AliasRead`: от 1 000 до 1 000 000
областей или байтов соответственно, фазы Execute/Issue. Второй измеряет получение lease
и отображение существующего allocation; скорость копирования он не измеряет.
