# Передача и размещение версий данных

Самостоятельная библиотека `libs/transfer`: согласованные снимки и реплики, явные изменения,
асинхронная готовность и адаптеры хранения/транспорта. Проект и эскизы API —
[DataTransfer.md](../articles/DataTransfer.md). Первые потребители — палитры и частицы.

## Проектирование

- [x] Описать черновик сущностей/API и границы базовой библиотеки, CPU/WGPU/сети/NUMA
- [x] Описать версии, pins, зависимости готовности, атомарную публикацию реплики и dirty ranges
- [ ] Согласовать API Source/Snapshot/Replica/Link, Storage/WriteLease и Executor/Completion
- [ ] Зафиксировать минимальные заголовки, layout/epoch, правила callback и ограничения памяти

## Проверка готовых решений

- [x] [Сравнить StarPU, Realm, CHAI/Umpire, UCX и Kokkos с требованиями проекта](../articles/DataTransferAlternatives.md)
- [x] Собрать CPU-only StarPU и Realm; проверить внешние acquire/callback, события, копирование областей и удержание старого содержимого отдельным размещением
- [x] Проверить UCX 1.20.1: TCP между двумя локальными workers, два диапазона и completion
- [x] Сохранить исходники автономных проб, версии и команды воспроизведения
- [ ] Проверить прямой WGPU-путь: completion отдельной submission, полный/частичный upload, pin до окончания draw, отсутствие скрытого wait
- [ ] Для Realm подтвердить готовый resource bridge к существующему WGPUBuffer либо явно оценить разработку backend; CPU-пробу не считать GPU-интеграцией
- [x] Выбрать собственный слой версий без runtime; WGPU — следующий адаптер, UCX — кандидат для сети (GPU-мосты ещё не проверены)
- [ ] StarPU отдельно оценить при разработке полного вычислительного backend

## Следующий этап: публичная граница адаптеров

Контракты проектируются до Link и конкретных транспортов:
[внешние адаптеры](../articles/DataTransferAdapters.md). Одна реализация — обычная
библиотека; пакет Lattice только размещает её через compose.cpp.

- [x] Описать роли StorageProviderAPI/TransportAPI/Operation/ExecutorAPI и необязательного progress; границу C++ API и бинарного ABI
- [x] Выделить публичные заголовки контрактов без включения конкретных backend и runtime
- [x] Добавить Candidate/seal: внешнее размещение с исходным Stamp, без второго Source и доступа к SnapshotState
- [x] StorageProviderAPI: domain, требования доступа, allocation; типизированный native-доступ и проверка совместимости фактических ресурсов
- [x] TransportAPI: inspect конкретного направления, alias/full/ranges, alignment/лимиты и producer dependency; move-only TransferJob
- [x] Operation: результат/completion/статистика, advisory cancel, удержание ресурсов независимо от Request до физического завершения
- [x] Объявить ExecutorAPI и необязательный ProgressAPI без зависимости от runtime
- [ ] ExecutorAPI поверх Tasks::Queue/внешней очереди; reentrancy, явный отказ доставки; progress без скрытого worker
- [ ] close/drain: отказ новых операций, завершение in-flight и callbacks до выгрузки внешнего модуля
- [x] Проверить сторонним тестовым адаптером в отдельной единице трансляции: только публичные заголовки, без friend/internal-доступа, CPU backend и runtime; full/delta, перестановки, отмена/drain и потеря Operation
- [ ] Реализовать CPU transport по этим же контрактам, затем Link exact/followLatest и лимиты
- [ ] При подключении в Lattice: внешний compose.cpp, существующие slots/choice, зависимости и lifecycle; без нового реестра backend

## Модель и эталон без устройств

- [x] `Transfer`: DatasetId/DomainId/Version/Stamp, Layout, ByteRange/RangeSet; проверки переполнения и границ
- [x] WriteLease/Snapshot/ReadLease: неизменяемость, pin, releaseAfter и публикация с producer completion
- [x] Source и внутренний журнал: один писатель, full/dirty ranges, новая эпоха, ограниченная история; расчёт ranges без исполнения копии
- [x] Replica одного домена: alias и атомарная публикация готового снимка, сохранение старой версии при Pending/Failed/позднем ответе
- [x] Completion/Subscription: регистрация до/после завершения, отмена ещё не захваченного callback, callback вне lock, отказ и освобождение pins
- [x] `Transfer.cpu`: отдельные выровненные host allocations и map через write/read leases
- [ ] Replica/Link/Request: exact и followLatest, общий результат нескольких потребителей, reuse/alias/full/delta
- [ ] Planner/ReplicaStore: candidate вне видимости читателей, правильная база delta, атомарный commit
- [ ] Доставка через адаптер Tasks::Queue; close/drain и защита lifetime получателя исполняющегося callback
- [x] Управляемый внешний fake transport: задержки, отказы и смена порядка завершения
- [ ] Эталонный CPU transport поверх публичных контрактов
- [x] `Transfer.tests` без runtime: старый читатель при новой записи, потеря базы → full, новая раскладка, empty payload, переполнение, поздний старый ответ, отказ producer, pin до конца чтения/записи и гонка регистрации callback
- [ ] Тесты частичного отказа и отмены реальной передачи, reorder fake transport
- [ ] Тесты нескольких читателей, ограничения staging/in-flight/pins, backpressure, отсутствие starvation latest и потерь exact

## Адаптер WGPU

- [ ] Дополнить `libs/wgpu` completion конкретной submission и неблокирующим readback; не ждать весь Device на каждом запросе
- [ ] `Transfer.wgpu`: загрузка/чтение/копия, source pin до completion, безопасное расширение диапазонов под выравнивание
- [ ] Alias GPU storage на том же Device без копии; несовместимость устройства/usage даёт явный отказ
- [ ] GPU WriteLease и удержание ReadLease до конца draw/compute, обновление привязок при смене allocation/layout
- [ ] Тесты эквивалентности CPU/WGPU, изменённые диапазоны и нетронутая база, несколько кадров in-flight; пропуск без адаптера, без неожиданных validation errors и утечек

## Первые потребители

- [ ] Адаптер простого vector: одна загрузка неизменной палитры, событие изменения вместо опроса
- [ ] Адаптер SoA/AtomData: колонки и строки → ranges; палитра не зависит от ClassicMD в Graphics
- [ ] Согласование Stamp палитры и индексов видов: стабильные индексы либо удерживаемая согласованная пара снимков
- [ ] Частицы CPU: публикация владельцем между шагами, followLatest с ограничением памяти и числа копий
- [ ] Перевести GpuSoA с `CpuSource/read → requestCopy` на новый путь и удалить старый механизм после проверки
- [ ] Подключить GPU-источник без зеркала; проверить нулевые переданные байты при совместном использовании
- [ ] Оценить и перенести GpuBoundaries на общий механизм; версия границ остаётся предметным контрактом

## Цена и интеграция с runtime

- [x] `Transfer.bench`: нормализация dirty ranges и чтение alias на размерах 1 000–1 000 000, фазы Execute/Issue
- [ ] Transfer.bench: размеры от тысяч до миллиона записей, full против delta, диапазоны и staging, редкие/частые изменения, разные числа читателей
- [ ] Фазы BmRunner, подготовка immutable snapshot и базы назначения, стоимость подписок и pins, пределы памяти и backpressure
- [ ] TransferStats и пакетный адаптер экспортов: реальные байты, ожидания, частота, отставание и причины выбора плана
- [ ] Показ границ устройств у стадий; диагностика дорогих переносов с измерениями и рекомендацией локального исполнения/разбиения
- [x] Проверить, что базовая цель и CPU-тесты не тянут runtime, WGPU или пакеты; README базовой библиотеки с текущим API и ограничениями
- [ ] Обновить документацию потребителей после подключения транспортов

## Далее: сеть, NUMA и разделы

- [ ] Определить сетевой wire format, лимиты, checksum, endianness/schema negotiation и владение удалённым источником
- [ ] Net transport: повтор/дубликаты/перестановка, reconnect с новой идентичностью, потеря базы → resync, подтверждение готовой версии
- [ ] Remote GPU: явно обозначенный staging-маршрут, измерения; прямой доступ — отдельная capability
- [ ] NUMA storage/access: размещение страниц и affinity, alias/реплика по измеренной стоимости
- [ ] Связать с [разделами и гало](Distributed.md): Dataset на блок, миграция владения отдельным протоколом; без глобальной транзакции
