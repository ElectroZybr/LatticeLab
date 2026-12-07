# Wgpu: GPU-вычисления

Библиотека над WebGPU (namespace `Wgpu`), без runtime Lattice и без рендера. Реализация WebGPU — Dawn из
Chromium: пакет `dawn` (`xmake/repo`) берёт готовую сборку с GitHub и собирает из неё одну разделяемую
`libwebgpu_dawn.so`, наружу — только функции `wgpu*`; она лежит в `lib/` корня приложения, одна на процесс.
Dawn выбран за общую память текстур и барьеры для передачи кадра без копии
([проба](../../docs/ru/articles/GUIAlternatives.md#хост-и-путь-кадра)). Адаптер — тот, что WebGPU предлагает
для высокой производительности; метки времени внутри кодировщика — `ChromiumExperimentalTimestampQueryInsidePasses`,
в наносекундах.

| Класс | Назначение |
|---|---|
| `Instance`, `Device` | Устройство, очередь, `writeBuffer`; `ResourceRegistry` — учёт живых ресурсов; `errorCount()` — ошибки валидации |
| `Buffer`, `Texture`, `Shader` | RAII-ресурсы (учитываются в реестре устройства) |
| `readShader`, `requireShaderConstant` | Текст WGSL из файла модуля; сверка констант шейдера с C++ при создании объекта |
| `BindingLayout`, `BindingSet` | Явные layout'ы bind group и наборы привязок (общие для разных pipeline) |
| `CommandList` | Пакет команд: `copyBuffer`, `submit`, `keepAlive`; кодировщик для проходов (render — в Graphics) |
| `Kernel` | Вычислительное ядро целиком: привязки группы 0 и размер рабочей группы — из WGSL, набор привязок пересоздаётся только при смене буферов; `record(commands, count, buffers, timer)` |
| `ComputePipeline`, `ComputePass` | Compute-шейдер на явных layout'ах; проход (RAII): `setPipeline`, `setBindings`, `dispatch`; `workgroups(n, size)` |
| `Device::submitWrites`, `onSubmittedWorkDone`, `mapReadAsync`, `serve` | Неблокирующая отправка queue writes, completion префикса очереди, mapping и обслуживание событий |
| `Device::readBuffer`, `Device::wait` | Чтение буфера на CPU с ожиданием (тесты, проверки — не путь кадра), ожидание завершения работы GPU |

Рендерные примитивы (`Surface`, `RenderPass`, `RenderPipeline`) — в `Graphics.core`: они
строятся на этой библиотеке, но вычислительные бэкенды их не видят. Пакет `WGPU` публикует
общий `Device`.

```sh
xmake build Wgpu.tests && xmake run Wgpu.tests
xmake build Wgpu.bench && xmake run Wgpu.bench [имя]   # GPU против CPU, загрузка, чтение
```


`writeBuffer` от 1 МБ идёт мимо очереди записи Dawn: тот выделяет новую промежуточную память на каждую большую
запись. Данные копируются кусками по 8 МБ в собственные отображённые буферы устройства (`MapWrite`), копия
кусков на GPU отправляется сразу, и пока GPU копирует один кусок, CPU заполняет следующий. Использованный буфер
отображается снова в фоне и возвращается в пул, когда GPU из него скопировал. Устройство создаётся с
`ImplicitDeviceSynchronization`: им пользуются host-поток, симуляция и транспорты. Ещё — общая память текстур и
барьеры (`SharedTextureMemoryDmaBuf`, `SharedFenceSyncFD`, `DawnDrmFormatCapabilities`), если адаптер их даёт:
кадры для другого процесса без копии.

Асинхронные операции используют callbacks обычного C++ и не зависят от Transfer.
`onSubmittedWorkDone(done)` относится к очереди на момент регистрации; более поздняя
отправка не расширяет зависимость. После writeBuffer вызывается submit/submitWrites.
`mapReadAsync(staging, size, consume, done)` требует MapRead, offset=0 и размер кратный 4;
consume видит mapped span только во время вызова, затем буфер unmap, и только потом done.
Исключение consume передаётся в done; исключение done сохраняется в callbackError.
Callbacks обслуживаются `serve()` без блокирующего poll. Native completion только ставит
операцию в очередь доставки: даже submit/wait не вызывает пользовательские consume/done.
Очередь использует память, выделенную до запуска операции, и не выделяет её в native callback.
pendingCallbacks показывает ещё не доставленные операции, включая уже завершённые на GPU.
Device должен жить до их завершения; в деструкторе
нет скрытого wait. Source/выходная память и native-ресурсы удерживаются вызывающим кодом.
Ограниченный readback pool и связку с версиями предоставляет Transfer.wgpu.

`CommandList::keepAlive(shared_ptr<const void>)` закрепляет данные приложения до физического
завершения отправленных команд. Native callback обслуживается через `Device::serve()`.
При уничтожении списка без submit pins освобождаются сразу. Память для callback выделяется
до отправки команд: отказ подготовки не освобождает используемые уже отправленной работой
данные. Механизм не зависит от Transfer; Graphics использует его для immutable leases палитры.
