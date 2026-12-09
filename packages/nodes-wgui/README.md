# Nodes-wgui

Адаптер пакета [Nodes](../nodes/README.md) к веб-интерфейсу [Wgui](../wgui/README.md): панель живого графа топологии `nodes-topology` (Cytoscape.js + `cytoscape-fcose`).

## Граница

- **Слой:** инфраструктурные пакеты (адаптер).
- **Зависит от:** `Wgui` (`Wgui.api`, `Wgui.web`), `Nodes` (только метаданные `lattice_package`, без C++-зависимостей от `Nodes` и `Topology`) и Lattice. `Nodes` о `Nodes-wgui` не знает.
- **Читает:** read-only таблицы `Nodes/topology/domains` и `Nodes/topology/links` через штатный бинарный поток `client.dataStream` (`readBinaryWindow`); выбор и открытие инспектора работают через штатные команды `Wgui` (`select`, `revealPanel("inspector")`).

Реализации каталога:
- `Nodes-wgui::Topology` (`PanelView`, `kind = "nodes-topology"`) — панель графа устройств, связей и групп машин/кластеров.

## Проверка

```sh
xmake build -y Nodes Nodes-wgui Nodes.tests && xmake run -y -w . Nodes.tests
```
