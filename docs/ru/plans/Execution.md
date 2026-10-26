# Данные и исполнение

Как данные живут на разных устройствах и машинах и где исполняются алгоритмы. Проекты:
[Transfer](../articles/DataTransfer.md), [внешние адаптеры](../articles/DataTransferAdapters.md),
[ресурсы и размещение](../articles/Placement.md), [несколько машин](../articles/Cluster.md).

## Передача данных

Библиотека `libs/transfer`: согласованные версии данных на асинхронных устройствах, явные
изменения, адаптеры хранения и транспорта. Первые потребители — палитры и частицы.

```cpp
Transfer::Source positions{{1, 42}, host, {1024, 64, 1}, {.buffers = 2}};
Transfer::Link link{positions, gpu, transport, executor};
auto updates = link.followLatest([](Transfer::ReadLease ready) { /* draw */ });
if (auto write = positions.tryWrite()) { fill(*write); write->publish(); }
```

- [ ] **Проектирование API** — сущности и границы библиотеки согласованы и записаны в статье.
  - [x] Описать черновик сущностей/API и границы базовой библиотеки, CPU/WGPU/сети/NUMA
  - [x] Описать версии, pins, зависимости готовности, атомарную публикацию реплики и dirty ranges
  - [ ] Согласовать API Source/Snapshot/Replica/Link, Storage/WriteLease и Executor/Completion
  - [ ] Зафиксировать минимальные заголовки, layout/epoch, правила callback и ограничения памяти
- [ ] **Выбор основы** — решение «свой слой или готовый runtime» обосновано пробами ([сравнение](../articles/DataTransferAlternatives.md)).
  - [x] Сравнить StarPU, Realm, CHAI/Umpire, UCX и Kokkos с требованиями проекта
  - [x] Собрать CPU-only StarPU и Realm; проверить внешние acquire/callback, события, копирование областей и удержание старого содержимого отдельным размещением
  - [x] Проверить UCX 1.20.1: TCP между двумя локальными workers, два диапазона и completion
  - [x] Сохранить исходники автономных проб, версии и команды воспроизведения
  - [x] Проверить прямой WGPU-путь: completion префикса очереди, полный/частичный upload, native consumer pin и отсутствие скрытого wait
  - [x] Выбрать собственный слой версий без runtime; WGPU — следующий адаптер, UCX — кандидат для сети
  - [ ] Для Realm подтвердить готовый resource bridge к существующему WGPUBuffer либо явно оценить разработку backend; CPU-пробу не считать GPU-интеграцией
  - [ ] StarPU отдельно оценить при разработке полного вычислительного backend
- [x] **Модель версий без устройств** — версии, снимки, журнал и реплика проверены без GPU и сети.
  - [x] `Transfer`: DatasetId/DomainId/Version/Stamp, Layout, ByteRange/RangeSet; проверки переполнения и границ
  - [x] WriteLease/Snapshot/ReadLease: неизменяемость, pin, releaseAfter и публикация с producer completion
  - [x] Source и журнал: один писатель, full/dirty ranges, новая эпоха, ограниченная история; расчёт ranges без исполнения копии
  - [x] Replica одного домена: alias и атомарная публикация готового снимка, сохранение старой версии при Pending/Failed/позднем ответе
  - [x] Completion/Subscription: регистрация до/после завершения, отмена ещё не захваченного callback, callback вне lock, отказ и освобождение pins
  - [x] `Transfer.cpu`: отдельные выровненные host allocations и map через write/read leases
  - [x] Доставка Link через Tasks::Queue; close/drain без уведомлений после закрытия; внешние получатели соблюдают lifetime уже исполняющегося callback
  - [x] Эталонный CPU transport поверх публичных контрактов
  - [x] Тесты управляемого отказа/отмены in-flight, coalescing без отмены начатой работы и reorder fake transport
  - [x] `Transfer.tests` без runtime: старый читатель при новой записи, потеря базы → full, новая раскладка, empty payload, переполнение, поздний старый ответ, отказ producer, pin до конца чтения/записи, гонка регистрации callback
- [ ] **Публичная граница адаптеров** — сторонний backend подключается только через публичные заголовки ([проект](../articles/DataTransferAdapters.md)).
  - [x] Роли StorageProviderAPI/TransportAPI/Operation/ExecutorAPI и необязательного progress; граница C++ API и бинарного ABI
  - [x] Публичные заголовки контрактов без конкретных backend и runtime
  - [x] Candidate/seal: внешнее размещение с исходным Stamp, без второго Source и доступа к SnapshotState
  - [x] StorageProviderAPI: domain, требования доступа, allocation; типизированный native-доступ и проверка фактических ресурсов
  - [x] TransportAPI: inspect конкретного направления, alias/full/ranges, alignment/лимиты и producer dependency; move-only TransferJob
  - [x] Operation: результат/completion/статистика, advisory cancel, удержание ресурсов независимо от Request до физического завершения
  - [x] ExecutorAPI и необязательный ProgressAPI без зависимости от runtime; адаптер к Tasks::Queue, reentrancy, явный отказ доставки
  - [x] Сторонний тестовый адаптер в отдельной единице трансляции: full/delta, перестановки, отмена/drain, потеря Operation; управляемые задержки, отказы и смена порядка
  - [ ] close/drain внешнего модуля: отказ новых операций, завершение in-flight и callbacks до выгрузки
- [x] **Рабочий CPU-сценарий** — управляемый Source, ограниченные пулы и Link followLatest через Tasks::Queue.
  - [x] BufferPool с фиксированным Layout: лимит allocation/байтов, возврат после последнего pin, available без polling
  - [x] Управляемый Source: tryWrite/publish, whenWritable, события публикации и монотонные версии при освобождении cached latest
  - [x] CPU transport full/delta и alias через Link; preparedBytes отдельно от реального переноса
  - [x] Link followLatest: один in-flight, объединение ожиданий, replay готового результата, подписки и close/drain
  - [x] Transfer.tasks: ExecutorAPI поверх существующей Tasks::Queue без runtime
  - [x] Тесты одного/двух буферов, медленного читателя, отложенного producer/transport, отказа, отмены уведомлений и закрытия с in-flight; ASan/UBSan/LeakSanitizer
  - [x] Бенчи pooled alias/copy, 1 000–1 000 000 байт; нормализация dirty ranges и чтение alias, фазы Execute/Issue
- [ ] **Адаптер WGPU** — CPU↔GPU и GPU↔GPU передачи с native completion, без блокирующего wait.
  Проверено 2026-10-26: Transfer.tests 24/24, Wgpu.tests 3/3, без ошибок validation; CPU→GPU→CPU — медиана 1,16–1,43 мс на 1 000–1 000 000 байт; ASan/UBSan чисто; чистое завершение LSan не подтверждено (10 952 байта воспроизводятся созданием WGPU Device без Transfer).
  - [x] libs/wgpu: completion префикса очереди, submitWrites, mapReadAsync и progress без блокирующего wait
  - [x] Transfer.wgpu: CPU↔GPU/GPU↔GPU full/delta, source pin до completion, безопасное расширение диапазонов и physical padding
  - [x] Alias GPU storage на том же Device без копии; несовместимость устройства/usage — явный отказ
  - [x] GPU WriteLease/native buffer и удержание ReadLease через releaseAfter completion
  - [x] Тесты roundtrip, padding, delta/base, in-flight/cancel/drain, Link/native producer, foreign Device/usage; без validation errors и живых ресурсов
  - [x] Бенч CPU→GPU→CPU, wall time с submit/progress/map
  - [ ] GPU leases в draw/compute потребителях и обновление bindings при смене allocation/layout
  - [ ] GPU timestamp-разметка native copy
- [ ] **Исправления после ревью** — найденные 2026-10-26 ошибки Link и WGPU-транспорта.
  - [ ] Временная занятость транспорта (in-flight, staging) не теряет версию: отказ «занят» отдельно от «нельзя», повтор по событию освобождения; общий лимит нескольких Link
  - [ ] `start` WGPU-транспорта только в контексте владельца устройства: свой executor транспорта или проверка в отладочной сборке
  - [ ] Причина `TransportSupport::rejection` попадает в ошибку Link
- [ ] **Link exact и запросы** — потребитель получает именно запрошенную версию, даже если Replica ушла вперёд.
  ```cpp
  // ориентировочно
  auto request = link.request(snapshot);
  request.onComplete([](Transfer::ReadLease ready) { /* шаг N */ });
  ```
  - [ ] Link exact: независимый результат закреплённой версии, bounded очередь и отмена доставки
  - [ ] Request: exact и followLatest, общий результат нескольких потребителей, reuse/alias/full/delta
  - [ ] Planner/ReplicaStore: candidate вне видимости читателей, правильная база delta, атомарный commit
  - [ ] Очередь записи с резервированием/FIFO и общий бюджет при изменении Layout
  - [ ] Тесты нескольких читателей, ограничений staging/in-flight/pins, backpressure, отсутствия starvation latest и потерь exact
- [ ] **Цепочки Link** — получатель одного Link служит источником следующего; маршрут — цепочка Link.
  - [ ] Replica — узел: размещение, журнал доставленных изменений, подписки; Link использует её вместо своей копии состояния
  - [ ] Общий интерфейс стороны чтения у Source и Replica
  - [ ] Тест A→B→C на двух CPU-транспортах: delta на втором участке
- [ ] **Общий Completion** — команды очереди и передачи возвращают одно событие готовности.
  ```cpp
  // ориентировочно
  auto done = queue.submit([&] { return sim.energy(); }); // неблокирующая отправка
  done.subscribe([&] { … });
  ```
  - [ ] Completion/CompletionSource/Subscription — в библиотеке ниже Tasks и Transfer
  - [ ] Неблокирующая отправка в `Tasks::Queue` с результатом; `call` — обёртка поверх неё
  - [ ] Transfer на общем Completion без изменения семантики
- [ ] **Первые потребители** — палитра и частицы рендера идут через Transfer, старый путь удалён.
  - [ ] Адаптер простого vector: одна загрузка неизменной палитры, событие изменения вместо опроса
  - [ ] Адаптер SoA/AtomData: колонки и строки → ranges; палитра не зависит от ClassicMD в Graphics
  - [ ] Согласование Stamp палитры и индексов видов: стабильные индексы либо удерживаемая согласованная пара снимков
  - [ ] Частицы CPU: публикация владельцем между шагами, followLatest с ограничением памяти и числа копий
  - [ ] Перевести GpuSoA с `CpuSource/read → requestCopy` на новый путь и удалить старый механизм после проверки
  - [ ] GPU-источник без зеркала; нулевые переданные байты при совместном использовании
  - [ ] Оценить и перенести GpuBoundaries на общий механизм; версия границ остаётся предметным контрактом
- [ ] **Цена и интеграция с runtime** — стоимость передач измерена и видна в дереве.
  - [ ] Бенчи: от тысяч до миллиона записей, full против delta, диапазоны и staging, редкие/частые изменения, разное число читателей
  - [ ] Фазы BmRunner, подготовка immutable snapshot и базы назначения, стоимость подписок и pins, пределы памяти и backpressure
  - [ ] TransferStats и пакетный адаптер экспортов: реальные байты, ожидания, частота, отставание, причины выбора плана, метки времени
  - [ ] Показ границ устройств у стадий; диагностика дорогих переносов с измерениями и рекомендацией локального исполнения/разбиения
  - [x] Базовая цель и CPU-тесты не тянут runtime, WGPU или пакеты; README базовой библиотеки с текущим API и ограничениями
  - [ ] Подключение в Lattice: внешний compose.cpp, существующие slots/choice, зависимости и lifecycle; без реестра backend
  - [ ] Обновить документацию потребителей после подключения транспортов

## Бэкенды транспорта

Каждый бэкенд — обычная библиотека `libs/transfer/transfer<name>` с провайдером хранения и
транспортом на публичных контрактах; общий planner не меняется. CPU и WGPU — в
[передаче данных](#передача-данных).

```cpp
// ориентировочно
Transfer::Cuda::Provider gpu{{3}, device};
Transfer::Cuda::Transport transport{device, stream};
Transfer::Link link{positions, gpu, transport, executor}; // тот же Link
```

- [ ] **Общий набор проверок бэкенда** — любой бэкенд проходит одни и те же тесты контракта и бенчи рёбер.
  - [ ] Тесты контракта по образцу `ExternalAdapter`: full/delta, alias, отказ, отмена, drain, потеря Operation
  - [ ] Бенчи рёбер подключаются к новому бэкенду без своего кода ([бенчи рёбер](#ресурсы-и-маршруты))
- [ ] **Capability host-доступа** — транспорт работает с любым хранилищем, отображаемым в host, без знания его типа.
  - [ ] Типизированный контракт host-span у CPU, NUMA и pinned-хранилищ
  - [ ] WGPU-транспорт на этом контракте вместо проверки `Cpu::Storage`
- [ ] **Native-зависимость** — GPU ждёт producer в своей очереди, без уведомления на host (`TransportSupport::Dependency::Native`)
- [ ] **NUMA** — размещение страниц и affinity, alias/реплика по измеренной стоимости.
  - [ ] Провайдер с размещением на узле NUMA и описанием домена
  - [ ] Alias между доменами когерентной памяти, копия — по замеру
- [ ] **Память между процессами одной машины** — ноды на одной машине обмениваются через общую память без сети и копии.
  - [ ] Провайдер общей памяти (memfd/shm) и передача идентификатора ресурса по каналу управления
  - [ ] Alias между процессами; удержание на стороне владельца
- [ ] **CUDA/HIP** — память устройства, pinned host, асинхронные копии с событиями.
  - [ ] Провайдер памяти устройства и pinned host
  - [ ] Транспорт на stream и event: completion из event, порядок stream как native-зависимость
  - [ ] Peer-копия GPU↔GPU и CUDA IPC между процессами
  - [ ] NVLink (и xGMI у AMD): обнаружение связей через NVML, рёбра GPU↔GPU в топологии отдельно от PCIe, peer-копия и alias по NVLink, бенч ребра
- [ ] **Interop между API** — общий буфер WGPU/Vulkan и CUDA через внешнюю память вместо копии через host
- [ ] **Сетевой Transfer** — тот же Link между нодами, другой транспорт.
  - [ ] Wire format: лимиты, checksum, endianness/schema negotiation и владение удалённым источником
  - [ ] Net transport: повтор/дубликаты/перестановка, reconnect с новой идентичностью, потеря базы → resync, подтверждение готовой версии
  - [ ] CPU→CPU между нодами и бенч ребра между ними
- [ ] **UCX** — TCP сейчас, RDMA (InfiniBand/RoCE) позже; active messages как вариант канала управления
- [ ] **GPU напрямую по сети** — GPUDirect RDMA как отдельная capability после staging-маршрута

## Бэкенды вычислений

Модуль алгоритма — модель и бэкенды рядом: `libs/<name>/` с целями `<Name>`, `<Name>.cpu`,
`<Name>.wgpu`, позже `<Name>.cuda`. Нижние библиотеки — `libs/wgpu` для GPU, `libs/tasks`
для потоков CPU.

- [ ] **libs/wgpu** — вычислительная GPU-библиотека без рендера.
  - [x] Device, Buffer, Texture, Shader, BindingLayout/BindingSet, CommandList, ошибки, учёт ресурсов, `GpuSoA`; `packages/wgpu` — только `compose.cpp`
  - [x] Рендерные части (`Surface`, `RenderPass`, `RenderPipeline`) — в `Graphics.core`; `NativeWindow` — в Shell, Shell не зависит от GPU
  - [x] `ComputePipeline`, `ComputePass`, `Device::readBuffer`/`wait`; тесты со сверкой данных; бенчи GPU против CPU, загрузки и чтения
  - [x] `Wgpu::Timer` (timestamp queries): время самого прохода без накладных расходов хоста
  - [x] Двумерная сетка групп (`dispatchCovering`), лимиты адаптера вместо умолчаний WebGPU (привязка storage 128 МБ → 2 ГиБ на GTX 1060)
  - [x] Постоянный staging у `readBuffer` (было 1,6 мс на вызов, стало ~30 мкс) и чтение в память вызывающего
  - [ ] Чтение больших объёмов без копии из отображённой памяти (40 МБ — 13 мс)
  - [ ] Загрузка через `copyBuffer` с timestamps внутри encoder — `Transfer.In@dev` отдельно от копии на хосте
- [ ] **Алгоритмы GPU** — по мере надобности: prefix scan, stream compaction (частицы у стенки), reduction (min/max/sum), radix sort и сетка соседей
- [ ] **CPU** — ядра на раздел строк и раскладка «модель + `cpu`».
  - [x] `Tasks::Pool::forPartitions`; ядра принимают раздел строк `[begin, end)` (`Walls`)
  - [ ] Перевести `Integrators` на раскладку «модель + `cpu`» при переносе соответствующих пунктов
- [ ] **CUDA** — `libs/cuda` и бэкенды `<Name>.cuda`

## Ресурсы и маршруты

Устройства — узлы Device в ветке `Nodes`, топология с измеренными рёбрами, планировщики
маршрутов и размещения ([проект](../articles/Placement.md)).

```text
# ориентировочно
> cd /Nodes/topology
> edges
  self.host → self.gpu0   upload   12.1 GB/s  0.04 ms
```

- [ ] **Ветка Nodes** — свои устройства узлами Device с описанием и локальным доступом.
  - [ ] `Nodes/self`: host и gpu0 узлами Device; провайдеры и транспорты — их дети
  - [ ] pump транспортов сервисом, без скрытых потоков
  - [ ] Модель топологии в `libs/`: собирается в `configure` через `collect`, ничем не владеет
- [ ] **Бенчи рёбер** — стоимость рёбер из замеров, а не из паспорта.
  - [ ] Пропускная способность и задержка по направлениям
  - [ ] Перекрытие нескольких передач и конкуренция рёбер (общие ресурсы)
  - [ ] Цена подготовки: staging, база delta, readback
  - [ ] Замеры заполняют топологию; история в BmHistory
- [ ] **Планировщик маршрутов** — Route между доменами без знания backend вызывающим кодом.
  - [ ] Явные Route в `compose.cpp`
  - [ ] Поиск маршрута для одного Dataset по топологии
- [ ] **Программа перемещений** — маршруты конвейера считаются при сборке, шаг их повторяет.
  - [ ] Объявление доступа стадий к Dataset
  - [ ] Программа перемещений шага в `configure`; пересчёт при пересборке
  - [ ] Ёмкость вместо точного размера; предвыборка входов следующего шага
  - [ ] Ожидаемая временная диаграмма и сравнение с Trace
- [ ] **Планировщик размещения** — выбор устройства стадии или раздела по стоимости программ

## Разделы и гало

Алгоритмы пишутся по правилу «ядро на раздел»; разбиение и балансировка — `libs/parallel`,
передача версий между разделами — Transfer.

- [ ] **libs/parallel** — разбиение `Space` на подобласти с полосой гало, миграция частиц между разделами, обмен гало через очереди владельцев
  - [ ] CPU pack/unpack двух разделов и обмен отдельным буфером гало; шаг/стадия/версия разбиения согласуются алгоритмом
  - [ ] Dataset на блок раздела; миграция владения отдельным протоколом, без глобальной транзакции
- [ ] **Балансировка** — сначала явные доли разделов в конфигурации, затем подстройка по измеренному времени шага каждого устройства
- [ ] **Композиция разделов** — разделы и бэкенды размещаются пакетом симуляции; дерево показывает владельцев разделов
- [ ] **Оценка готовых решений** — StarPU / Kokkos / SYCL как реализация `libs/parallel` или бэкенд, когда появится конкретная машина

## Несколько машин

Ноды, канал управления, удалённая сессия CLI, сетевой Transfer ([проект](../articles/Cluster.md)).

```text
# ориентировочно
> Nodes add node1 ssh://user@machine
> cd /Nodes/node1/runtime
node1:/> tree
```

- [ ] **Вторая нода через ssh** — на той же машине: канал управления, handshake, удалённая сессия CLI
- [ ] **Сетевой Transfer** — в [бэкендах транспорта](#бэкенды-транспорта)
- [ ] **Разделы по нодам** — статическое разбиение по конфигурации, гало напрямую между исполнителями, прокси разделов
- [ ] **Потеря ноды** — retire, переназначение разделов, resync
- [ ] **Remote GPU** — явно обозначенный staging-маршрут и измерения; прямой доступ — отдельная capability
