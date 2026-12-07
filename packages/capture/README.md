# Capture

Инфраструктурный пакет внеэкранного захвата сцены: скриншоты изображений и потоковая запись видео.

## Граница

Слой — инфраструктурные пакеты. Зависит от **Graphics** (`Graphics.core`: `FrameCapturer`, `captureFrame`, `ViewportCapture`, `Scene`, `Camera`, `Viewport`), библиотеки `stb` (`stb_image_write`) и **Lattice**. От `Wgui`, `Shell` и библиотек симуляции не зависит; `Graphics` остаётся чистым рендером без файловых форматов, `stb` и `ffmpeg`. Для записи видео запускает внешний `ffmpeg` (из `PATH` или переменной `LATTICE_FFMPEG`) по стандартному вводу (`rawvideo`).

Под узлом `Capture` разделены два компонента со своими настройками:

- `Capture/Image` — скриншоты сцены:
  - параметры: `width` (`1920`), `height` (`1080`), `format` (`png` | `jpg` | `bmp` | `tga`), `quality` (`92`), `camera`, `dir` (`captures`);
  - действие `Capture/Image/save [path] [width] [height] [camera]` — при пустом `path` пишет `<dir>/scene_YYYYMMDD_HHMMSS.<format>`. Работает и в headless-режиме без `Wgui`.
- `Capture/Video` — потоковая запись видео через `ffmpeg`:
  - параметры: `width` (`1920`), `height` (`1080`), `fps` (`60`), `format` (`mp4` | `mkv` | `webm` | `mov` | `gif`), `codec` (`auto` | `libx264` | `libx265` | `libvpx-vp9` | `h264_nvenc`...), `crf` (`18`), `preset` (`veryfast`), `camera`, `dir` (`captures`), `mode` (`realtime` | `manual`), `sync` (`off` | `viewport`), `viewport`, `clock` (поддерживает нативную ссылку Lattice, например `&/ClassicMD:Universe1/steps` или `&/ClassicMD:Universe1/sim_time`), `interval` (`0` = `1/fps` для времени и `1` для связанной шкалы `clock`; читается динамически на каждом шаге);
  - read-only статусы: `recording`, `frames`, `dropped`, `elapsed_s`;
  - действия `start [path] [width] [height] [fps]`, `frame` (ручной захват кадра), `stop` (дренирует очередь и корректно закрывает контейнер; также вызывается при выходе).
  - при `sync = viewport` перехватывает общий `TextureTarget` вьюпорта через `ViewportCapture` без второго рендера сцены: фиксирует его разрешение на `width × height`, а `Wgui` (`FrameView`) вписывает превью с полями, сохраняя пропорции.
  - когда `clock` связан в режиме `realtime` с источником, имеющим `Lattice::Pipeline` (например `ClassicMD`), запись включает строгий lockstep-режим (`StrictGate` на `Pipeline::addAfterRun`): поток симуляции приостанавливается при пересечении очередного порога `interval`, пока GPU не снимет кадр без пропусков (`dropped == 0`), а при `Recording = false` не несёт накладных расходов.
