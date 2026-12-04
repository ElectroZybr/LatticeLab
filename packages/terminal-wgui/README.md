# Terminal-wgui

Панель интерактивного системного терминала для Wgui на `@xterm/xterm` и кроссплатформенном PTY (`openpty` на Linux/macOS, ConPTY на Windows). В открытом терминале работает обычная оболочка ОС и любые консольные программы, включая подключение к `CLI` командой `lcli`.

## Граница

Слой — инфраструктурные пакеты. Зависит от **Wgui** (`Wgui.api` — `PanelView` и `TerminalStreamAPI`, `Wgui.web` — сборка веб-модуля) и Lattice. Пакеты `CLI` и `Theme` в `add_deps` не входят: `CLI` подключается через стандартную среду `$LATTICE_CLI` и `lcli`, а цвета и шрифт терминала синхронизируются с CSS-переменными `Theme` на стороне страницы.

```cpp
class PtySession final : public TerminalStreamAPI; // terminal-wgui/PtySession.hpp, цель Terminal-wgui.core: PTY-сессия с кольцевым буфером snapshot() и действием restart()
```

Узел `PanelView:Terminal-wgui::Terminal` объявляет панель `kind = "terminal"` (группа по умолчанию `activity`). На открытую панель Wgui создаёт дочерний узел `TerminalStreamAPI:terminal-<панель>` с реализацией `Terminal-wgui::Pty`:

- параметры: `shell`, `cwd`, `cols`, `rows`, `running`;
- действие: `restart` (перезапускает оболочку и сбрасывает буфер снимка).

При переносе панели в другое окно или вкладку узел `TerminalStreamAPI` сохраняет процесс оболочки и буфер вывода, а при удалении панели процесс корректно завершается.

## Сборка и тесты

```sh
xmake build -y Terminal-wgui Terminal-wgui.tests
xmake run Terminal-wgui.tests
```
