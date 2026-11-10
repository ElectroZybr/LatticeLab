# Lattice-wgui

Панели Lattice для Wgui: дерево узлов и инспектор экспортов. Работают с любым runtime, потому что опираются только на
дерево, экспорты и правила параметров, которые Wgui передаёт по протоколу.

## Граница

Слой — инфраструктурные пакеты. Зависит от **Wgui** (`Wgui.api` — заголовок `PanelSet`, `Wgui.web` — сборка модуля) и
Lattice. Нативного кода нет: `compose.cpp` только объявляет реализацию `PanelSet`.

```text
PanelSet:Lattice-wgui   в ветке Wgui; param web
web/panels.js           панели tree и inspector
```

Сборка — `xmake build -y Lattice-wgui`, модуль собирает `Wgui.web` в `packages/lattice-wgui/web` корня приложения ([Wgui](../wgui/README.md#панели-пакетов)).
