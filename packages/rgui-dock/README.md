# Rgui-dock — опциональный C++-композитор для Rgui

Отдельный пакет-композитор поверх `Rgui.api` (`Rgui::ViewAPI`): без него `Rgui` работает в режиме одного окна с одной `ViewAPI`, а с ним в `Window/content` подключается `Rgui-dock::Dock` с группами, вкладками и перетаскиванием границ.

```text
Rgui/Window:main/content              Rgui-dock::Dock (ViewAPI)
├── Group:navigation                  left/top/right/bottom, tabs="title"
│   └── Panel:explorer                Slot<ViewAPI>:view
├── Group:workspace                   left=&../Group:navigation/right, tabs="standard"
│   ├── Panel:welcome                 view = Rgui::Welcome
│   └── Panel:scene                   view = Rgui-dock::Placeholder
└── Group:activity                    left=&../Group:navigation/right, top=&../Group:workspace/bottom
    └── Panel:output                  view = Rgui-dock::Placeholder
```

## Граница

- Зависимости: `Rgui.api` (только заголовок `ViewAPI.hpp` + shared `rmlui 6.3`), `Lattice`.
- Реализации: `Rgui-dock::Dock` (`ViewAPI`), `Rgui-dock::Placeholder` (`ViewAPI`), `Rgui-dock::Group`, `Rgui-dock::Panel`.
- Контекстное меню вкладки использует действия `WindowManager` для открытия и закрытия отдельного окна. При выносе и возврате Lattice перемещает тот же узел `Panel` вместе с его `ViewAPI`.
- Не зависит от `Wgpu`, `Shell`, `Graphics` и `Wgui`.

## Сборка и тесты

```sh
xmake build -y Rgui Rgui-dock Rgui-dock.tests
xmake run Rgui-dock.tests
```
