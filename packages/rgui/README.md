# Rgui — нативный GUI поверх RmlUi и WebGPU

Экспериментальный нативный GUI-пакет в одном C++-процессе с Lattice и общим `Wgpu::Device`: самостоятельная корневая ветка с host-сервисом (`Rgui::Host`), общим `ActionRouter`, мультиоконными узлами `Rgui::Window` (поверх слота `WindowAPI`, куда подставляется `Shell::Glfw` или любой другой бэкенд окна) и общим `Wgpu::Surface` из `libs/wgpu`.

```text
Rgui [Host service]
├── ActionRouter:router               общий роутер биндов
├── BindsLoader + FileVariants:binds  бинды из config/
└── Window:main                       Rgui::GuiWindow (может быть несколько окон)
    └── Slot<WindowAPI>:native        Shell::Glfw (сменный бэкенд окна)
        ├── GlfwKeyboard:keyboard     InputAPI → в общий router
        └── GlfwMouse:mouse           InputAPI → в общий router
```

## Граница

- Зависимости: `Actions.core` (роутер и загрузчик биндов), `Shell.api` (только заголовки `WindowAPI`/`WindowEvent`/`NativeWindow`, без линковки GLFW), `Wgpu` (`Device`, `Surface`), `Machine.wgpu`, `Lattice`, внешний пакет `rmlui 6.3`.
- Реализация в каталоге: `Rgui::Window` (`Rgui::GuiWindow`).
- Базовые пакеты симуляции, данных и 3D-рендера (`Graphics`) о `Rgui` не знают.

## Сборка и запуск

```sh
xmake build -y Wgpu Shell Rgui Rgui.tests
xmake run Rgui.tests
```

Запуск через отдельный профиль `user/rgui.yaml` (пакет `Shell` включён только как поставщик `Shell::Glfw`, без запуска старой однооконной ветки `Shell`; `Wgui` отключён):

```sh
cd build/release/linux/LatticeLab
./LatticeLab --user rgui
```
