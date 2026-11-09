# Wgui

Инфраструктурный пакет веб-интерфейса: окно Electron с рабочим пространством на Vue и Dockview
и сервер, через который панели видят дерево и экспорты runtime.

## Граница

Слой — инфраструктурные пакеты. Зависит от **StdIo** (формат JSON, чтение `composition.toml`) и Lattice; Shell, Graphics и
симуляцию не знает. Композиция — в `compose.cpp`, реализация — обычный C++. Сторонние библиотеки: IXWebSocket
и nlohmann/json. Экспорты `bridge`: параметры `tick_ms` и `peak_ms` — длительность обслуживания
клиентов на host-потоке, последнего тика и самого долгого за секунду.

```cpp
void Workspace::run(const std::function<void()>& idle); // Запускает Electron и ждёт его; завершается с закрытием окна.
void Workspace::requestStop() noexcept;                 // Любой поток: закрыть окно и выйти из run.
void Bridge::tick();                                    // Host-поток, в maintain: запросы и подписки клиентов.
```

## Устройство

```text
Wgui [service]        Workspace: процесс Electron
└── Bridge:bridge     запросы и подписки на host-потоке; params tick_ms, peak_ms
electron/main.cjs     главный процесс Electron: страницы по схеме wgui://, только свои файлы
web/                  Vue и Dockview: client.js — связь, panels/ — дерево и инспектор, style.css — тема
wgui/platform/        запуск процесса и поиск файлов на каждой ОС
```

Как сервис работает Wgui, задаёт конфигурация: `Wgui = ["on", "host"]` завершает приложение с
закрытием окна (`packages/wgui/lattice.toml`), а `Wgui = "on"` оставляет runtime работать без
окна. Ресурсы ищутся рядом с исполняемым файлом, затем в исходном каталоге.

Electron берётся из `PATH` по именам `electron43` и `electron42`, это проверенные версии.
Другой исполняемый файл задаётся переменной `WGUI_ELECTRON`. Без подходящего Electron сервис
завершается ошибкой. Вывод Electron отброшен, чтобы не мешать CLI в том же терминале.

Группу панелей можно вынести в настоящее окно кнопкой в её заголовке; при закрытии окна панели
возвращаются в раскладку. Страницы отдаются по схеме `wgui://`, потому что Dockview переносит
панели только между окнами одного origin, а у `file://` его нет.

Что открыто при запуске, описывает `composition.toml`: `background` — панель на слое под остальными, `[[group]]` — группы
с необязательным краем (`edge`), размером и типом закладок (`tabs`: `standard`, `rail`, `segments`, `title`, `none`).
Без `background` сцена задаётся обычной группой. Пустой центр пропускает указатель к фону.

## Протокол

WebSocket на `127.0.0.1` на случайном порту. Подключение требует одноразовый токен в адресе
(`/?token=…`) и `Origin` страницы Wgui (`wgui://app`) или сервера разработки; адрес и токен Electron получает через окружение, страница —
через `location.hash`. Потоки сети только переносят текст, вся работа с деревом и экспортами идёт в
`Bridge::tick`. Клиент, переставший читать, отключается.

Запрос — JSON с номером: `{"req": 7, "op": "set", "id": 142, "value": 0.002}`, ответ —
`{"req": 7, "ok": true, "result": …}` или `{"req": 7, "ok": false, "error": {"code", "message", …}}`.

| `op` | Поля | Ответ |
| --- | --- | --- |
| `hello` | `protocol` | версия и снимок дерева |
| `tree` | — | снимок: `nodes` (с `status`), `pending`, `revision` |
| `node` | `id` | экспорты узла: значения, типы, правила, аргументы |
| `watch` / `unwatch` | `ids`, `hz` | — |
| `set` / `reset` | `id`, `value` | — или отказ с кодом параметра (`Type`, `Range`, `Choice`, `Length`, `Invalid`) |
| `invoke` | `id`, `args` | вывод действия: значения; типизированный вид — как `{"view": тип}` |

События без `req`: `{"event": "tree", "snapshot"}` при изменении дерева, статусов и `pending`;
`{"event": "values", "values": {id: значение}}` при изменении значений подписки. Значения
приводятся к типу параметра или аргумента, `glm`-векторы — массивы чисел.

Чтение и вызов экспортов объектов с `executeOn` ждут очередь владельца, как и в CLI.

## Сборка и запуск

Нужны Node.js 22.12+ и npm (только для сборки) и Electron: на Arch и CachyOS — `sudo pacman -S electron43`.

```sh
xmake f -y --lab_packages=stdio,wgui
xmake build -y Wgui
xmake build -y LatticeLab
./LatticeLab -c packages/wgui/lattice.toml
xmake build -y Wgui.tests && xmake run Wgui.tests
```

`Wgui.core` — реализация, `Wgui` — композиция, `Wgui.web` — сборка веб-части (`npm ci`,
`npm run build` при изменении исходников). Для работы над вёрсткой — `npm run dev` в
`packages/wgui/web`, адрес <http://127.0.0.1:4174>.

Запуск, панели, запись параметров, закрытие окна и остановка проверены на Linux (KDE Wayland, NVIDIA).
Адаптеры Windows и macOS написаны, но не запускались. Целевое устройство — [проект GUI](../../docs/ru/articles/GUI.md).
