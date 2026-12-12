# Rgui — нативный GUI поверх RmlUi и WebGPU

Нативный GUI работает в одном C++-процессе с Lattice и использует общий `Wgpu::Device`. `WindowManager` ведёт цикл окон, а корень `Rgui` владеет общими ресурсами интерфейса. Каждый `Rgui::Frame` рисует свой контекст RmlUi и монтирует выбранный `ViewAPI`.

```text
Rgui                                  общие ресурсы RmlUi и WebGPU
WindowManager [Host service]
└── ManagedWindow:main
    ├── Slot<WindowAPI>:native         WindowManager::Glfw
    └── Slot<FrameAPI>:frame           Rgui::Frame
        └── Slot<ViewAPI>:content     Rgui-dock::Dock или любой ViewAPI
```

## Граница

- `Rgui.api` (header-only): `ViewAPI.hpp` + shared `rmlui 6.3` — единственный контракт для панелей и композитора `Rgui-dock`.
- Зависимости `Rgui`: `WindowManager.api`, `Wgpu`, `Machine.wgpu`, `Lattice`, `rmlui 6.3` (shared).
- Реализации: `Rgui::Frame` (`FrameAPI`), `Rgui::Welcome` (`ViewAPI`), `Rgui::Group` (группа экспортов).
- Базовые пакеты симуляции, данных и `Graphics` о `Rgui` не знают.

## Сборка и запуск

```sh
xmake build -y
cd build/release/linux/LatticeLab
mkdir -p user
cp -n packages/rgui/native.yaml user/rgui-native.yaml
./LatticeLab --user rgui-native
```

Профиль `rgui-native` открывает дерево, сцену, инспектор и журнал. Правый клик по вкладке открывает команду **Move to new window**. В той же сессии **Return to workspace** возвращает вкладку и закрывает отдельное окно. `Serialization/save` сохраняет открытые окна вместе с раскладкой. `Rgui/screenshot <путь> [панель] [область]` снимает кадр из CLI.

## Документация для разработки

- [DESIGN.md](DESIGN.md) — целевое дерево, граф зависимостей, `Exports::alias` и ориентировочные контракты API
- [RULES.md](RULES.md) — жёсткие лимиты строк по подсистемам, прямые запреты и правила работы 3 агентов
- [TODO.md](TODO.md) — волновой план реализации (Волны 0–4, треки A / B / C, ворота синхронизации)
