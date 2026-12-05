# CLI-wgui

Адаптер быстрого запуска интерактивной сессии `CLI` в терминальной панели `Terminal-wgui`. Добавляет действие открытия, локализации кнопок и пополнение шапки терминала через [bars/terminal.toml](config/wgui/bars/terminal.toml): эмуляция терминала, протокол `AttachServer` и `lcli` остаются в `Terminal-wgui` и `CLI`.

## Граница

Слой — инфраструктурные пакеты. Зависит от **CLI** (`CLI/socket`), **Wgui** (реестр панелей) и **Terminal-wgui** (`Terminal-wgui::Terminal` как базовая терминальная подсистема `Wgui`, действие `open`) и **Lattice**. `CLI` и `Terminal-wgui` о `CLI-wgui` не знают.

Экспорт на узле `CLI-wgui`:
- действие `open(path, group, window)` — открывает терминальную панель с `lcli --path <path> --socket <CLI/socket>` и начальным заголовком `CLI: <path>` в указанной группе и окне; возвращает имя созданной панели.

## Сборка

```sh
xmake build -y CLI-wgui
```
