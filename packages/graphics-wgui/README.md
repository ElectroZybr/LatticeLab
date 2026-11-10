# Graphics-wgui

Адаптер Graphics к Wgui: панель `scene`, которая видна через пустые места окна. Пока это заглушка вьюпорта на
`<canvas>`; кадр рендера в неё придёт по [плану](../../docs/ru/plans/Interface.md).

## Граница

Слой — инфраструктурные пакеты. Зависит от **Wgui** (`Wgui.api`, `Wgui.web`) и Lattice; от **Graphics** — только
метаданными `lattice_package`: без него пакет не загружается, кода Graphics он пока не подключает.

```text
PanelSet:Graphics-wgui  в ветке Wgui; param web
web/panels.js           панель scene (underlay)
```

Сборка — `xmake build -y Graphics-wgui`, модуль собирает `Wgui.web` в `packages/graphics-wgui/web` корня приложения ([Wgui](../wgui/README.md#панели-пакетов)).
