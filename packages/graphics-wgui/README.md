# Graphics-wgui

Адаптер Graphics к Wgui: панель `scene`, которая видна через пустые места окна, и источник её кадров.

## Граница

Слой — инфраструктурные пакеты. Зависит от **Wgui** (`Wgui.api`, `Wgui.web`), **Graphics** (`Graphics.core`:
сцена, вьюпорт, `Render` с `TextureTarget`) и Lattice; устройство GPU берёт у сцены.

```text
PanelSet:Graphics-wgui   в ветке Wgui; param web
FrameSourceAPI:<окно>    Graphics-wgui::Frames, строит Wgui на поток кадров окна: SceneFrames; params drawn, fps, frame_ms
└→ Viewport:wgui-<окно>  под общей сценой (Scene); удаляется вместе с источником
web/panels.js            панель scene (underlay): кадры в WebGL2
```

`SceneFrames` рисует вьюпорт в текстуру на такте цикла кадров Wgui, копирует её в буфер и читает без ожидания
GPU (`Wgpu::Device::mapReadAsync`): кадр, нарисованный на такте, отдаётся на следующем. В пути один кадр;
узел не уничтожается, пока чтение не завершилось. Страница загружает BGRA8 как RGBA и переставляет каналы в
шейдере, меряет частоту своего экрана и сообщает её циклу. `fps` и `frame_ms` (от рисования до байт на CPU) —
для замеров.

Сборка — `xmake build -y Graphics-wgui`, модуль собирает `Wgui.web` в `packages/graphics-wgui/web` корня приложения ([Wgui](../wgui/README.md#панели-пакетов)).
