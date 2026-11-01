# Wgpu: GPU-вычисления

Библиотека над wgpu-native (namespace `Wgpu`), без runtime Lattice и без рендера.

| Класс | Назначение |
|---|---|
| `Instance`, `Device` | Устройство, очередь, `writeBuffer`; `ResourceRegistry` — учёт живых ресурсов; `errorCount()` — ошибки валидации |
| `Buffer`, `Texture`, `Shader` | RAII-ресурсы (учитываются в реестре устройства) |
| `readShader`, `requireShaderConstant` | Текст WGSL из файла модуля; сверка констант шейдера с C++ при создании объекта |
| `BindingLayout`, `BindingSet` | Явные layout'ы bind group и наборы привязок (общие для разных pipeline) |
| `CommandList` | Пакет команд: `copyBuffer`, `submit`, `keepAlive`; кодировщик для проходов (render — в Graphics) |
| `Kernel` | Вычислительное ядро целиком: привязки группы 0 и размер рабочей группы — из WGSL, набор привязок пересоздаётся только при смене буферов; `record(commands, count, buffers)` |
| `ComputePipeline`, `ComputePass` | Compute-шейдер на явных layout'ах; проход (RAII): `setPipeline`, `setBindings`, `dispatch`; `workgroups(n, size)` |
| `Device::submitWrites`, `onSubmittedWorkDone`, `mapReadAsync`, `serve` | Неблокирующая отправка queue writes, completion префикса очереди, mapping и обслуживание событий |
| `Device::readBuffer`, `Device::wait` | Чтение буфера на CPU с ожиданием (тесты, проверки — не путь кадра), ожидание завершения работы GPU |
| `GpuSoA` | Таблица колонок на GPU (`Lattice::Table`); копия CPU-таблицы (`upload`) или GPU-владеемая; данные другого потока или устройства приходят через Transfer |

Рендерные примитивы (`Surface`, `RenderPass`, `RenderPipeline`) — в `Graphics.core`: они
строятся на этой библиотеке, но вычислительные бэкенды их не видят. Пакет `WGPU` публикует
общий `Device`.

```sh
xmake build Wgpu.tests && xmake run Wgpu.tests
xmake build Wgpu.bench && xmake run Wgpu.bench [имя]   # GPU против CPU, загрузка, чтение
```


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
