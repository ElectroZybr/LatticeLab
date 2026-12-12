# Rgui — нативный GUI поверх RmlUi и WebGPU

Экспериментальный нативный GUI-пакет в одном C++-процессе с Lattice и общим `Wgpu::Device`: самостоятельная корневая ветка с host-сервисом (`Rgui::Host`), общим `ActionRouter`, мультиоконными узлами `Rgui::Window` (`Rgui::Stage` с опциональной шапкой `header` и слотом `content` под `Rgui::ViewAPI`), слотом окна `WindowAPI` (`Shell::Glfw` или любой другой бэкенд) и общим `Wgpu::Surface` из `libs/wgpu`.

```text
Rgui [Host service]
├── ActionRouter:router               общий роутер биндов
├── BindsLoader + FileVariants:binds  бинды из config/
└── Window:main                       Rgui::Stage (header: false по умолчанию)
    ├── Slot<WindowAPI>:native        Shell::Glfw (сменный бэкенд окна)
    │   ├── GlfwKeyboard:keyboard     InputAPI → в общий router
    │   └── GlfwMouse:mouse           InputAPI → в общий router
    └── Slot<ViewAPI>:content         Rgui::Welcome (без композитора) или Rgui-dock::Dock
```

## Граница

- `Rgui.api` (header-only): `ViewAPI.hpp` + shared `rmlui 6.3` — единственный контракт для панелей и композитора `Rgui-dock`.
- Зависимости `Rgui`: `Actions.core`, `Shell.api` (без линковки GLFW), `Wgpu` (`Device`, `Surface`), `Machine.wgpu`, `Lattice`, `rmlui 6.3` (shared).
- Реализации: `Rgui::Window` (`Rgui::Stage`), `Rgui::Welcome` (`Rgui::ViewAPI`).
- Базовые пакеты симуляции, данных и `Graphics` о `Rgui` не знают.

## Сборка и запуск

```sh
xmake build -y Rgui Rgui.tests Rgui-dock Rgui-dock.tests
xmake run Rgui.tests && xmake run Rgui-dock.tests
```

```sh
cd build/release/linux/LatticeLab
./LatticeLab --user rgui
```

## Документация для разработки

- [DESIGN.md](DESIGN.md) — целевое дерево, граф зависимостей, `Exports::alias` и ориентировочные контракты API
- [RULES.md](RULES.md) — жёсткие лимиты строк по подсистемам, прямые запреты и правила работы 3 агентов
- [TODO.md](TODO.md) — волновой план реализации (Волны 0–4, треки A / B / C, ворота синхронизации)
