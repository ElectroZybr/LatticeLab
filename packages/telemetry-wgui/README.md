# Telemetry-wgui

Адаптер пакета [Telemetry](../telemetry/README.md) к веб-интерфейсу [Wgui](../wgui/README.md):
бинарный поток `DataStreamAPI` с downsampling на стороне C++ и панель живого графика `telemetry-plot`.

## Граница

Слой — инфраструктурные пакеты (адаптер). Зависит только от **Telemetry** и **Wgui** (`Wgui.api`,
`Wgui.web`) и **Lattice**. `Telemetry` о `Telemetry-wgui` не знает.

Реализации каталога:
- `Telemetry-wgui::Plot` (`PanelView`, `kind = "telemetry-plot"`) — веб-панель живого графика;
- `Telemetry-wgui::PlotStream` (`DataStreamAPI`) — бинарный поток `PlotHeader` (64 байта) + массивы `x[]`/`y[]` (`f64`), пересчитывающий downsampling под ширину области графика.

## Проверка

```sh
xmake build -y Telemetry-wgui Telemetry-wgui.tests && xmake run Telemetry-wgui.tests
```
