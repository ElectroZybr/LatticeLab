# Transfer

Базовый слой согласованных версий данных. `Transfer` использует заголовочный
`Lattice::Exception`, `Transfer.cpu` добавляет host-память. Runtime Lattice, пакеты,
WGPU и фоновые потоки не подключаются. Проект расширения —
[DataTransfer](../../docs/ru/articles/DataTransfer.md),
[план](../../docs/ru/plans/Data.md#передача-данных).
Публичная граница описана в [контрактах внешних адаптеров](../../docs/ru/articles/DataTransferAdapters.md),
одинаково используемых напрямую и через compose.cpp пакета Lattice.

## Пользовательский CPU-сценарий

```cpp
#include <transfer/Transfer.hpp>
#include <transfer-cpu/Storage.hpp>
#include <transfer-cpu/Transport.hpp>
#include <transfer/adapters/Tasks.hpp>
#include <algorithm>

Tasks::Queue queue;                         // очередь владельца; приложение её обслуживает
Transfer::Tasks::Executor executor{queue};
Transfer::Cpu::Provider host{{1}}, receiver{{2}};
Transfer::Cpu::Transport transport;
Transfer::Source positions{{1, 42}, host, {1024, 64, 1}, {.buffers = 2}};
Transfer::Link link{positions, receiver, transport, executor};

auto updates = link.followLatest([](Transfer::ReadLease ready) {
    auto bytes = Transfer::Cpu::map(ready);  // использовать, пока жив ready
    // Потребитель может сохранить ready или вызвать releaseAfter(completion).
});

if (auto write = positions.write()) {
    std::ranges::fill(Transfer::Cpu::map(*write), std::byte{7});
    write->publish();                       // дальше доставка выполняется Link
}

link.close();
// Дождаться link.drain() через событие, продолжая обслуживать очередь и backend.
// Затем закрыть transport и дождаться transport.drain().
```

Подключение: `add_deps("Transfer.cpu", "Transfer.tasks")`. Реализация `Transfer` не
зависит от Tasks; адаптер очереди — отдельная header-only цель. Очередь без обслуживающего
потока исполняет post синхронно, как обычно в Tasks. Отдельные runtime-пакеты не нужны.

Управляемый Source имеет фиксированный Layout и собственный BufferPool. write получает
готовый allocation, а не выделяет новый на каждом шаге. Заполняется полный результат;
содержимое повторно выданного буфера не обязано соответствовать предыдущей версии.
Managed Source принимает публикации только из своего пула. Низкоуровневый Source без
provider по-прежнему принимает внешний WriteLease.

Если write вернул пустой результат, `whenWritable()` возвращает Completion-подсказку:
сохранить подписку, после уведомления повторить попытку в очереди производителя. Событие
уже Ready, если память освободилась между попыткой и подпиской: уведомление не теряется.
Это не резервирование и не FIFO-очередь запросов; несколько желающих могут конкурировать.
Отмена подписки отменяет только уведомление. Нет периодического опроса и скрытого потока.

PoolLimits ограничивает число allocation и сумму StorageProviderAPI::allocationBytes,
включая свободные и закреплённые. Для CPU это payload, для WGPU — физический размер
с padding; служебные C++-объекты и накладные расходы драйвера не учитываются. Счётчики allocations/reuses
показывает poolStats. Пул назначения Link ограничен независимо от источника. Readback staging и ожидающий upload payload ограничиваются отдельно в WGPU-транспорте.
Это не универсальный лимит всей внутренней памяти драйвера.

Когда пул занят, Source снимает свой cached latest, сохраняя счётчик версий и журнал.
Существующие Snapshot и ReadLease остаются неизменными. В режиме одного буфера Link
также снимает cached alias/назначение: read временно пуст, пока память записывается.
Активный читатель или releaseAfter всё равно запрещает повторное использование.
При двух буферах готовый результат сохраняется, пока другой allocation готовится; если
оба заняты, доставка ждёт возврата старого читателя. Один буфер не обещает сохранение
предыдущего результата при ошибке новой записи в том же allocation.

Link держит максимум одну физическую передачу; ожидающие followLatest объединяются.
Наступившая новая публикация не отменяет начатую работу. После завершения берётся последняя
доступная версия. Регистрация followLatest доставляет и уже готовую текущую версию;
повторные пробуждения не повторяют уведомление для того же Stamp. reset отменяет будущие
уведомления, но не останавливает callback, который уже исполняется. Ошибки producer,
transport и пользовательских callbacks доступны через link.error(); ошибка отказа транспорта
содержит его причину (`TransportSupport::rejection`).

Общий транспорт с лимитом может быть временно занят. `TransportAPI::admission()` — Completion-
подсказка: Pending, пока ёмкость держит принятая работа, и разрешается, когда часть её
завершилась. Link ждёт её и не считает версию попытанной; отказ `start` при Pending admission —
временный. Отказ при Ready admission — окончательный для этой версии. WGPU-транспорт занят,
пока заняты лимит in-flight или бюджет staging. Его методы, включая serve(), вызываются из
одного контекста владельца устройства; вызов с другого потока, пока транспорт занят на первом,
отклоняется ошибкой, а не приводит к гонке. Обработку событий устройства вне `serve()`
транспорта эта проверка не видит.

CPU transport синхронно копирует готовые данные на контексте Link. Full копирует payload,
delta сначала копирует базу в приватное назначение, затем изменённые ranges. Цена подготовки
базы отражается в preparedBytes отдельно от copiedBytes; hostCopyNanoseconds — время копии на хосте между его памятью и staging (WGPU), остальное в передаче — шина и ожидание. При совместимом домене Link
предпочитает alias с нулём скопированных байтов. Большие CPU-копии не выносятся в worker.

close прекращает доставку, снимает подписки и запрашивает отмену текущей операции. drain
становится Ready после её физического завершения и освобождения ресурсов Link; внешние
читатели могут продолжать владеть своими leases. Link не закрывает общий transport.
Source/provider/transport/serial executor должны жить до drain. Native-устройство и
код внешнего адаптера должны жить до освобождения всех внешних leases, даже после drain. Деструктор Link не ждёт,
но незавершённая операция удерживает своё состояние до completion. При отказе post ошибка
явная, drain остаётся Pending: нужно восстановить обслуживание и повторить close.
Executor нельзя закрывать до drain всех использующих его связей.

`Link::request(snapshot)` — точный запрос: Request с собственным результатом именно этой
версии в домене Link. Более новый latest его не подменяет, а результат старее видимого не
становится latest; результат новее видимого становится и latest. Запрос версии, которая уже
есть в назначении (видимый latest или результат другого живого Request), завершается без
передачи, даже пока идёт другая передача. Несколько запросов одной версии получают один
результат одной передачи, в том числе если запрос, начавший её, отменён. База delta — самая
новая присутствующая в назначении версия той же эпохи не новее цели: последовательные точные
запросы идут дельтами друг от друга, даже когда latest ушёл вперёд. Request ждёт producer своей версии; отказ producer или transport
завершает только этот запрос и не попадает в `link.error()`. Очередь ограничена
`LinkOptions::requests` (вместе с передачей в полёте); сверх лимита Request сразу Failed —
backpressure, а не потеря. `cancel` прекращает доставку и снимает pin исходной версии;
начатая передача может завершиться и обновить latest. close завершает ожидающие запросы
отказом. Пока работа есть и у latest, и у точных запросов, они чередуются. Готовый Request
удерживает allocation пула назначения, пока жив: удерживаемые результаты дают backpressure
latest.

```cpp
auto step = link.request(snapshot);     // версия шага N
step.completion().subscribe([&] { write(step.read()); });
```

Проекция — кусок Dataset для читателя: диапазоны байт источника (колонки, строки колонки),
которые у читателя лежат подряд. `LinkOptions::projection` переносит только их: версия
проекции имеет Stamp источника и свою раскладку (`Projection::layout`). Изменения источника
доходят до читателя только там, где попадают в части; изменение вне частей даёт новую версию
без копирования байт. Журнал Replica — в координатах проекции, поэтому следующий Link в цепочке
идёт дельтами от неё. Alias у проекции нет. Соприкасающиеся части сливаются в одну; GPU-транспорт
требует частей, выровненных на 4 байта.

```cpp
Transfer::Link positions{state, gpu, transport, executor,
                         {.projection = Transfer::Projection{{{xOffset, xBytes}, {yOffset, yBytes}}}}};
```

Link складывает версии в Replica: свою (из провайдера назначения и `LinkOptions::destination`)
или переданную. `link.replica()` — источник следующего Link. Своя Replica закрывается вместе
с Link, и следующие за ней Link закрываются тоже; переданную закрывает её владелец.

```cpp
Transfer::Link upload{positions, staging, transport, executor};   // host → staging
Transfer::Link next{upload.replica(), gpu, gpuTransport, executor};  // staging → gpu
```

Поддерживаются фиксированный Layout, followLatest, точные запросы и full/delta. Не поддерживаются
FIFO-запись, импорт внешней памяти, изменение Layout с единым бюджетом
старых allocation и разделение одного большого storage на независимые чанки. Для
упакованного гало используется отдельный Source с ограниченными буферами.

## Состав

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
- `Replica`: размещение Dataset в домене — видимая версия, журнал доставленных изменений,
  подписки и пул буферов назначения (свой на каждый Layout). Атомарная публикация только
  готовой версии; поздний старый результат не откатывает реплику, отказ сохраняет предыдущий.
  Stamp источника сохраняется.
- `Versions`: версии одного Dataset в разных доменах. Версия живёт там, где её записали
  (`write(domain)` → `publish`), читатель другого домена получает именно её (`read(version,
  domain)` → `Delivery`); промежуточные версии никуда не едут. Методы `resident` / `find` /
  `place` кэшируют внешне скопированную версию в целевом домене без повторных передач, пока
  `Stamp` не изменился. Везёт `Link` только точных
  запросов (`LinkOptions::latest = false`) — транспорт домена читателя, а если он не умеет
  эту пару, то домена версии (GPU → CPU).
- `SourceAPI` — сторона чтения, за которой следует Link: `latest`, `changesSince`, `subscribe`,
  `isClosed`. Её реализуют Source и Replica, поэтому Link принимает Replica другого Link как
  источник: маршрут — цепочка Link, delta на каждом участке берётся из журнала предыдущей Replica.
- `Route`: такая цепочка одним объектом. `Route route{source, {{middle, transport}, {far, gpu}}, executor}`
  создаёт Link на каждый шаг; `read`/`followLatest` — версия в конце цепочки, `error` — отказ
  ближайшего к источнику звена, `hop(i)` — Link звена и его счётчики, `close`/`drain` — на все
  звенья сразу. Звенья идут последовательно: следующее начинает, когда версия готова целиком.

Публичные контракты адаптеров находятся в самой цели `Transfer`:

| Заголовок | Содержимое |
| --- | --- |
| `<transfer/Storage.hpp>` | StorageAPI, StorageProviderAPI, backend-defined StorageRequirementsAPI |
| `<transfer/Snapshot.hpp>` | Snapshot/ReadLease и Candidate с сохранением исходного Stamp |
| `<transfer/TransferJob.hpp>` | Проверенная move-only задача full/delta с pin источника и базы |
| `<transfer/Operation.hpp>` | Operation и backend-owned OperationSource, результат/completion/статистика/прогресс/advisory cancel |
| `<transfer/Transport.hpp>` | TransferIntent/TransportSupport, TransportAPI::inspect/start/admission/close/drain |
| `<transfer/Executor.hpp>` | ExecutorAPI::post и необязательный ProgressAPI::progress |

Completion, CompletionSource и Subscription живут в [Async](../async/README.md) и доступны здесь
под именами `Transfer::…`. Types, SourceAPI, Source и Replica также имеют отдельные публичные заголовки;
`<transfer/Transfer.hpp>` подключает весь API. `Transfer.cpu` реализует StorageProviderAPI
классом `Cpu::Provider`; неизвестные native requirements отклоняются.

Candidate создаётся из целевого Snapshot и WriteLease назначения. `std::move(candidate).seal()`
возвращает снимок с исходными Stamp/Layout и доменом нового storage. Это размещение той же
версии, а не публикация новой revision. После seal mutable-доступ закрыт.

Transport inspect — предварительная проверка; start обязан проверить фактические ресурсы.
Native capabilities расширяются типизированными контрактами адаптера, без перечисления
всех будущих устройств в базовом enum. Первая OperationSource проверяет host-готовность
producer/base перед успешным завершением; native queue dependency не поддерживается.

Backend держит OperationSource до фактического окончания native-работы. Его job удерживает
source, base и destination независимо от пользовательских Operation. requestCancel только
ставит флаг; backend подтверждает остановку вызовом fail либо завершает уже начатую работу.
После успеха Operation::result возвращает точную версию. Потеря публичного Operation не
отменяет работу. Разрушение OperationSource до quiescence является ошибкой backend,
аналогично преждевременному разрушению CompletionSource.

Прогресс: `TransferJob` несёт `Async::ProgressInterest` того, кто запросил передачу (интерес
заводится до `start`, потому что синхронный backend заканчивает копию внутри него). Backend
читает `interest().watched()` один раз на задание. Без наблюдателя копия идёт целиком, с ним —
кусками, и после каждого куска backend сообщает `OperationSource::advance`. `Operation::progress`
отвечает в байтах диапазонов задания с любого потока; `Operation::job()` отдаёт передачу как
общую работу `Async::Job`. CPU-транспорт режет копию на куски по 64 МиБ:
куски меньше порога non-temporal stores в glibc (~¾ L3) идут через кэш и стоят около 50%
(бенч `TransferProgress`). Для CPU фича сомнительна — копия обычно короче кадра.

Проверочный сторонний адаптер — `tests/ExternalAdapter.cpp`, отдельная единица трансляции:
только публичные заголовки, собственные storage/provider/transport, без CPU backend и
friend-доступа. Проверяются full/delta, подготовка базы, перестановки завершений, producer
pending, отмена, close/drain и удержание памяти при потере публичного Operation.

Это рабочий локальный CPU-путь и расширяемые контракты. Асинхронное выполнение и
WGPU требуют отдельного backend; пакеты Lattice будут подключать те же классы через
compose.cpp.

## CPU-пример

```cpp
#include <transfer/Transfer.hpp>
#include <transfer-cpu/Storage.hpp>
#include <algorithm>

const Transfer::DatasetId dataset{1, 42};
const Transfer::DomainId host{1};
Transfer::Source source{dataset, 64};
Transfer::Replica replica{dataset, host};

auto write = Transfer::Cpu::allocate(host, {1024, 64, 1});
std::ranges::fill(Transfer::Cpu::map(write), std::byte{7});
auto snapshot = source.publish(std::move(write)); // Completion по умолчанию Ready
replica.publish(snapshot);                       // alias; без копии payload

auto read = replica.read();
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
delta от неё запрещена.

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
xmake run Transfer.tests
xmake run -y Transfer.bench --tsv /tmp/transfer-core.tsv
```

Тесты проверяют цепочки/потерю журнала, эпохи, границы и пустой payload, старых читателей,
готовность/отказ/заброшенное завершение, callbacks до/после завершения, отмену, reentrancy,
гонку регистрации, несколько читателей, pins и позднюю старую публикацию.

Бенчи `TransferCore/NormalizeRanges` и `TransferCore/AliasRead`: от 1 000 до 1 000 000
областей или байтов соответственно, фазы Execute/Issue. Второй измеряет получение lease
и отображение существующего allocation; скорость копирования он не измеряет.

Дополнительные бенчи TransferFlow/PooledAlias и TransferFlow/PooledCopy измеряют полный
цикл с ограниченными переиспользуемыми CPU-буферами: Prepare, TransferIn, Complete.
Размеры — 1 000–1 000 000 байт; включены заполнение источника и служебная стоимость Link.


## WGPU: CPU↔GPU и GPU↔GPU

Цель `Transfer.wgpu` добавляет `<transfer-wgpu/Storage.hpp>` и
`<transfer-wgpu/Transport.hpp>`. Базовые Transfer/Transfer.cpu/Transfer.tasks не зависят
от неё. GPU-проверки и бенчмарки в общем наборе включаются отдельно:

```sh
xmake f -y --transfer_gpu=y
xmake build -y Transfer.tests Transfer.bench Wgpu.tests
xmake run Transfer.tests
xmake run Wgpu.tests
xmake run Transfer.bench --filter 'TransferGpu/*' --tsv /tmp/transfer-gpu.tsv
```

Без `--transfer_gpu=y` Transfer.tests остаётся CPU-набором. GPU-сценарии пропускаются,
если нет доступного адаптера. Для возврата к CPU-набору: `xmake f -y --transfer_gpu=n`.

Настройка такая же, как для CPU; меняются provider и транспорт:

```cpp
#include <transfer-wgpu/Storage.hpp>
#include <transfer-wgpu/Transport.hpp>

Transfer::Cpu::Provider cpu{{1}};
Transfer::Wgpu::Provider gpu{{2}, device};
Transfer::Wgpu::Transport transport{device,
    {.inFlight = 2, .stagingBytes = 64ull << 20, .chunkBytes = 4ull << 20}};
Transfer::Source positions{{1, 42}, cpu, {1024, 64, 1}, {.buffers = 2}};
Transfer::Link upload{positions, gpu, transport, executor};

// В цикле/сервисе владельца Device, без wait и без собственного worker:
transport.serve();
// После получения ReadLease: Transfer::Wgpu::buffer(read) — native GPU buffer.
```

`serve()` обрабатывает события устройства, а не сравнивает таблицы источников. Его
обслуживание надо продолжать до drain. Всё исполнение одного транспорта — в контексте
владельца Device; очередь Link при использовании того же транспорта также должна
исполнять start в этом контексте. Несколько транспортов одного Device могут обслуживаться
через `device.serve()`, если нет отложенной регистрации после ошибки выделения памяти.

Поддержаны full/delta CPU→GPU, GPU→CPU, GPU→GPU на одном Device и alias совместимого
GPU storage. Native requirements расширяют usage при allocation; import внешнего GPU
allocation и native queue dependency между независимыми producer не поддерживаются.
`inspect` принимает направления без дополнительных requirements; фактический
Device/usage ресурсов повторно проверяются в start. Между разными Device явный отказ.

GPU storage содержит logical Layout и физический размер с округлением до 4 байт (минимум 4).
Диапазоны расширяются до слов и объединяются; нельзя читать CPU payload за концом: хвост
upload дополняется нулями. D2H упаковывает только расширенные диапазоны в readback, затем
накладывает их на приватное CPU-назначение после mapping. Для delta сначала сохраняется база.
CPU→GPU delta использует отдельную отправку копии GPU-базы перед queue writes patches;
ожидания на CPU между ними нет. При alias не требуются CopySource/CopyDestination, если
доступы потребителя уже совместимы.

Копия между хостом и GPU идёт кусками по chunkBytes (0 — целиком), и шина работает, пока хост копирует соседний кусок. Чтение держит до 4 кусков staging сразу. Кусок стоит ~15 мкс на хосте.

Лимит inFlight ограничивает принятую работу. stagingBytes учитывает все удерживаемые
readback allocations (включая idle) плюс округлённый payload ожидающих queue uploads.
Readback переиспользуется; старые idle allocation удаляются при смене размера или нехватке
бюджета. Нет дополнительного полного upload GPU-buffer, однако native writeBuffer может
иметь внутренние расходы staging сверх размера payload. stats показывает inFlight,
stagingBytes/stagingBuffers, allocations/reuses. Превышение лимита — отказ до принятия;
автоматическая очередь повторного admission при общем транспорте не предоставляется.

Producer GPU публикует WriteLease с Completion отправки. Consumer GPU вызывает
releaseAfter с completion своих команд. `Device::onSubmittedWorkDone` можно связать с
CompletionSource; источник завершения и все native ресурсы живут до фактического окончания.
Отмена операции не освобождает pins до native callback. close запрещает новые работы;
drain разрешается после окончания принятых. Уничтожение Transport не ждёт: callback
сохраняет состояние уже принятой работы; Device и код backend обязаны жить до drain.

Бенч TransferGpu/CpuGpuCpu измеряет host end-to-end цикл с Prepare/TransferIn/TransferOut,
включая submit, progress и mapping, на 1 000–1 000 000 байт. Это wall time переноса,
не GPU timestamps и не сравнение с прямым доступом на дискретном/интегрированном GPU.

## Публикация массива

Владелец данных записывает массив через обычный Source с управляемым пулом. Публикация
явная: библиотека не наблюдает за контейнером и не сравнивает его содержимое на кадре.

```cpp
#include <transfer-cpu/Storage.hpp>
#include <array>
#include <cstring>

std::array<std::array<float, 4>, 2> colors{{{1, 0, 0, 0.5f}, {0, 1, 0, 0.4f}}};
Transfer::Cpu::Provider host{{1}};
Transfer::Source palette{{1, 7}, host, {sizeof(colors), alignof(decltype(colors)), 1}};
if (auto write = palette.write()) {
    std::memcpy(Transfer::Cpu::map(*write).data(), colors.data(), sizeof(colors));
    write->publish();
} else {
    // Сохранить изменение и повторить после palette.whenWritable().
}
```

`write()` учитывает pins старых читателей и лимит пула; публикации сериализует владелец.
Управляемый источник имеет фиксированный Layout. Link принимает новую раскладку источника:
закрывает пул назначения прежней раскладки (её allocation освобождаются, когда читатели их
отпустят) и создаёт новый; лимиты действуют на каждую раскладку отдельно.

## Домен и вход

`DomainAPI` — домен глазами потребителя: провайдер памяти, транспорт внутрь домена,
контекст доставки и `serve()` — обслуживание. `Transfer::Cpu::Domain` и `Transfer::Wgpu::Domain` —
готовые домены host-памяти и памяти GPU; в приложении их держит пакет Nodes.

`Input` — последняя версия Dataset в домене потребителя, откуда бы ни шёл Source: Link
followLatest и последняя готовая lease. Он не знает, где источник и как читать байты:
это решают домен (куда), маршрут (откуда) и функция доступа бэкенда (`Cpu::map`,
`Wgpu::buffer`).

```cpp
Transfer::Input positions{source, gpuDomain};
if (auto lease = positions.latest()) draw(Transfer::Wgpu::buffer(*lease));
positions.close();
// Обслуживать до positions.idle(): Link опустошён и выданные lease отпущены.
```

`Input::read()` выдаёт перемещаемый `ReadLease` той же готовой версии вместо shared pointer.
Нового выделения памяти нет: lease сохраняет shared-владельца чтения Input через aliasing
shared pointer. Поэтому `releaseAfter(done)` удерживает также учёт читателя в `idle()` до
физического завершения потребителя. До первой доставки и после close результат пуст.
Этот путь использует типизированный `Data::ArrayInput<T>`; локальный Source от него не зависит.
`ReadLease::snapshot()` возвращает исходную неизменяемую версию для следующего переноса,
сохраняя также shared-владельца Input: получение Snapshot не обходит ожидание `idle()`.

`idle()` сам вызывает `serve()` домена: при закрытии приложения уходящие узлы больше не
обслуживаются в maintain. Потребители — `Spheres` и `Walls` в Graphics.

`Source::dataset()` возвращает неизменную логическую идентичность без получения latest.
[Parallel](../parallel/README.md) использует её для проверки декларации выхода операции;
Region и режимы вычислительного доступа остаются вне Transfer. Существующие Replica,
Snapshot, версии, пулы и leases используются напрямую.

## Между нодами

`Transfer.fabric` (`add_deps("Transfer.fabric")`, зависит от Fabric): тот же Link, другой транспорт. CPU-память с обеих сторон; GPU другой ноды — цепочка Link.

```cpp
#include <transfer/adapters/Fabric.hpp>

// нода-владелец
Transfer::Fabric::Publisher publisher{positions, peer, channel};
// нода-потребитель
Transfer::Fabric::Receiver receiver{dataset, remoteDomain, peer, channel};
Transfer::Link link{receiver.source(), hostProvider, receiver.transport(), executor};

// В цикле владельца соединения, после Endpoint::serve:
publisher.serve();
receiver.serve();
```

Владелец объявляет каждую новую версию, потребитель запрашивает нужные диапазоны и принимает байты сразу в буфер назначения, поэтому получает не больше, чем готов взять, а `followLatest` схлопывает лишние версии. Версия, которую владелец уже не держит (`kept` последних), завершает запрос ошибкой, следующая идёт как обычно. Обрыв соединения завершает передачи ошибкой. Версии `receiver.source()` нумеруются на стороне потребителя: `Stamp` не совпадает со `Stamp` владельца. Один `channel` — один набор данных на соединении.

