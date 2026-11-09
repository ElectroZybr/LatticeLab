# Wgui

Инфраструктурный пакет веб-интерфейса: запускает окно Electron с рабочим пространством на
React и Dockview.

## Граница

Слой — инфраструктурные пакеты. Зависит только от **Lattice**; Shell, Graphics и симуляцию не
знает. Композиция — в `compose.cpp`, реализация — обычный C++ без runtime. Связи с деревом и
API для панелей других пакетов пока нет, панели живут только в веб-раскладке.

```cpp
void run(const std::function<void()>& idle); // Запускает Electron и ждёт его; завершается с закрытием окна.
void requestStop() noexcept;                 // Любой поток: закрыть окно и выйти из run.
```

## Устройство

```text
Wgui [service]        Workspace: процесс Electron
electron/main.cjs     главный процесс Electron: одно окно, только локальная страница
web/                  React и Dockview; сборка в web/dist
wgui/platform/        запуск процесса и поиск файлов на каждой ОС
```

Как сервис работает Wgui, задаёт конфигурация: `Wgui = ["on", "host"]` завершает приложение с
закрытием окна (`packages/wgui/lattice.toml`), а `Wgui = "on"` оставляет runtime работать без
окна. Ресурсы ищутся рядом с исполняемым файлом, затем в исходном каталоге.

Electron берётся из `PATH` по именам `electron43` и `electron42`, это проверенные версии.
Другой исполняемый файл задаётся переменной `WGUI_ELECTRON`. Без подходящего Electron сервис
завершается ошибкой. Вывод Electron отброшен, чтобы не мешать CLI в том же терминале.

## Сборка и запуск

Нужны Node.js 22.12+ и npm (только для сборки) и Electron: на Arch и CachyOS — `sudo pacman -S electron43`.

```sh
xmake f -y --lab_packages=wgui
xmake build -y Wgui
xmake build -y LatticeLab
./LatticeLab -c packages/wgui/lattice.toml
```

`Wgui.core` — реализация, `Wgui` — композиция, `Wgui.web` — сборка веб-части (`npm ci`,
`npm run build` при изменении исходников). Для работы над вёрсткой — `npm run dev` в
`packages/wgui/web`, адрес <http://127.0.0.1:4174>.

Запуск, панели, закрытие окна и остановка проверены на Linux (KDE Wayland, NVIDIA).
Адаптеры Windows и macOS написаны, но не запускались. Целевое устройство — [проект GUI](../../docs/ru/articles/GUI.md).
