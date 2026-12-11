# Wgpu — TODO

Задача снимается и удаляется целиком только после подтверждения выполнения, с записью ровно одной итоговой строки в `CHANGELOG.md`.

- [ ] **libs/wgpu** — вычислительная GPU-библиотека без рендера.
  - [x] Device, Buffer, Texture, Shader, BindingLayout/BindingSet, CommandList, ошибки, учёт ресурсов, `GpuSoA`; `packages/wgpu` — только `compose.cpp`
  - [x] Рендерные части (`Surface`, `RenderPass`, `RenderPipeline`) — в `Graphics.core`; `NativeWindow` — в Shell, Shell не зависит от GPU
  - [x] `ComputePipeline`, `ComputePass`, `Device::readBuffer`/`wait`; тесты со сверкой данных; бенчи GPU против CPU, загрузки и чтения
  - [x] `Wgpu::Timer` (timestamp queries): время самого прохода без накладных расходов хоста
  - [x] Двумерная сетка групп (`dispatchCovering`), лимиты адаптера вместо умолчаний WebGPU (привязка storage 128 МБ → 2 ГиБ на GTX 1060)
  - [x] Постоянный staging у `readBuffer` (было 1,6 мс на вызов, стало ~30 мкс) и чтение в память вызывающего
  - [ ] Чтение больших объёмов без копии из отображённой памяти (40 МБ — 13 мс)
  - [ ] Загрузка через `copyBuffer` с timestamps внутри encoder — `Transfer.In@dev` отдельно от копии на хосте
- [ ] **Ядро на GPU** — `Wgpu::Kernel` с раскладкой из привязок и один запуск; `CompletionSource`, `releaseAfter`, `onSubmittedWorkDone` у вызывающего не нужны.
  - [x] `Wgpu::Kernel`: привязки группы 0 и размер рабочей группы — из WGSL, набор привязок пересоздаётся только при смене буферов; тест разбора WGSL (2026-11-01)
  - [x] `Data::Wgpu::run(kernel, count, write, reads…)`: входы держатся до конца работы GPU, выход публикуется по её завершении; GPU-тест Data без ручных completion (2026-11-01)
  - [x] Стенки и расстояния `Boundaries.wgpu` на `Kernel`: без таблиц `LayoutEntry`, общего layout и кэша наборов по поколениям (2026-11-01)
  - [ ] Несколько точек входа одного шейдера в одном проходе (`ImplicitSurface`: пять запусков) — вместе с выносом построения формы из Graphics
- [ ] **Алгоритмы GPU** — по мере надобности: prefix scan, stream compaction (частицы у стенки), reduction (min/max/sum), radix sort и сетка соседей
- [ ] **Потеря GPU** — колбэк потери устройства wgpu ставит `gpu0` в `lost` ([статус узла ядра](../../../Lattice/docs/ru/articles/Composition.md#статус-узла)); затем retire зависимых и пересоздание устройства, потребители заново получают его через Context.
  - [x] `Machine::GpuDevice` слушает потерю устройства (`Wgpu::Device::onLost`); закрытие при выходе — не потеря (2026-10-30)
  - [x] Статус `gpu0` из ядра: `up`, при потере — `lost` с причиной; CPU-устройства — `up`, хоста — `host` (2026-10-30)
  - [ ] Retire потребителей и новое устройство; проверка сбросом устройства в тесте
- [ ] **Переезд `libs/wgpu` на Dawn** ([результаты пробы](../../docs/ru/articles/GUIAlternatives.md#хост-и-путь-кадра)).
  - [x] Пакет `dawn` из готовой сборки Linux, одна разделяемая `libwebgpu_dawn.so`; API в `Device.cpp`, `Timer`, `ComputePass`, `RenderPass.hpp`; все тесты проходят, приложение рисует сцену; бенчи против wgpu-native (2026-11-11)
  - [x] Запись больших буферов: путь Dawn выделял промежуточную память на каждую запись (`writeBuffer` 10M чисел 18,3 мс, на wgpu-native 4,95); свои переиспользуемые буферы `MapWrite` кусками по 8 МБ — 4,34 мс (2026-11-11)
  - [ ] Рецепт `dawn` для Windows и macOS (готовые сборки есть); проверка на ноутбуке
  - [ ] Окно Shell (поверхность GLFW) на Dawn — не проверено
