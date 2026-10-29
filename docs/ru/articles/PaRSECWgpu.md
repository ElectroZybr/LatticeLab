# PaRSEC и WGPU: проверка интеграции

Полноценный WGPU-бэкенд PaRSEC технически выглядит реализуемым, но готовой подключаемой
реализации нет. Простого заполнения таблицы GPU-функций недостаточно: общий GPU engine
предполагает адресуемую память, а WebGPU использует непрозрачные буферы. Для повторного
использования этого engine потребуются изменения PaRSEC. Возможность связать асинхронное
исполнение уже проверена отдельной программой; управление GPU-репликами ею не проверено.

Проверены исходники PaRSEC **`6f4418b6646d7a1543f159d2a1c88259cfb7c8a1`**, CMake version
4.1.0. Автономная программа собирает неизменённый PaRSEC без CUDA/HIP/Level Zero/MPI
и использует wgpu-native 27.0.4. Код и команды сохранены локально в игнорируемом
каталоге `experiments/` и не входят в репозиторий.
Далее «исходники» означает этот коммит, «оценка» — предлагаемое устройство ещё не написанного
бэкенда. Проверка не является решением о миграции LatticeLab.

## Что удалось запустить

Две DTD-задачи PaRSEC выполняют WGSL `x = 2*x + 1` над одним и тем же `WGPUBuffer`.
Первая и вторая связаны доступом INOUT к одному маленькому CPU-токену. Код запуска возвращает
`PARSEC_HOOK_RETURN_ASYNC`; буфер принадлежит внешнему WGPU-контексту, а не PaRSEC.

Проба удерживает доставку первого успешного завершения минимум 20 мс. В это время вторая
зависимая задача не запускается, независимая CPU-задача выполняется на единственном CPU-worker.
Затем оба GPU-вычисления заканчиваются; единственное диагностическое чтение проверяет
`4*i + 3` для всех 65 элементов. Между kernels чтений GPU→CPU нет.

Прогоны 2026-10-29 на Linux/Vulkan прошли на NVIDIA GeForce GTX 1060 6GB и на
программном llvmpipe (LLVM 23.1.1). В обоих случаях: validation errors = 0,
удерживаемые публичные native-ресурсы после освобождения = 0.
Полные выводы прогонов сохранены только в локальном каталоге эксперимента.

Ограничения пробы существенны:

- WGPUBuffer не зарегистрирован как GPU-copy PaRSEC. Runtime видит CPU-токен и не учитывает
  память, стоимость WGPU, миграцию, вытеснение и согласованность этого буфера.
- Завершение доставляет CPU-chore с `PARSEC_HOOK_RETURN_AGAIN`, то есть с опросом.
  Это не доказательство дешёвого внешнего пробуждения. Динамическая вставка DTD-задачи
  требует зарегистрированного execution stream; произвольный поток callback WGPU
  нельзя считать таким потоком.
- Используется разработческий заголовок `parsec/scheduling.h` и внутренний
  `__parsec_complete_execution`. Это проверка механизма, не обещание стабильного API.
- Проверен один CPU-worker. Протокол регистрации in-flight задачи и конкурентного завершения
  при нескольких workers требует отдельной проверки. GPU-ресурсы удерживаются до завершения
  всей пробы; раннее освобождение и render pin не проверены.
- Ошибка приводит к отказу пробы. Восстановление после device loss, отмена DAG, MPI и несколько
  GPU не реализованы. Замеров накладных расходов этой программы нет.

## Соответствие механизмов

| Задача | Что есть в PaRSEC | Что требуется для WGPU |
| --- | --- | --- |
| Устройство и вариант kernel | Device module, chores/incarnations, GPU scheduler | Тип WGPU, регистрация, выбор реализации и сборка без CUDA/HIP/Level Zero |
| GPU-вычисление | Host-функция отправки GPU-задачи | Pipeline/bindings и dispatch WGSL; автоматического перевода CUDA/C++ в WGSL нет |
| Асинхронное завершение | Event record/query и ASYNC | Состояние завершения queue submission, доставка через progress владельца Device |
| GPU-память | Allocation/free, pool, data copies и LRU | Непрозрачный buffer/slice вместо арифметики device pointers |
| Передачи | Stage-in/out, async memcpy | Upload/readback staging, offsets, padding, usage flags; CPU-доступ после map |
| Бюджет памяти | Запрос free/total GPU memory | Явный бюджет: WebGPU не даёт переносимого запроса свободной VRAM |
| Несколько GPU | Peer capabilities и маршруты | Сначала отключённый P2P и host staging; прямой перенос отдельно по capability |
| Ошибки | В ряде путей fatal | Явная политика device loss/отказа DAG до использования в интерактивном приложении |

## Где нужны изменения исходников PaRSEC

### Тип устройства и сборка

В [device.h, строки 64–78](https://github.com/ICLDisco/parsec/blob/6f4418b6646d7a1543f159d2a1c88259cfb7c8a1/parsec/mca/device/device.h#L64-L78)
заданы CPU, Recursive, CUDA, HIP, Level Zero и фиксированная GPU-mask. WGPU отсутствует.
Есть `parsec_mca_device_add`, но этого недостаточно: GPU-классификация, имена устройств,
приём DTD chores и выбор GPU submit зависят от этих типов. Для PTG нужны также изменения
поддержки типа в JDF/code generation.
[DTD add_chore](https://github.com/ICLDisco/parsec/blob/6f4418b6646d7a1543f159d2a1c88259cfb7c8a1/parsec/interfaces/dtd/insert_function.c#L2499-L2564)
выбирает GPU-путь через `PARSEC_DEV_IS_GPU`.

Общие `device_gpu.c`/`transfer_gpu.c` в
[CMake устройства](https://github.com/ICLDisco/parsec/blob/6f4418b6646d7a1543f159d2a1c88259cfb7c8a1/parsec/mca/device/CMakeLists.txt)
включаются при наличии существующих GPU-бэкендов. Новая опция WGPU должна включать engine
самостоятельно: требовать CUDA SDK ради Vulkan/Metal/D3D12 нельзя.

### Память — основная несовместимость

В [device_gpu.c, строки 982–993](https://github.com/ICLDisco/parsec/blob/6f4418b6646d7a1543f159d2a1c88259cfb7c8a1/parsec/mca/device/device_gpu.c#L982-L993)
драйвер выделяет большой блок, после чего общий код передаёт адрес в `zone_malloc`.
[Аллокатор, строки 212–223](https://github.com/ICLDisco/parsec/blob/6f4418b6646d7a1543f159d2a1c88259cfb7c8a1/parsec/utils/zone_malloc.c#L212-L223)
возвращает `base + offset` и вычитает адреса при освобождении.

`WGPUBuffer` — opaque handle; прибавление байтов к нему не создаёт view. Предлагаемый путь:
backend-owned дескриптор `buffer + offset + logical size + allocated size`, callbacks резервирования
и освобождения copy/slice, передача дескриптора в binding/copy. Подделывать device address или
извлекать Vulkan/CUDA handles ради совместимости не требуется и не предлагается.

В дереве есть `PARSEC_GPU_ALLOC_PER_TILE`. Его нельзя считать готовым обходом: это общий
compile-time режим, не контракт отдельного backend; в проверенной ветке виден вызов
`memory_free` с устаревшим набором аргументов (строка 1045) и приведение pointer через `long`
(строка 958). Этот режим с GPU не собирался и требует самостоятельной проверки. Более
полезное расширение — выбор аллокатора на уровне backend, с сохранением существующего
address-based пути CUDA/HIP/Level Zero.

Отдельный device module со своим scheduler и копированием может обойти общий GPU engine.
Это альтернатива, но она возвращает значительную часть собственной логики реплик и LRU,
ради удаления которой рассматривается PaRSEC.

### Очереди и завершение

В [device_gpu.h](https://github.com/ICLDisco/parsec/blob/6f4418b6646d7a1543f159d2a1c88259cfb7c8a1/parsec/mca/device/device_gpu.h#L248-L348)
есть `memcpy_async`, `event_record`, `event_query`, memory allocate/free. Эти функции
по смыслу можно реализовать поверх WebGPU. Несколько логических streams PaRSEC можно
сериализовать на одной очереди WGPUDevice с command encoders и completion serials.
Это оценка корректности, а не обещание перекрытия независимых CUDA streams.

Для GPU→CPU готовность queue copy ещё не равна готовности host bytes: нужно дождаться map,
скопировать данные в CPU destination, выполнить unmap и только затем завершить передачу.
Source, destination и staging удерживаются до этого момента. Учесть кратность размеров
copy четырём байтам, ограничения map/binding offsets и `maxBufferSize`/
`maxStorageBufferBindingSize`; лимит размера buffer не означает доступный объём VRAM.

Нормальный путь не требует `DeviceWaitIdle` после каждой операции. Нужен progress, который
обрабатывает native completion и пробуждает PaRSEC без небезопасного входа в scheduler из
произвольного native callback. Проба с AGAIN этого эффективного пути не реализует.

### Ошибки

В [scheduling.c, строки 565–574](https://github.com/ICLDisco/parsec/blob/6f4418b6646d7a1543f159d2a1c88259cfb7c8a1/parsec/scheduling.c#L565-L574)
`PARSEC_HOOK_RETURN_ERROR` приводит к `parsec_fatal`; комментарий прямо отмечает, что вызывающий
код ещё не готов к обработке этих ошибок. Нельзя обещать, что WebGPU device loss автоматически
станет обычным failed request LatticeLab. Политика отказа/остановки — отдельный критерий.

## Кроссплатформенность и рендер

GPU-код адаптера можно оставить на WebGPU: [wgpu-native](https://github.com/gfx-rs/wgpu-native)
поставляет сборки для Linux, Windows и macOS. Устройство PaRSEC при этом называется WGPU,
а Vulkan, D3D12 и Metal остаются деталями wgpu. Однако переносимость всего решения включает
сам PaRSEC и наш слой интеграции, не только GPU API.

В проверенном PaRSEC есть [Windows/MSYS2 workflow](https://github.com/ICLDisco/parsec/blob/6f4418b6646d7a1543f159d2a1c88259cfb7c8a1/.github/workflows/msys2.yml),
но автоматические push/PR-запуски отключены; оставлен ручной запуск с комментарием об
ограничениях поддержки. Это не доказательство невозможности Windows-сборки, но и не
подтверждённая платформа для LatticeLab. Проверки Windows/D3D12 и macOS/Metal не выполнялись.
До выбора PaRSEC обязательна матрица из этих платформ и Linux/Vulkan с согласованным toolchain.

Для общего compute/render buffer нужен **тот же WGPUDevice**, не просто та же видеокарта.
Device/queue progress и запись команд должны иметь согласованного владельца. Существующий
`Wgpu::Device` и Transfer.wgpu рассчитывают на сериализованный доступ в owner context;
нельзя добавить независимого владельца из PaRSEC worker. Shared Device допускает прямое
потребление буфера рендером с нужными usage flags, но требует pin до completion кадра.

Семантика immutable snapshots, публикации целой версии, followLatest и retire остаётся
контрактом приложения. Физические размещения должен вести один владелец: при полноценной
миграции им становится PaRSEC, а Transfer обеспечивает адаптацию публикации/leases.
Одновременно включать два менеджера согласованности для одного mutable storage нельзя.

## Следующая проверка перед выбором runtime

Минимальный полноценный прототип: WGPU device type + backend-owned allocations,
CPU→WGPU→WGSL→CPU через data copies PaRSEC, две GPU-операции без промежуточного readback,
эвикция при маленьком бюджете и повторное получение актуальных данных. Далее shared Device
с render pin, retire in-flight, device loss и несколько CPU-workers. После этого — сборки
Linux/Vulkan, Windows/D3D12, macOS/Metal и бенчи стоимости задач/передач.

До такой проверки PaRSEC остаётся кандидатом. Асинхронный мост позволяет экспериментировать
уже сейчас, но сам по себе не обосновывает удаление Transfer.wgpu или передачу ему управления
нашими GPU-репликами.
