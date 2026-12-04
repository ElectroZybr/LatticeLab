# Shell: окно приложения

Пакет приложения: бинды, окно с устройствами ввода, кадр окна (Graphics) и цикл окна как host-сервис. Окно, ввод и цикл — обычные классы (`Shell.core`).

```text
Shell [service]               WindowSystem
├── ActionRouter:router         роутер ввода и таблица биндов (`Lattice::Table`, действия `add`/`edit`/`remove`, `модуль Actions`)
├── BindsLoader:bindsLoader     → router, io (mount); action `load` (`модуль Actions`)
├── FileVariants:bindsVariants  загружает выбранный файл `Shell/binds` (`packages/shell/config/shell/binds/standard.toml`) и сохраняет пользовательские варианты
├── Slot<WindowAPI>:window      choice Shell::Glfw: GlfwWindow на самом слоте
│   ├── GlfwKeyboard:keyboard   клавиши — имена `code` W3C UI Events (KeyW, ControlLeft), модификаторы — `key` (Control)
│   └── GlfwMouse:mouse
└── Render:render               Graphics::WindowFrame: кадр окна — вьюпорт сцены Graphics, построенный под ней
```

Окна, устройства ввода и кадры `WindowSystem` получает в `configure` Shell (весь
поддерево, вместе с веткой рендера): новые устройства регистрируются в `ActionRouter`,
убранные снимаются. Там же роутеру назначается цель биндов: текущий
`Focus<InputTargetAPI>` ветки кадра, а пока он не выбран — узел самого кадра (`Render`,
его локальный `cursor`). Несколько кадров на один роутер пока не поддерживаются — ошибка. Цикл вызывает `idle` (обслуживание runtime), опрашивает окно, вызывает
`router.tick()` и `frame()` у всех `FrameAPI` (Render). Окно закрыто или `quit` — цикл выходит.

```toml
[Startup]
StdIo = "on"
WGPU = "on"
Shell = ["on", "host"]
```

```sh
xmake build Shell.tests && xmake run Shell.tests
```
