# Rgui — архитектура и контракты

Скелет нативного GUI поверх `RmlUi 6.3`, WebGPU и `Lattice`: граф зависимостей, целевое дерево runtime, форматы конфигурации, расширение ядра `Exports::alias` и ориентировочные C++ API-контракты.
Правила и жёсткие лимиты строк — в [RULES.md](RULES.md), волновой план для 3 агентов — в [TODO.md](TODO.md).

## 1. Граф зависимостей

Единая схема для нативного хоста (`WindowManager` + `Rgui`), альтернативного веб-хоста (`Wgui`) и общего ввода (`Actions`):

```text
libs/ (без runtime):
  Wgpu, Machine, Data, Transfer, Geometry, Tasks, Async, Json, Pty (вынос PtySession из Terminal-wgui)

packages/ (инфраструктурные пакеты):
  Actions         --> Lattice                       абстрактный ActionRouter (TSV-таблица) и InputAPI
  WindowManager   --> Actions, Lattice              единый нативный хост окон (бывший Shell: WindowSystem + Glfw + один WindowInput)
  Wgui            --> Actions, Json, Lattice        альтернативный Electron-хост (монтирует тот же /Actions, один PageInput)
  Theme, Units, ParamSettings, History, Serialization, Journal, Telemetry, Nodes, CLI, Graphics

  Rgui            --> WindowManager.api, Machine.wgpu, Wgpu, Lattice
                      цели: Rgui.api (header-only), Rgui.gpu (header-only), Rgui.core, Rgui
  Rgui-dock       --> Rgui.api, Lattice             композитор с вертушками и &-ссылками (без Wgpu/WindowManager)
  Graphics-rgui   --> Rgui.api, Rgui.gpu, Graphics.core, Wgpu, Lattice
  Lattice-rgui    --> Rgui.api, Rgui.ui, Lattice    (Theme/Units/ParamSettings/Serialization/History — по договорённости)
  Telemetry-rgui  --> Rgui.api, Rgui.gpu, Rgui.ui, Telemetry, Lattice
  Nodes-rgui      --> Rgui.api, Rgui.ui, Nodes, Lattice
  Journal-rgui    --> Rgui.api, Rgui.ui, Journal, Lattice
  Terminal-rgui   --> Rgui.api, Rgui.ui, Pty, Lattice
```

Ключевые свойства графа:
- `Rgui` не запускает собственный `ServiceLaunch::Host` и не дублирует `ActionRouter` — нативные окна и главный цикл ведёт `WindowManager`.
- `Rgui` зависит только от `WindowManager.api` (заголовки без GLFW).
- `Rgui-dock`, `Lattice-rgui`, `Nodes-rgui`, `Journal-rgui` и `Terminal-rgui` не тянут `Wgpu` и `WindowManager`.
- Отдельного `.so`-пакета `CLI-rgui` нет: запуск `lcli` задаётся пунктом меню/действия в конфиге через `Exports::alias` на `Terminal-rgui` и `&/CLI/socket`.

## 2. Целевое дерево runtime

```text
Root
├── StdIo / config (Serialization)          конфиг, TSV-таблицы, варианты, overrides/revert
├── Theme                                   font, font_mono, font_size, scale, palette, style, snippets
├── Units                                   prefixes, units (TSV), system
├── ParamSettings                           resolve(target), Editor:*
├── History                                 Stack:*
├── Journal                                 таблица сообщений, markRead, clear
├── Nodes/self                              cpu0, gpu0 (Machine::GpuDevice)
├── ClassicMD::Universe1 [service]          симуляция
├── Graphics::main                          Scene, Camera:*, Light:*, Spheres, Walls, controller
├── Telemetry                               каналы и буферы показателей
├── CLI [service]                           socket, AttachServer
│
├── Actions                                 общий обработчик ввода (и для WindowManager/Rgui, и для Wgui)
│   └── ActionRouter:binds                  Lattice::Table (Verb | Triggers | Mode | Op | Delta) ← TSV
│
├── Rgui                                    общие ресурсы UI (НЕ host-сервис)
│   ├── Runtime:runtime                     WgpuRenderer + RmlSession + ExternalTextureAPI + ThemeSync
│   ├── LocaleCatalog:locale                param selected, action reload
│   ├── IconCatalog:icons                   action reload
│   └── actions/params                      selected, selected_path, show_panel, open_panel, close_panel, screenshot
│
└── WindowManager [Host service]            единый нативный хост окон (WindowSystem + один общий WindowInput)
    ├── Window:main                         position, size, state, decorated=false; minimize, maximized, close
    │   ├── Slot<WindowAPI>:native          WindowManager::Glfw (только окно + takeEvents, без Keyboard/Mouse)
    │   └── Slot<FrameAPI>:frame            Rgui::Stage (или Graphics::WindowFrame без GUI)
    │       ├── ExportGroup:bar             [allowAliases] чисто кастомная шапка окна (left / center / right)
    │       │   ├── ExportGroup:left        file, view, tools (подгруппы-меню)
    │       │   ├── ExportGroup:center      Slot<ViewAPI>:search (Lattice-rgui::TreeSearch)
    │       │   └── ExportGroup:right       undo, redo, minimize, maximized, close
    │       ├── ExportGroup:context         контекстные меню ПКМ (editable, tab, node, param — те же алиасы)
    │       └── Slot<Rgui::ViewAPI>:content Rgui-dock::Dock (или любой ViewAPI напрямую)
    │           ├── Group:navigation        left=0, top=0, right=0.22, bottom=1, tabs="title", active="tree"
    │           │   └── Panel:tree          title, Slot<ViewAPI>:view = Lattice-rgui::Tree
    │           ├── Group:scene             left=&../Group:navigation/right, top=0, right=1, bottom=0.72
    │           │   └── Panel:scene-1       view = Graphics-rgui::Scene (→ Viewport под Graphics::main)
    │           └── Group:activity          left=&../Group:navigation/right, top=&../Group:scene/bottom, ...
    │               ├── Panel:inspector     view = Lattice-rgui::Inspector
    │               ├── Panel:terminal-1    view = Terminal-rgui::Terminal (→ PtySession)
    │               └── Panel:journal       view = Journal-rgui::Messages
    └── Window:popout-1                     создаётся по WindowManager/new_window или выносом вкладки
        ├── Slot<WindowAPI>:native          WindowManager::Glfw
        └── Slot<FrameAPI>:frame            Rgui::Stage
            └── Slot<Rgui::ViewAPI>:content Rgui-dock::Dock
                └── Group:float-1
                    └── Panel:plot-1        view = Telemetry-rgui::Plot (перенесена без пересоздания узла)
```

Если в `Startup.toml` вместо `WindowManager + Rgui` включён `Wgui`, он запускается как `ServiceLaunch::Worker` с выходом по закрытию окна и точно так же регистрирует свой один `PageInput` в `/Actions/binds`.

## 3. Конфигурация (только штатная `Serialization` + TSV)

Никаких отдельных DSL поверх `DocumentIO`:

### Бинды (`ActionRouter` как `Lattice::Table` ← `.tsv`)

```toml
# ориентировочно (config/Actions.toml)
[Actions]
binds = "config/actions/standard.tsv"
```

```tsv
# ориентировочно (config/actions/standard.tsv)
verb	triggers	mode	op	delta
quit	Mod+KeyQ	press	action	0
undo	Mod+KeyZ	press	action	0
redo	Mod+Shift+KeyZ	press	action	0
forward	KeyW	hold	action	0
look	MouseDelta+MouseLeft	press	axis2	0
pan	MouseDelta+MouseMiddle	press	axis2	0
zoom	MouseWheel	press	axis	0
cursor	MousePos	press	axis2	0
```

`BindsLoader` удаляется: `Serialization` сам загружает `.tsv` (или массив `.tsv` от пакетов), сохраняет по-ячеечные переопределения по ключу `verb` и откатывает строки.

### Пресеты раскладки (штатные варианты разделов `Serialization`)

`FileVariants:layout` и самописный `Layout.cpp` не нужны: пресеты `config/workspace/{standard,wide,dual-monitor}.toml` — обычные варианты раздела дерева:

```toml
# ориентировочно (config/workspace/standard.toml)
[WindowManager.Window.main.frame.content.Group.navigation]
left = 0.0
top = 0.0
right = 0.22
bottom = 1.0
tabs = "title"
active = "tree"
Panel.tree.view = "Lattice-rgui::Tree"

[WindowManager.Window.main.frame.content.Group.scene]
left = "&../Group:navigation/right"
top = 0.0
right = 1.0
bottom = 0.72
active = "scene-1"
Panel.scene-1.view = "Graphics-rgui::Scene"
```

Выбор варианта, `saveVariant` и `revert` приходят от `Serialization`. Если при смене варианта исчезла группа с пользовательской вкладкой, `Dock` переносит осиротевшую `Panel` в первую живую группу.

### Меню, шапки и контекстные меню (`ExportGroup` + `Exports::alias`)

В Lattice экспорт всегда лист, а вложенность выражается деревом узлов. Поэтому один предельно простой узел-контейнер **`ExportGroup`** (`struct ExportGroup {};` с флагом `allowAliases()`) допускает внутри себя:
1. **экспорты-алиасы** (`Action`, `bool`, `choices`, числа);
2. **вложенные `ExportGroup`** (подменю любой глубины);
3. **обычные дочерние `ViewAPI`-компоненты** (например, виджет поиска `TreeSearch` или сложный контрол прямо в шапке или выпадающем меню).

Один этот примитив + один общий рендерер закрывают сразу **4 задачи**: главное меню окна, шапки панелей, контекстные меню (ПКМ) и пользовательские панели быстрого доступа. Внешний вид задаёт только владелец отображения + RCSS.

```toml
# ориентировочно (config/rgui/menu.toml)
[WindowManager.Window.main]
decorated = false

[WindowManager.Window.main.frame]
header = true

[WindowManager.Window.main.frame.ExportGroup.bar.ExportGroup.left.ExportGroup.file]
save = "&/StdIo/config/save"
quit = "&/WindowManager/quit"

[WindowManager.Window.main.frame.ExportGroup.bar.ExportGroup.left.ExportGroup.view.ExportGroup.appearance]
palette = "&/Theme/palette"
style = "&/Theme/style/selected"

[WindowManager.Window.main.frame.ExportGroup.bar.ExportGroup.left.ExportGroup.tools]
cli = ["&/Rgui/open_panel", "terminal"]

[WindowManager.Window.main.frame.ExportGroup.bar.ExportGroup.right]
undo = "&/History/undo"
redo = "&/History/redo"
minimize = "&../../../../minimize"
maximized = "&../../../../maximized"
close = "&../../../../close"

[WindowManager.Window.main.frame.ExportGroup.context.ExportGroup.tab]
close = "&/Rgui/close_panel"
```

Никакой UI-метаинформации (`zone`, `order`, `icon`, `tone`) на самих экспортах нет:
- зона шапки задаётся вложением в `ExportGroup:left` / `center` / `right` (в RCSS — `display: flex; justify-content: space-between;`);
- порядок элементов совпадает с порядком в дереве Lattice;
- иконка подтягивается по имени/алиасу через `IconCatalog`;
- акцент/тон (`danger` у кнопки закрытия) задаётся RCSS-селектором по имени (`[data-name="close"]:hover`).

Окна по умолчанию идут без системных декораций (`decorated = false`, чисто кастомная шапка в стиле темы). Кнопка `Window::close` работает прямым неблокирующим путём (`requestClose()` с аварийным выходом при зависшем shutdown).

Как рендерер отображает элементы `ExportGroup`:
- `Action` → кнопка / пункт меню (хоткей подтягивается из `/Actions/binds`);
- `bool` без `choices` → переключатель;
- `string` с `choices` → подменю выбора / `Select`;
- число → `NumberDrag` / слайдер;
- дочерний `ExportGroup` → каскадное подменю / группа;
- дочерний `ViewAPI` → встроенный компонент прямо в строке/меню;
- подпись → алиас/путь экспорта через `LocaleCatalog`.

## 4. Спецификация `Exports::alias` (ядро `../Lattice` + `Serialization`)

- **`../Lattice/kernel/ExportTypes.hpp`:**
  - `bool alias = false;` в `struct Export` (в свободном байте выравнивания, `sizeof(Export)` не растёт).
  - Опционально `std::vector<Value> boundArgs;` в `struct ExportLink` для действий с предзаполненными аргументами.
- **`../Lattice/kernel/Exports.hpp`, `ExportsView.hpp`, `Composition.hpp`:**
  - Флаг `allowAliases` на узле (`node.allowAliases()`): динамические алиасы разрешены только на узлах-контейнерах; на обычных узлах неизвестный ключ в конфиге по-прежнему даёт предупреждение.
  - `ExportsView::addAlias(NodeId owner, std::string_view name, std::string_view targetPath, std::span<const Value> boundArgs = {})` и `removeAlias(ExportId)`.
  - Если цель ещё не собрана, создаётся ожидающий (broken) алиас, который досвязывается после сборки остальных веток.
  - Все методы `Exports`/`ExportsView` (`kind`, `value`, `set`, `rules`, `unit`, `locked`, `invoke`, `argumentTypes/Names`) при `entry.alias` (`[[unlikely]]`) проксируют в `ExportLink::target` с защитой от циклов (0 нс на hot-path обычных `SetDirect`/`Invoke`, проверяется `Lattice.bench Exports`).
- **`packages/serialization`:**
  - В `Serializer::visit`: если ключ не найден, но `exports.allowsAliases(owner)` и значение — `"&/путь"` (или `["&/путь", args...]`), вызывается `addAlias` (при отсутствующей цели — в очередь `scope.links`).
  - Сохранение пишет `"&/путь"`, смена варианта снимает алиасы прежнего варианта и добавляет новые.

## 5. Ориентировочные C++ API-контракты

### A. `WindowManager` — единый `WindowInput` (`packages/window-manager/window-manager/WindowInput.hpp`)

```cpp
// ориентировочно
class WindowInput final : public InputAPI {
public:
    void beginFrame();                  // сбросить MouseDelta, MouseWheel, pressed/released
    void push(const WindowEvent& ev);   // W3C code → TriggerState; Focus(false) → releaseAll()
    void releaseAll();
};
```

`Actions` остаётся полностью абстрактным (`InputAPI`/`ActionRouter`, без понятий окон, мыши и клавиш). Каждый хост держит **один** адаптер на все свои окна (`WindowInput` в `WindowManager`, `PageInput` в `Wgui`), что устраняет per-window `GlfwKeyboard`/`GlfwMouse` и баг суммирования `MousePos` двух окон. Внешние устройства (геймпад, SpaceMouse) подключаются отдельными пакетами `InputAPI`.

### B. `WindowManager.api` (`WindowAPI.hpp`, `FrameAPI.hpp`)

```cpp
// ориентировочно
struct InputCapture {
    bool keyboard = false;
    bool pointer = false;
    bool blocks(const WindowEvent& ev) const noexcept;
};

class WindowAPI {
public:
    virtual ~WindowAPI() = default;
    virtual bool shouldClose() const = 0;
    virtual void requestClose() = 0;
    virtual void pollEvents() = 0;
    virtual std::vector<WindowEvent> takeEvents() { return {}; }
    virtual bool focused() const { return false; }

    virtual glm::vec2 windowPosition() const { return {}; }
    virtual void setWindowPosition(glm::vec2) {}
    virtual glm::vec2 windowSize() const = 0;
    virtual void setWindowSize(glm::vec2) {}
    virtual glm::vec2 framebufferSize() const = 0;
    virtual float contentScale() const = 0;
    virtual bool maximized() const { return false; }
    virtual void setMaximized(bool) {}
    virtual bool fullscreen() const { return false; }
    virtual void setFullscreen(bool) {}
    virtual void minimize() {}
    virtual void setDecorated(bool) {}
    virtual void startSystemMove() {}
    virtual void startSystemResize(WindowEdge) {}

    virtual NativeWindow native() const = 0;
    virtual void setTitle(std::string_view) = 0;
    virtual void setCursor(WindowCursor) {}
    virtual void setPointerLock(bool) {}
    virtual std::string clipboardText() const { return {}; }
    virtual void setClipboardText(std::string_view) {}
    virtual std::optional<std::filesystem::path> openFileDialog(const FileDialogOptions&) { return {}; }
    virtual std::optional<std::filesystem::path> saveFileDialog(const FileDialogOptions&) { return {}; }
};

class FrameAPI {
public:
    virtual ~FrameAPI() = default;
    virtual InputCapture processEvents(std::span<const WindowEvent> events) { (void)events; return {}; }
    virtual void frame(float dt) = 0;
};
```

Единый цикл в `WindowManager::WindowSystem::run()`:
```cpp
// ориентировочно
input_.beginFrame();
for (auto& win : windows_) {
    if (win.native->shouldClose()) continue;
    win.native->pollEvents();
    const auto events = win.native->takeEvents();
    const InputCapture eaten = win.frame ? win.frame->processEvents(events) : InputCapture{};
    if (win.native->focused()) {
        for (const auto& ev : events)
            if (!eaten.blocks(ev)) input_.push(ev);
    }
}
router_.tick();
for (auto& win : windows_)
    if (win.frame && !win.native->shouldClose()) win.frame->frame(dt);
```

### C. `Rgui.api` (`ViewAPI.hpp`)

```cpp
// ориентировочно
namespace Rgui {

struct ContextMenuItem {
    std::string label;
    std::string shortcut;
    std::function<void()> onSelect;
    bool disabled = false;
    bool separator = false;
};

struct UnderlayRegion {
    glm::uvec2 fullSize{};   // полный размер окна в физических пикселях
    glm::uvec2 offset{};     // смещение видимого bbox пустот
    glm::uvec2 size{};       // размер видимого bbox (0,0 = фон не виден)
    bool opaquePanels = true;
};

class PanelHost {
public:
    virtual ~PanelHost() = default;
    virtual void setTitle(std::string_view title) = 0;
    virtual void setStatus(std::string_view status) = 0;
    virtual void openContextMenu(glm::vec2 pos, Lattice::NodeId exportGroup) = 0;
    virtual void openContextMenu(glm::vec2 pos, std::span<const ContextMenuItem> items) = 0;
    virtual void requestRedraw() = 0;
};

class ViewAPI {
public:
    virtual ~ViewAPI() = default;
    virtual std::string_view title() const { return {}; }
    virtual std::string_view icon() const { return {}; }
    virtual std::filesystem::path stylesheet() const { return {}; }

    virtual void mount(Rml::Element& container, PanelHost& host) = 0;
    virtual void unmount() = 0;
    virtual void update(float dt) { (void)dt; }
    virtual bool needsRedraw() const { return false; }
};

class FloatingViewAPI : public ViewAPI {
public:
    virtual std::string_view anchor() const { return "bottom-right"; }
    virtual bool visible() const = 0;
};

} // namespace Rgui
```

### D. `Rgui.gpu` (`ExternalTextureAPI.hpp`)

```cpp
// ориентировочно
namespace Rgui {

enum class AlphaMode : uint8_t { Premultiplied, Straight, Opaque };

class ExternalTextureAPI {
public:
    virtual ~ExternalTextureAPI() = default;
    virtual Rml::TextureHandle registerTexture(WGPUTextureView view, uint32_t width, uint32_t height,
                                               AlphaMode alpha = AlphaMode::Opaque) = 0;
    virtual void updateTexture(Rml::TextureHandle handle, WGPUTextureView view, uint32_t width, uint32_t height) = 0;
    virtual void unregisterTexture(Rml::TextureHandle handle) = 0;
};

} // namespace Rgui
```

Единый путь для `Graphics-rgui` (как для вкладки `scene`, так и для `underlay` под пустотами `Rgui-dock`): `Graphics::Render` → `TextureTarget` → `ExternalTextureAPI` → элемент RmlUi (0 копий, работают `backdrop-filter: blur` и `Rgui/screenshot`).

**Оптимизация обрезанного `underlay`:** если панели непрозрачные (`opaquePanels == true`), `Rgui-dock` отдаёт в `UnderlayRegion` объединяющий прямоугольник (bbox) видимых пустот `{fullSize, offset, size}`:
- пустот нет (`size == {0, 0}`) → фоновая сцена вообще не рендерится;
- панели прозрачные или с `backdrop-filter: blur` → `offset = {0, 0}`, `size = fullSize`;
- панели непрозрачные → `Graphics-rgui` выделяет `TextureTarget` строго размера `size` и передаёт `cropRect` (`offset`, `size` относительно `fullSize`) в `Graphics::Viewport` (2D sub-frustum сдвиг проекции, ~10 строк): скрытые пиксели не рендерятся, при ресайзе панелей сцена не дёргается, а сам `Viewport::cropRect` переиспользуется и для тайлового распределённого рендера.

### E. `Rgui.ui`, темы и каталоги

- **Никаких зеркал дерева:** контролы (`ParamField`, `TableView`, `VirtualTree`) читают и пишут напрямую через `TreeView`, `ExportsView` и `Lattice::Table`; подписка хранит только dirty-флаг.
- **Таблицы:** виртуализированный пул обычных RmlUi-строк поверх `Lattice::Table`, со штатными RCSS-стилями и теми же редакторами ячеек, что и для обычных экспортов.
- **Темы (`ThemeSync`):** производные цвета `ThemeTokens` считаются один раз в C++ из `TextTheme`, исходники `.css` кэшируются в памяти (без парсинга `color-mix()` и перечитывания диска), скомпилированный `StyleSheetContainer` разделяется между всеми `Stage`.
- **Каталоги (`LocaleCatalog`, `IconCatalog`):** загрузка на старте + явные действия `reload_*`, никакого `poll()` файловой системы в цикле кадров.
