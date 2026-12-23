# Изменения

Правила — [Версии](docs/ru/Versioning.md). Пометки: **сломано**, **добавлено**, **исправлено**.

## Не выпущено

- **сломано** Развязаны `Compute`, `ClassicMD` и `Graphics` с минимальными контрактами без клея: пакет-сервис `Compute` (`packages/compute`, поглотил `packages/scheduler`) — чистый исполнитель и планировщик (`ComputeAPI : KernelRegistry` + RAII `ProgramHandle`, полиморфный слот `PolicyAPI` `Manual`/`HEFT`, единая ленивая синхронизация `Data::Uniform`/`Data::Array`, авторебалансировка таблиц `PartitionPolicy::Rebalance`, снимки `functions`/`placement`/`ops`/`edges`/`model` без `RunState`/`beforeStep`/`onPrepare`/`published`); `Graphics` полностью отвязан от `Compute` (`Spheres` монтирует `Data::PublishedSource` и владеет своими `Data::FieldInput`, `Walls`/`BoundaryMesher` читают lock-free `Geometry::ShapeSourceAPI` напрямую без `ShapePublisher`/`ParticleSource`); чистые модели (`Integrators::{Verlet,Kdk}`, `Boundaries::{Domain,WallLaws}`, `ForceFields::LennardJonesForce`) отделены от бэкендов `*-cpu`/`*-wgpu` (`Register.hpp` без `#ifdef *_SHADERS`), а единый пакет `ClassicMD` владеет циклом `Tasks::Loop`, `sim_time`, `AtomData` и `Data::PublishedSource` на корневом узле.
- **сломано** `libs/boundaries` переведён на `Compute` с зеркальной раскладкой `Boundaries` / `Boundaries.cpu` / `Boundaries.wgpu` поверх `Data::Array` (удалены `Stages`, `Surfaces`, `BoundarySource`, `BoundaryPublisher`, `GeometrySource.hpp`, `forNear`, `Compute::UnwrapView` и ручные `Compute::ViewTraits`), добавлены span-перегрузки `Geometry::Field::{evaluate,normals}`, интеграция `Data::Array<T>` и `Owner::view` в `Compute`, обнуление неинициализированного хвоста в `Compute::Detail::readFloatSnapshot`, `ShaderSpec::constants` (`std::vector`) и `WgpuPass::partInfo`; в `libs/boundaries` и `libs/integrators` сигнатуры сведены в `Signature.hpp`, `Boundaries.wgpu`, `Boundaries::Cpu::Wrap` и `Integrators.wgpu` переведены в header-only, удалён слой `register*` (прямая привязка через `.impl(...)`) и `#ifdef`-утечки AVX2.
- **сломано** `libs/integrators` переведён на `Compute` с зеркальной раскладкой `Integrators` / `Integrators.cpu` / `Integrators.wgpu` и раздельными файлами (`StepParams.hpp`, `Verlet.{hpp,cpp}`, `Kdk.{hpp,cpp}`): удалены `StageModelAPI`, `Cpu::KernelAPI`, `Wgpu::KernelAPI`, `particles_.mobile`, обнуление `Force` и зависимости от `Parallel`/`Lattice::PipelineAPI`; добавлены `AVX2`-ядра, паритет `scalar`/`avx2`/`wgpu`/гибрид `cpu0 → gpu0` и бенчи `Integrators.bench` (Verlet и KDK).

- **добавлено** В `Compute` добавлены `All<T>`, редукции `Sum`/`Min`/`Max` (включая `Data::Uniform` и `FillF32.wgsl`/`ReduceF32.wgsl` со строгой проверкой `f32`), `Flow::every`, пересборка при смене топологии и `Compute::{Cpu,Wgpu}::{packField,unpackField}` (`GatherRows.wgsl`/`AppendRows.wgsl`); в `Data` добавлены `Tensor`, `CSR`, `Exchange`, `SendLists`, `FieldPacket`, `SlicePacket` и по-польное `Table::fieldMeta`; бэкендные представления унифицированы как `Data::{Cpu,Wgpu}::{Array,Field,Tensor,CSR,SendLists,FieldPacket}` (без суффикса `View`, с честной `const`-корректностью); устранены замечания независимого ревью (гонка `outMeta`, `Write`/`Reduce` через `target`, `StepGuard`, `Runtime::alive_`, динамическое uniform-кольцо, `size_bytes`/`dataBytes` привязки WGPU, выравнивание `FieldPacket`, проверки границ и `FieldSchema::Header`).
- **добавлено** Автономная библиотека `Compute` (`compute/`, `compute-cpu/`, `compute-wgpu/`: `Runtime`, `Function`/`Flow`/`Compiled`, `CpuPass`/`WgpuPass`, `verifyBackendParity`, `benchBackends`), `Transfer::Versions::acquireInPlace`, `Data::Buffer`/`Data::Uniform<T>`/`PartMeta`/однородный доступ `FieldView`, `Wgpu::ShaderSpec` и dynamic uniform offsets; `Transfer`, `Data` и `Compute` переведены на зеркальную раскладку `<name>/` + `<name>-cpu/` + `<name>-wgpu/`, из `Data` и `Parallel` удалены устаревшие `CSR`/`Tensor`/`Region`/`Access`.
- **добавлено** Конфигурации по умолчанию: [config/Universe.toml](config/Universe.toml) (`[ClassicMD.Universe1]`), [config/Telemetry.toml](config/Telemetry.toml) (`[Telemetry.Series.fps]` на `/Wgui/FrameSourceAPI:main/fps`) и раскладка [config/wgui/layout/standard.toml](config/wgui/layout/standard.toml) (с переносом `Package` в `context`).
- **исправлено** Регрессии `Wgui` после перехода на `ServiceLaunch::Worker` и `@lattice/sdk` (тип узла `Wgui` в `ScenePanel`, гонка открытия каналов в `LatticeClient`, статические импорты CSS `xterm`/`uPlot`, анимация сворачивания панелей, затухание полосы прокрутки и клик/наведение мышью в `TableView`).
- **сломано** Удалена секция `[Startup]`: провайдеры интерфейсов лишены пустых `compose()`, пакеты с `Package::autoStart = true` запускаются автоматически в порядке зависимостей по `[Packages]`, а `ClassicMD` и `Graphics` (`.autoStart = false`) создают ветки только из явных именованных секций дерева (`[ClassicMD.Universe1]` в `config/Universe.toml`, `[Graphics.main]` в `config/Scene.toml` или профиль пользователя).
- **сломано** `PackageHost` переведён на плоский `FileSet` (`Packages.<id>` в `Startup.toml` и профилях вместо `Packages.Package.<id>.enabled`), `Wgui` переведён на `ServiceLaunch::Worker` с выходом по закрытию окна, а `PackagesPanel` в `Lattice-wgui` и `Lattice-rgui` переведены на отложенный каскад `Apply`/`Cancel`.
- **добавлено** Профиль `rgui-native` с живой 3D-сценой, деревом, инспектором и журналом. Контекстное меню переносит ту же вкладку между окнами, а сохранённый профиль восстанавливает расположение вкладок при запуске.
- **добавлено** Строгий TypeScript Panel SDK (`wgui`: `useNode`/`useChild`/`useNodes`/`useParam`/`useAction`/`useTable`/`usePanel`/`useSelection`/`useCssTheme`/`useTerminalStream`/`useDataStream`, общие `<ParamField>`, `<ActionButton>`, `<TableView>`, `<ChartView>` на `uPlot`, `<GraphView>` на `cytoscape`, `<NodePicker>`), все 6 адаптеров `*-wgui` переведены на SDK и TS (`≤ 200` строк), убраны `customOp` выбора и раскладки (`Wgui/selected`, действия `Wgui/*`, `set` с `source`/`&path`), дедуплицированы стили панелей и `App.vue` разбит на модули `src/shell/*.ts` (`≤ 250` строк).
- **сломано** `FileVariants` переведён на самоэкспортируемый узел (`Lattice::exportFileVariants`: параметры `selected` и `path` живут на самом дочернем узле `Theme/style`, `Wgui/layout`, `Wgui/binds`, `CLI/binds`, `Shell/binds` вместо скрытой инъекции экспортов в родителя и `snapshot.styleFile`), сниппеты перенесены из `config/themes/snippets/` (и `user/config/themes/snippets/`) на узел `Theme/snippets` (`config/theme/snippets/`, `user/config/theme/snippets/`) в меню «Вид → Оформление», а `glass.css` перенесён из стилей в сниппеты, чтобы комбинироваться с любым стилем интерфейса.
- **добавлено** Множественный файловый выбор `Lattice::FileSet` (`Lattice::exportFileSet` с `bool`-флажками по найденным файлам и массивом `paths`, индексируемый `Serialization` по слоям пакетов, проекта и пользователя) для `Theme/snippets`, а также CSS-сниппеты `panel-gaps`, `hover-tab-close` и `no-animations`; `Wgui` (`theme.js`, `main.cjs`) читает пути активных CSS напрямую из параметров `Theme/style/path` и `Theme/snippets/paths`.
- **сломано** Удалён `dockview-vue` и его обвязки (`areaDock.js`, `dockGrid.js`, `popout.js`, `AreaLayer.vue`, `vendor.css`), удалено неиспользуемое поле `Window.reference`; потоковые механизмы `Wgui` (`frame`/`data`/`terminal`) унифицированы на единый бинарный `Channel` (`channelOpen`/`channelSend`/`channelAck`/`channelClose`, без base64).
- **добавлено** Протокол примитивов `Wgui::Protocol` (без зависимостей от GUI), выделен домен раскладки `Wgui::WorkspaceLayout`, `Wgui::Inspector` переведён на `Lattice::Value` без `nlohmann::json`; добавлены независимые TypeScript-пакеты `@lattice/sdk` (`packages/wgui/web/packages/lattice-sdk`) и композитор `panes` (`packages/wgui/web/packages/panes`, `WorkspaceStage.vue`).
- **исправлено** Устранены фризы при живом редактировании палитры в `TerminalPanel.vue` и `TopologyPanel.vue` (скрытые вкладки не пересчитывают стили, видимость берётся из `ResizeObserver` без принудительного reflow, убраны `xterm._measure` при смене цвета и GPU readback `getImageData`, добавлена скрытая проба CSS и leading+trailing throttle 100 мс): медианный кадр упал с `79.9 мс` до `13.4 мс` (среднее с `60.56 мс` до `18.95 мс`), `RunMicrotasks` — с `1945.79 мс` до `30.80 мс`, `UpdateLayoutTree` — с `1314.62 мс` до `139.29 мс`.
- **сломано** Пакеты (`Actions`, `Theme`, `Shell`, `CLI`, `Nodes`, `Serialization`, `Wgui`) отвязаны от `StdIo.core`/`StdIo.api` и переведены на заголовочные контракты `Lattice::DocumentIO`/`Lattice::FileVariants` и header-only `libs/json` (`Json::toJson`/`valueFromJson`); удалён `LoaderAPI`, `toml++`/`yaml-cpp` скрыты внутри `StdIo.core`.
- **исправлено** `Capture` переведён на `mount<Graphics::Camera>`/`mount<Graphics::Viewport>` и `StrictGate` в `Graphics` без прямого `NodeSystem`; удалены реэкспорт-шимы `boundaries` (`Geometry` подключается напрямую).
- **исправлено** Этап 4 завершения рефакторинга (`Lattice` + `LatticeLab`): на уровне ядра закрыт публичный доступ `.runtime()` у `Ref`/`Slot` (для метаинфраструктуры выделен явный заголовок `<Lattice/kernel/MetaAccess.hpp>`), развязаны заголовочные утечки в `Composition.hpp` и `NodeViews.hpp` (лёгкие `ExportsView.hpp` и `ExportTypes.hpp`, непрозрачный мост `CompositionBridge`, `LatticeLab` отвязан от `Lattice/Lattice.hpp`), удалён `Exports::markChanged`, исправлен порядок `NodeOps::maintain()` (`reconfigure()` до `maintainObjects()`, что убрало обходной `policySlot.get()` в `Scheduler`), поддержаны `() const noexcept` геттеры в `ObjectBuild::param` (упрощены композиции `ClassicMD`, `Units`, `CLI`, `History`), а оставшиеся платформенные `#ifdef _WIN32` вынесены в `platform/` (`CLI`, `Journal`, `Capture`).
- **исправлено** Этап 3 очистки пакетов LatticeLab: перевод наблюдаемых параметров с `Exports::markChanged` на `Lattice::Revision` + `ParamBuild::watch` (`Journal`, `ClassicMD`, `Scheduler`, `Capture`, `Units`), удаление прямых обращений к `NodeSystem*`/`.runtime()` и сырых `exports.accessor` из композиции и прикладной логики `Journal`, `ClassicMD`, `Scheduler`, `Units`, `ParamSettings`, `Telemetry`, `Telemetry-wgui`, `CLI`, `CLI-wgui`, `Lattice-wgui`, `Wgui::BarCatalog` и [packages/history/compose.cpp](packages/history/compose.cpp), устранение гонок данных в `CLI::VtTerminal::pollInput` и `ClassicMD::Atoms::onEdited`, а также замена молчаливого выбора `.front()` в `Scheduler` и `ClassicMD`.
- **сломано** Разведены циклические и слоевые зависимости пакетов (`StdIo ⇄ Serialization`, `Shell ⇄ Graphics`, `Graphics → Boundaries/ParticleDynamics`, `Nodes → CLI`):
  - `Serialization` выделен в самостоятельный пакет (от `StdIo` по Context); действия и автосохранение переехали в `/Serialization/save` и `/Serialization/Autosave`, `StdIo` больше не тянет `Serialization.core`, а запуск начинается с `Serialization` ([config/wgui/bars/main.toml](config/wgui/bars/main.toml), [main.cpp](main.cpp)).
  - `Shell` развязан от `Graphics` через слот `FrameAPI` (`render`) и реализацию `Graphics::WindowFrame`; `Graphics::Viewport` перенесён к владельцам кадра (`WindowFrame`, `Graphics-wgui::Frames`) через `candidatesFrom<Camera>` и `Focus<Camera>`, а `Spheres`/`Walls` подписаны на свои ветки через `configure*`.
  - Удалённое выполнение команд и CLI-сессии нод вынесены из `Nodes` (`Nodes.core` больше не зависит от `CLI.core`) в адаптер [Nodes-cli](packages/nodes-cli/README.md) (`Nodes-cli::Session`, действие `/Nodes-cli/session`); включён по умолчанию в [config/Startup.toml](config/Startup.toml).
- **добавлено** В `libs/data` добавлен общий контракт источников публикаций `Data::PublishedSource`, а в `libs/geometry` (`Geometry` + `Geometry.wgpu`) вынесен общий CSG/SDF-движок (`Program`, `Space`, `Shape`, `ShapeText`, `ShapeSourceAPI`, CPU `Field`, `GpuGeometry` и `Geometry.wgsl`) без привязки к симуляции; `Graphics` переведён на `Data::PublishedSource` и `Geometry` (0 рёбер на `Boundaries` и `ParticleDynamics`), а `Boundaries` реэкспортирует общие типы формы.
- **добавлено** Глобальный инфраструктурный пакет `Scheduler` и автопланировщик HEFT поверх `PlacementTable`: `CostModel`, `planHeft` и `evaluateSteadyStateProfile` в `Parallel`, контракт `Parallel::SchedulableAPI` на `Parallel::Hybrid::Program` (`ClassicMD/step` больше не держит локальный планировщик), read-only запрос стоимости маршрутов `Topology::TopologyAPI` в `Nodes/topology` (`Nodes::Router`), слот `Scheduler/policy` (`Manual` по умолчанию в [config/Scheduler.toml](config/Scheduler.toml) | `HEFT` с параметрами `warmup_steps`, `replan_interval`, `hysteresis`, действием `reprofile` и глобальной координацией нагрузки между несколькими программами) и прозрачные таблицы `Scheduler/programs` и `Scheduler/model` с потоковым `readBinaryWindow`.
- **исправлено** В `Wgpu` (`Instance::createDevice`) отключён toggle `timestamp_quantization` Dawn через `WGPUDawnTogglesDescriptor`, чтобы `Wgpu::Timer` снимал реальное аппаратное время GPU-проходов без округления до сетки `16.384`/`65.536 us`.
- **исправлено** Убраны фризы и кратно снижена нагрузка на перерисовку при перетаскивании разделителей панелей с открытой таблицей в инспекторе (`Wgui`, `Lattice-wgui`): пакетное обновление границ групп без `Overlay.setBounds()` в `areaDock.js`, кэш размещения popout-групп в `App.vue`, стабильные ключи `.area-empty` в `AreaLayer.vue`, мемоизация списков ID в `InspectorPanel.vue` и квантованный Canvas2D-рендерер таблицы (`tableCanvas.js`, `TableSection.vue`) с полной частотой обновления (60–75 Гц) и единственным оверлеем активной ячейки.
- **исправлено** В теме Glass подложка заголовков столбцов появляется только при закреплении во время прокрутки.
- **добавлено** Кэш резидентных копий в `Transfer::Versions` (`find`/`resident`/`place` — read-only поля вроде `InvMass` копируются на GPU один раз и затем дают 0 `Copy`), явная инструкция `InstructionKind::Publish` с `publishReads` (без глобального барьера шага и без привязки к `cpu0`), а также двухуровневое исполнение шага в `ClassicMD` и `Parallel` (1 активная часть = чистый BSP внутри одного устройства, динамический перераздел по активным устройствам в `rebalanceParts` при гибридном размещении вместо жёстких `Parts = 4`).
- **добавлено** Гетерогенная программа шага CPU + GPU в `Parallel` и `ClassicMD`: инструкции `Run`/`Copy`/`Barrier`, гетерогенный `Parallel::build` с дедупликацией `Copy` и учётом `StepStart`, таблицы `ClassicMD/step/placement` (`stage | parts | device` и диапазоны `A..B`) и `ClassicMD/step/program` (бинарный стрим, тайминги `us` по стадиям GPU через `Wgpu::Timer`), параллельное исполнение `cpu0 ∥ gpu0` по зависимостям в `Parallel::Hybrid::Program`, zero-copy публикация `Pos` с `gpu0` напрямую в `Graphics/Spheres`, потокобезопасный `Wgpu::Device::readBuffer`, `AtomsTable` без deadlock на GPU-полях, а также перенос `steps`/`sim_time` в корень `ClassicMD` (`Simulation`) и подпрограммы `interactions` внутрь `step`.
- **добавлено** Read-only таблицы топологии (`Nodes/topology/links` и `Nodes/topology/domains` с потоковым `readBinaryWindow`), загрузка виртуальных кластеров (`Nodes/topology/virtual`, пример [config/nodes/test-topology.toml](config/nodes/test-topology.toml)) и панель графа устройств `Nodes-wgui` (`nodes-topology` на Cytoscape.js, подписка через `client.dataStream`) со структурированной раскладкой по мировой сетке с привязкой при перетаскивании, тонкими стрелками направлений (`⇄`, `↔`, `→`), иерархией машин/кластеров, паспортом и замером рёбер, подсветкой расхождений и общих ресурсов и переходом в инспектор по клику.
- **сломано** Схема интегратора — обёртка вокруг тела шага: между половинами — узел `Parallel::Body`, тело — подпрограмма `Parallel::Sequence` (`interactions`), её даёт Context (параметр `sequence` ветки). У `ParticleDynamics::IntegratorAPI` нет `before()`; программа шага — поддерево в порядке дерева. Половины переименованы: Verlet — `predict`/`correct`, KDK — `drift`/`kick`.
- **добавлено** Непрозрачная стадия в программе шага — барьер: `Parallel::build` принимает стадию без доступа, `Cpu::Stage{.opaque = …}` исполняет её `run()`. Шаг ClassicMD — сама программа (`step` — `Parallel::Cpu::Executor`, узла `program` нет), публикация — барьер в ней.
- **добавлено** Исполнители в Topology: пул, очередь GPU, движок копирования внутри домена со слотами и пометкой CPU; у ребра — кто работает на сторонах (`send`, `recv`); `estimate` считает задачи и передачи вместе, деля слоты исполнителя.
- **добавлено** Nodes наносит исполнителей своих устройств на топологию (CPU — пул по числу потоков, GPU WGPU — очередь `compute`) и рассылает их в куске ноды; `topology` показывает исполнителей доменов, `route` — кто работает на сторонах звена (`pool → compute`). Кусок ноды в новом формате: ноды прежней версии его не прочтут.

- **исправлено** При перетаскивании разделителя Journal пропускает раскладку невидимых строк.
- **исправлено** В узком инспекторе названия параметров и действий сохраняют ширину, поля сжимаются до читаемого минимума, а содержимое прокручивается по горизонтали и следует за фокусом.
- **добавлено** Обобщённый `FloatingPanel` с угловыми/краевыми якорями, откреплением и возвратом к якорю, контракт `FloatingView` и системные уведомления `wgui-notify` в [Wgui](packages/wgui/README.md), а также адаптер [Journal-wgui](packages/journal-wgui/README.md) (всплывающие уведомления, индикатор в заголовке и панель истории/фильтров `Journal`).
- **исправлено** Ячейки таблиц инспектора сохраняют высоту при обновлении значений, включая пустые строки.
- **добавлено** Инфраструктурный пакет [Journal](packages/journal/README.md) поверх `Lattice::Message`: потокобезопасный журнал сообщений с дедупликацией повторов (`count`), счётчиками непрочитанных ошибок/предупреждений, состоянием активных уведомлений, настраиваемыми фильтрами уровней (`logLevels`, `notifyLevels`, `systemLevels`) и источников (`mutedSources`, `allowedSources`), действиями `markRead`/`dismiss`/`dismissAll`/`clear`/`active`/`recent`/`post` и read-only таблицей `Lattice::Table` с `readBinaryWindow`.
- **сломано** В [History](packages/history/README.md) удалена выборочная фильтрация `filter`/`node` из середины единого журнала: глобальные действия `undo [stack]`, `redo [stack]` и `history [stack]` теперь работают с независимыми строгими стеками по доменам (по умолчанию `default`).
- **добавлено** В [History](packages/history/README.md) введены независимые доменные стеки `History → Stack:*` (`Stack:default` для `param`/`tree`/`table` и ленивые стеки под отдельные домены вроде `scene` и `layout`) с курсором, действием `jump(cursor)`, активным стеком `select(stack)`/`active` и read-only таблицей `Lattice::Table` (`id`, `state`, `category`, `target`, `label`, `steps`) с потоковым `readBinaryWindow`; в `Wgui` активный стек переключается по фокусу между `default` (инспектор и обычные панели), `scene` (вьюпорт/сцена) и `layout` (разделители, вкладки, окно) без сброса в общей шапке, а для read-only таблиц скрыты `addRow` и кнопка замка редактирования.

- **исправлено** В общей шапке вынесенного окна кнопки управления окном стоят в одной строке с действиями панели.
- **добавлено** Выпадающие меню в шапке Wgui открываются при наведении мыши.
- **исправлено** Меню, привязанное к кнопке, закрывается, когда мышь покидает и меню, и кнопку. Переключатели в меню, включая Autosave, сохраняют фокус во время записи.
- **исправлено** Поиск в шапке входит в режим редактирования по Enter. В меню «Панели» стрелки вверх и вниз идут по строкам, а слева и справа переключают действие и `+`. Стрелка вверх на первом пункте возвращает из меню выбора. Кнопка закрытия окна подсвечивается красным при клавиатурном фокусе.
- **исправлено** Клавиатурный фокус доступен на неактивных кнопках шапки, включая Undo и Redo. Кнопки примыкают к соседним виджетам вплотную.
- **добавлено** Безразмерные единицы `ratio` (`1`) и `%` (`0.01`) в [Units](packages/units/config/units/computing.tsv) и явные размерности `.unit(...)` у числовых параметров в `Theme` (`font_size` в `px`), `StdIo`, `Wgui`, `Capture`, `Graphics`, `History`, `Telemetry`, `Terminal-wgui`, `Units` и `ClassicMD`.
- **исправлено** Стрелочная навигация Wgui включает шапку главного и вынесенных окон. Между раскладкой и шапкой можно переходить через `Alt+↑` и `Alt+↓`.
- **добавлено** Стиль интерфейса «стекло» [glass.css](config/theme/style/glass.css) (`Theme/style = glass`): полупрозрачные панели и всплывающие окна с `backdrop-filter: blur(...)` поверх 3D-сцены, адаптированные к светлой и тёмной палитрам.
- **добавлено** Общий масштаб интерфейса `Theme/scale` (`50..250` %, по умолчанию `100 %`) через нативный `setZoomFactor` во всех окнах Electron (независимо от `Theme/font_size` и без потери физического разрешения `FrameView`), с горячими клавишами `Ctrl+Колесо` (`ui_zoom = ["Mod+MouseWheel", "axis"]`) и `Ctrl+=` / `Ctrl+-` / `Ctrl+0` (`ui_zoom_in` / `ui_zoom_out` / `ui_zoom_reset` в `Wgui/binds`) и учётом масштаба при пипетке, скриншотах области и вынесении вкладок; удалён сниппет `large-text`.
- **добавлено** В ответ `Serialization::overrides` добавлен список `choices` (ID селекторов вариантов и `FileVariants`), благодаря чему инспектор `Lattice-wgui` поднимает выборы вариантов (`style`, `palette`, `layout`, `binds`, …) в начало списка параметров узла, оставляя параметры композиции и сниппеты ниже.
- **добавлено** Настройка шрифтов и размера текста в `Theme` и `Wgui`: добавлены `Theme/font` (интерфейс), `Theme/font_mono` (моноширинный текст, используется и в `Terminal-wgui` / `Telemetry-wgui`) и `Theme/font_size` (`8..36`, с `rem`-масштабированием размеров текста и высоты контролов в `standard.css` и `Lattice-wgui`); выпадающие списки `choices` в инспекторе и меню «Вид → Оформление» наполняются слоистыми файлами шрифтов (`config/theme/fonts/`: `.ttf`/`.otf`/`.woff2`/`.woff` через `wgui://app/fonts/` и `@font-face`) и системными шрифтами (`theme/platform/Platform.hpp`, по умолчанию подставляются реальные системные шрифты ОС).
- **добавлено** Единые настраиваемые контекстные меню и копирование/вставка ссылок экспортов в `Wgui` / `Lattice-wgui`: контекстные меню (включая меню вкладок `context.tab`, без пунктов «Пустое место», со стилем и стороной вкладок в виде обычных подменю выбора `choice` и без `.dv-context-menu`) переведены на общий компонент выпадающего меню (`TitleBarPopup`/`TitleBarEntry`) и конфигурируются в слоистом `config/wgui/bars/` через область `[context.<цель>.<id>]` с вложенными подменю (`menu = "a/b"`), разделителями (`kind = "separator"`), клиентскими командами (`command`) и любыми экспортами Lattice; подсказки горячих клавиш (`bind = "<verb>"`) берутся из `Wgui/binds` во всех меню (шапка и контекст); для любых параметров, осей векторов (`.x/.y/.z/.w`), заблокированных параметров, действий и узлов дерева доступны «Копировать путь» / «Вставить ссылку» (контекстное меню ПКМ и сочетания `copy_path` / `paste_link`).
- **исправлено** Текст терминала Wgui виден при выделении. В интерфейсе и терминале фон выделения полупрозрачный и использует цвет `a2` текущей палитры.
- **исправлено** Меню выбора вариантов и единиц в Wgui используют одинаковую подсветку выбранного пункта и рамку клавиатурного фокуса.
- **исправлено** В дереве Wgui у выбранного узла с клавиатурным фокусом появляется тонкая рамка, как в меню выбора единиц.
- **исправлено** Wgui отправляет итоговые границы групп в runtime сразу после отпускания разделителя или угла. Инспектор получает координаты без задержки автосохранения раскладки.
- **добавлено** Строгая шкало-зависимая запись видео в `Capture` и улучшения ссылок экспортов: в ядре Lattice поддержаны числовые приведения (`int64 ↔ double` с `std::llround`, `bool → число`), ссылки на компоненты векторов (`.x/.y/.z/.w`), ленивая синхронизация изменённых счётчиков (`Exports::markChanged`/`flushChanged`), авто-восстановление оборванных ссылок при пересборке узлов и хуки `Pipeline::addAfterRun`; в `ClassicMD` добавлены read-only экспорты `steps` и `sim_time`; в `Capture/Video` добавлены `clock`, живой `interval` и lockstep-режим без пропусков кадров при привязке к конвейеру.
- **добавлено** Внеэкранный захват кадров, скриншоты и запись видео: в `Graphics.core` добавлены переиспользуемый `FrameCapturer` (двойная буферизация staging-чтения) и `ViewportCapture` для перехвата готового кадра без повторного рендера; пакет [Capture](packages/capture/README.md) разделён на `Capture/Image` (`save`, `.png`/`.jpg`/`.bmp`/`.tga` через `stb_image_write`) и `Capture/Video` (`start`/`frame`/`stop`, потоковый экспорт через `ffmpeg` в `.mp4`/`.mkv`/`.webm`/`.mov`/`.gif`, режимы `realtime`/`manual`, а также синхронизация `sync = viewport` с общим фиксированным `TextureTarget` и вписыванием превью с сохранением пропорций в `Graphics-wgui` / `Wgui`); добавлено действие `Wgui/screenshot <path> [target] [rect]` для снимков окна, активной панели или области.
- **сломано** Удалён `lattice.toml` (`StartupConfig`): `LatticeLab` перешёл на bootstrap-загрузку (`StdIo/boot` и [config/Startup.toml](config/Startup.toml)) с единым источником правды для мод-листа пакетов (`Packages.Package.<id>.enabled`) и стартовых веток (`Startup.branches`). `Wgui` и `Shell` объявляют `ServiceLaunch::Host` в композиции; загрузка конфигов пакетов фильтруется по реально загруженным пакетам.
- **добавлено** Профили пользователей (`-u` / `--user <имя-или-путь>` в `LatticeLab`, `StdIo/config/profile` как read-only `accessor`) для изоляции сессий в отдельных YAML-файлах при общем `user/config/`, а также временные CLI-переопределения запуска `-s` / `--set <путь>=<значение>` (`ParamChange::Override`, не сохраняются в YAML).
- **добавлено** Инфраструктурный пакет [Units](packages/units/README.md) (вместо захардкоженной библиотеки `libs/units`): интернирование меток `.unit("...")` в компактный `uint16_t` в ядре Lattice, открытый базис размерных осей (`@Axis` в общей таблице `units`, `Dimension` как вектор степеней `(AxisId, int8_t)`), семейства приставок (`si`, `iec`), рекурсивный парсер формул производных единиц (`Hz = 1/s`, `fps = frame/s`, `psi = lbf/in^2`, `eV`, `kJ/mol`), общие расширяемые таблицы `prefixes` / `units` ([config/Units.toml](config/Units.toml)), варианты систем отображения `[Units.system]` (`si`, `imperial`, `md`, `cgs`) через `Serialization` и реактивное переключение единиц в инспекторе `Wgui` / `Lattice-wgui` (с запасным бейджем при отсутствии `/Units` и пометкой `unknown unit` для опечаток) и `Telemetry` по договорённости без зависимости на `Units`.
- **добавлено** Инфраструктурный пакет [Telemetry](packages/telemetry/README.md) и адаптер [Telemetry-wgui](packages/telemetry-wgui/README.md): неинтрузивное наблюдение за параметрами, компонентами векторов, статусами узлов (`StatusView`) и шагами конвейеров (`StepQueue`/`StepSampler` без пропусков и блокировки host) на произвольной шкале X в кольцевом буфере `TimeSeries` со сводной статистикой (`last`/`min`/`max`/`avg`/`rate`), min-max downsampling, `Lattice::Table::readBinaryWindow`, точкой расширения `SinkAPI`, экспортом в TSV/CSV, бинарным потоком `PlotStream` (`DataStreamAPI`) и панелью живого графика `telemetry-plot`.
- **добавлено** Слоистая система иконок и пользовательских изображений в `Wgui` (`IconCatalog`, слои `packages/*/config/wgui/icons/` → `config/wgui/icons/` → `user/config/wgui/icons/`, действие `Wgui/reload_icons`, команда протокола `icons` + `wgui://app/icons/`): `.svg` работают как тематизируемые маски (`currentColor`), `*.color.svg`/`.png`/`.webp` сохраняют исходные цвета, ссылки указываются прямо по пути файла (с расширением или без) с запасным поиском по всему `lucide-vue-next` (kebab-case); добавлен общий компонент `<Icon>` в `"wgui"`, переведены кнопки и меню шапок (`TitleBarAction`/`TitleBarEntry`/`TitleBarMenu`), вкладки панелей (`panel/<kind>`), список и карточка пакетов (`package/<id>` в `Lattice-wgui`).
- **сломано** Конфигурация шапок перенесена из 9 типов узлов `TitleBar*` в слоистый каталог конфигов `config/wgui/bars/` (`packages/<пакет>/config/wgui/bars/` → `config/wgui/bars/` → `user/config/wgui/bars/`, действие `Wgui/reload_bars`) с плоским форматом `[<область>.<цель>.<id>]`, слиянием полей между пакетами и слоями, зонами `zone = "left|center|right"`, подменю через `menu = "a/b"`, параметром `order`, тоном `tone = "danger"` и настраиваемыми кнопками управления окном (`window.default`, действия `Wgui/minimize_window`, `Wgui/maximize_window`, `Wgui/close_window` с локальным запасным вариантом при отсутствии связи); прежний [config/Wgui.toml](config/Wgui.toml) заменён на [config/wgui/bars/main.toml](config/wgui/bars/main.toml), [packages/wgui/config/wgui/bars/window.toml](packages/wgui/config/wgui/bars/window.toml), [packages/terminal-wgui/config/wgui/bars/terminal.toml](packages/terminal-wgui/config/wgui/bars/terminal.toml) и [packages/cli-wgui/config/wgui/bars/terminal.toml](packages/cli-wgui/config/wgui/bars/terminal.toml).
- **добавлено** Живые заголовки и статусы вкладок Wgui (`setPanelTitle`/`setPanelStatus`) и синхронизация выбранного узла (`Wgui/selected`, `Wgui/selected_path`); в `Terminal-wgui` добавлен запуск команд с аргументами (`command`, `args`, `title`), OSC 0/2 заголовки и действия `open`/`restart`, в `CLI` (`VtTerminal`) — обновление заголовка при смене ветки, а в новом пакете [CLI-wgui](packages/cli-wgui/README.md) — быстрый запуск `lcli` из шапки терминальной панели.
- **добавлено** Потоковое бинарное чтение таблиц на 60 Гц и пул строк: `Data::TableAdapter::readBinaryWindow` читает актуальный host-снимок `Transfer::Versions` по штампу без ожидания очереди шага (`Vel` и `InvMass` в `ClassicMD::Atoms` получили 3 буфера), `Wgui::DataStreamAPI` и мультиплексирование бинарного WebSocket (`kind = 1`, `dataOpen`/`dataConfigure`/`dataAck`/`dataClose`), фиксированный DOM-пул строк в `Lattice-wgui` с прямым обновлением `textContent`, и ограничение перехода `--scroll-thumb` в `Wgui` прокручиваемыми контейнерами вместо глобального `*`.
- **добавлено** Универсальный адаптер `Data::TableAdapter` для любой `Data::Table` поверх `Transfer::Versions` (единый путь для одно- и многочастных CPU-таблиц, GPU-полей и будущих удалённых доменов без удерживания аренд) и экспорт таблицы атомов `ClassicMD/atoms` в инспектор Wgui, CLI и `History` (правка на паузе сразу публикуется читателям).
- **добавлено** Переопределения ячеек таблиц, откат строк и undo/redo: ядро публикует `TableCellMutation` из `exportTable::set` (после выхода из `executeOn`), `History` поддерживает undo/redo ячеек (`TableCellStep`, категория `"table"`), `Serialization` сохраняет изменённые ячейки в слой пользователя (`ключ_строки: { колонка: значение }` с сохранением неприменённых записей), отдаёт их в `overrides().tables` и откатывает строку через `revertRow`; в инспекторе Wgui перед строкой с правками появляется кнопка `↺`, а предпросмотр откатываемых значений с жёлтой подсветкой при наведении/фокусе унифицирован для таблиц, параметров, числовых настроек и панелей пакетов.
- **добавлено** Таблицы в инспекторе Wgui: секция «Таблица» у узла с `Lattice::exportTable` — строки сеткой после параметров и действий, без своей прокрутки (рисуются только строки у видимой области), колонки по ширине значений с теми же редакторами, что и параметры, строки — часть стрелочной навигации инспектора (`useRowNavigation` получил `revealRow` для виртуальных списков) (операции протокола `rows` и `setCell`). `Data::Color` переводится в значение `#rrggbb(aa)` (`CellTraits`); Serialization заполняет таблицы через `Table::set`.
- **добавлено** CLI разбирает аргумент действия типа `Value` по виду текста: целое, дробное, `true`/`false`, иначе строка.

- **добавлено** Меню «Файл» открывает пустое окно текущего рабочего пространства и включает или выключает сохранение по таймеру.
- **добавлено** В главном окне Wgui появилось меню «Файл» с сохранением настроек и выходом через `TitleBarAction`.
- **добавлено** Кнопки отмены и повтора в шапке главного окна через `Wgui::TitleBarAction`. Кнопки появляются при включённом History, а доступность показывает состояние журнала.
- **исправлено** Иконка Lattice убрана из меню «Файл» и у пакета Lattice-wgui. Разделители по бокам строки поиска занимают всю высоту шапки.
- **исправлено** Wgui использует штатные полосы прокрутки Chromium толщиной 8 px с непрозрачным бегунком. Обе полосы широкой таблицы принадлежат инспектору и доступны при любой вертикальной позиции.
- **исправлено** После редактирования ячейки таблицы и выбора палитры Wgui сохраняет клавиатурный фокус, поэтому можно сразу продолжать навигацию стрелками.
- **исправлено** В цветовой ячейке таблицы кнопка палитры и HEX-поле доступны отдельно при навигации стрелками. Квадрат на кнопке разворачивания окна уменьшен.
- **исправлено** Цветовые кнопки таблицы и инспектора используют одинаковую рамку фокуса. В плавающей палитре и числовых настройках работают Tab и стрелки, а колонки параметров инспектора сохраняют ширину при растягивании панели.
- **исправлено** Аргументы действий сохраняют ширину при растягивании инспектора. Стрелки выбирают поля инспектора и плавающих редакторов, Enter включает ввод и подтверждает его, Escape отменяет текущую правку.
- **исправлено** Кнопки в секции действий инспектора имеют общую ширину, поля аргументов выровнены по одной колонке.
- **исправлено** При наведении на стрелку раскрытия дерева подсвечивается только значок. Списки параметров подстраивают ширину под выбранное значение.
- **исправлено** Длинные заголовки вкладок терминала сокращаются с начала. Полное имя показывается при наведении.
- **исправлено** Убрана акцентная полоска при фокусе на фоновой сцене Wgui.
- **исправлено** Панели Wgui сохраняют плавность при сжатии окна. Временный выход панелей за границы окна больше не меняет размер области раскладки.
- **исправлено** Терминал обновляется в том же кадре, что и панель. При растягивании вверх промпт остаётся у нижней кромки, в том числе когда под ним есть пустые строки.
- **исправлено** Группы вкладок Wgui плавно сворачиваются и разворачиваются при нажатии на вкладку и при перетаскивании разделителя через порог сворачивания.
- **добавлено** Компонуемая шапка Wgui (`Wgui.Window.<имя>.TitleBar`, узлы `TitleBarCategory`/`TitleBarGroup`/`TitleBarChoice`/`TitleBarToggle`/`TitleBarToggles`/`TitleBarPanels` с действиями `show_panel`/`open_panel`/`close_panel`), API виджетов (`TitleBarWidget`, `titleBarWidgets`), поиск по рабочему пространству `Lattice-wgui::TreeSearch` в центре шапки и переход к источнику связанного параметра из инспектора (`param.link.go_to` и унаследованные `choices`).
- **сломано** Пункты меню шапки задаются в TOML (`config/Wgui.toml`, локали `titlebar.toml`), убран индикатор `Runtime`; закрытие вынесенного окна закрывает его вкладки, а оконные кнопки при отсутствии шапки перенесены в правую строку вкладок или компактную полосу.
- **исправлено** `Serialization` применяет таблицу существующего именованного экземпляра даже при наличии одноимённого ребёнка.
- **добавлено** Пакет [Terminal-wgui](packages/terminal-wgui/README.md) с кроссплатформенным PTY (`openpty` / ConPTY) и панелью терминала на `@xterm/xterm`, синхронизированной с палитрой и темой [Theme](packages/theme/README.md), с сохранением процесса и буфера вывода при переносе в отдельные окна; в `Wgui` (`Wgui.api`, `Bridge`, `client.js`) добавлен контракт двунаправленного байтового потока `TerminalStreamAPI` (`streamOpen`/`streamWrite`/`streamResize`/`streamClose`, события `streamData`/`streamClosed`) и `themeVersion`.
- **добавлено** Подключение к [CLI](packages/cli/README.md) через локальный IPC-сервер `AttachServer` (`LATTICE_CLI`, `CLI/socket`) и лёгкий клиент `lcli` (`--path`, `--socket`, `--no-logs`) из любого системного терминала или панели `Terminal-wgui`: из `LocalTerminal` выделен `VtTerminal`, каждое подключение получает независимый узел `Terminal:session-N` с собственным контекстом и параметром `logs`, а не-host `CLI` остаётся активным при закрытом `stdin`.
- **сломано** Из веб-API локализации `Wgui` (`translate`, `useLocale`, `panelTitle`) удалён встроенный английский `fallback`: при отсутствии перевода возвращается короткий идентификатор ключа (или `panel.kind` в `panelTitle`).
- **добавлено** Глобальная клавиатурная навигация и общие веб-примитивы фокуса в `Wgui`: межпанельный переход с MRU-выбором (`focus_left`/`focus_right`/`focus_up`/`focus_down`, `focus_next_panel`/`focus_prev_panel`, `next_tab`/`prev_tab`, `focus_search` в `Wgui/binds`), раздельный фокус шапки вкладок, панели и сцены (`Esc` → в шапку), раздельная по окнам подсветка мыши и клавиатуры (`data-input-mode`), `useRowNavigation` с сохранением колонки контролов (`data-focus-slot`), тематизированный `Select`, общие CSS-классы (`.wgui-row`, `.wgui-icon-btn`, `.wgui-ghost-btn`, `.wgui-switch`, `.wgui-chip`, `.wgui-segments`, `.wgui-link-btn`), пассивный `revealPanel` и перевод `Inspector`, `Tree`, `Packages` и `Package` (`Lattice-wgui`) на единую навигацию без перехода по стрелкам (`Enter` → вход в детали).
- **добавлено** Значок сохранения в заголовке инспектора `Lattice-wgui` (вместо баннера `variant`): сразу открывает нативный диалог сохранения (`saveFileDialog` в `Wgui`) и через `Serializer.saveConfig` экспортирует любую ветку, поддерево, весь `Root` (`[Lattice]`) или редактируемые `FileVariants` (`layout`/`binds` на `Wgui`) с переиндексацией вариантов при сохранении в `user/config/`.
- **добавлено** Пакет [History](packages/history/README.md) с глобальными действиями `undo`/`redo`/`history` и фильтрацией по категории и поддереву `NodeId`, интеграция `Mutations::suppress` / `Mutations::group` в `Serialization` (`load`, `built`, `choose`, `revert`, `revertRange`) и `Wgui` (`recordWindow`, раскладка с категорией `"layout"`, бинды `Mod+KeyZ` / `Mod+Shift+KeyZ`).
- **сломано** Бинды `CLI` (`CLI/keys`) переведены с 27 отдельных параметров и `config/CLI.toml` на таблицу `Lattice::Table` (`verb`, `triggers`, действие `edit`) и `FileVariants` (`CLI.binds` в `packages/cli/config/cli/binds/standard.toml`, раздел `[binds]`, зависимость `CLI --> StdIo`) в едином стиле с `Wgui` и `Shell`.
- **исправлено** В `Wgui` убран внутренний сентинел `Window::Unplaced` (`-1e9`): вместо него хранится флаг `placed`, поэтому неразмещённые окна показывают `[0, 0]` вместо `-1000000000`; в `KWin.cpp` добавлены логирование ошибок `loadScript`/`run`/`D-Bus`, сброс буфера отправки (`dbus_connection_flush`) и поддержка `INT64`/`UINT64`.
- **добавлено** В `Actions` (`ActionRouter` реализует `Lattice::Table`, `BindsLoader::loadPreset` / `capture`) бинды переведены на таблицу `Lattice::Table` (`verb`, `triggers`, `mode`, `op`, `delta`), стандартные действия композиции `add` / `edit` / `remove`, списки триггеров через запятую и файловые варианты `FileVariants` (`Wgui.binds` в `packages/wgui/config/wgui/binds/standard.toml`, `Shell.binds` в `packages/shell/config/shell/binds/standard.toml`); адаптеры клавиатуры (`GlfwKeyboard`, `Wgui/input.js`) передают платформозависимый виртуальный триггер `Mod` (`Meta` на macOS, `Control` на Linux/Windows). `Wgui::Bridge` передаёт живые бинды в снимке; веб-страница синхронизирует их (веб-умолчания `cut`/`copy`/`paste`/`select_all`, живые подписи в `ContextMenu`, подавление переопределённых сочетаний).
- **добавлено** В `Wgui` добавлен компонент `ContextMenu` и API `openContextMenu` / `closeContextMenu`, базовое контекстное меню редактирования по правому клику (Вырезать, Копировать, Вставить, Выделить всё) в главном и вынесенных окнах; вращение камеры в штатных биндах перенесено на левую кнопку мыши (`MouseLeft`), чтобы правая кнопка на сцене оставалась свободной для контекстного меню.

- **добавлено** Локализация вьюх Wgui через конфиги (`packages/<пакет>/config/locales/`, `config/locales/`, `user/config/locales/`): выбор `Wgui.locale` (по умолчанию `en`), встроенные `en`/`ru` для Wgui, Lattice-wgui и Graphics-wgui, автоматическое отслеживание изменений файлов и веб-API `useLocale`.
- **исправлено** Перетаскивание `Window.position` продолжается после перехода к захвату мыши и по умолчанию двигает окно с постоянной чувствительностью. В KDE Wayland изменение позиции сохраняет размер и режим окна.
- **исправлено** На KDE Wayland Wgui запоминает перенос развёрнутого или полноэкранного окна на другой монитор и восстанавливает его там при запуске.
- **исправлено** На KDE Wayland Wgui запускает адаптер координат даже при повторной выдаче занятого ID скрипта KWin. Координаты перемещённого окна снова попадают в автосохранение.

- **сломано** В `Wgui.api` заменён `PanelSet` на покомпонентный `PanelView { web, kind }` (`wgui/PanelView.hpp`): каждая панель пакета объявляется отдельным компонентом (`Lattice-wgui`: `Tree`, `Inspector`, `Packages`, `Package`; `Graphics-wgui`: `Scene`), при этом панели одного пакета по-прежнему разделяют один веб-модуль `panels.js`.
- **добавлено** В `Lattice-wgui` добавлены панели «Пакеты» (`packages` в `navigation`) и «О пакете» (`package` в `details`): двухстрочный список с поиском, фильтрами по статусу и тумблерами включения, отдельная карточка деталей с автопереключением вкладок в `details` (`revealPanel` в `Wgui`), связями, ветками, компонентами, откатом ↺, каскадными действиями при зависимостях и пересканированием (`rescan`). `Wgui` отслеживает появление новых `PanelView` при изменении `Blueprints`.
- **добавлено** CLI форматирует вывод `/Packages/list` таблицей и `/Packages/info` / `Package:<id>/info` карточкой со статусами, зависимостями, реализациями и живыми ветками.
- **исправлено** Разделители притягиваются и связываются при совмещении встречных сторон или концов одной линии, в том числе на перекрёстках четырёх групп.
- **исправлено** Ползунок и перетаскивание числа в инспекторе притягивают сторону группы к соседу или краю окна по обеим осям.
- **исправлено** Угловой и обычный жест сворачивают группы по одной модели. Группы на общей линии сворачиваются вместе, когда их полоски совмещаются.
- **исправлено** Перетаскивание разделителя и правка границы в инспекторе сворачивают группу по одному порогу. Клик по полоске восстанавливает размер до изменения.
- **исправлено** Разделитель и угол при отпускании притягиваются к краям окна в пределах `Wgui.snap_px`, закрывая зазор.
- **добавлено** При наведении инспектор показывает число входящих ссылок и позволяет перейти к параметрам из списка. Связанные значения выделены синим.
- **добавлено** Инспектор редактирует связанные параметры через источник, включая цвета и стороны групп. Поле показывает текущее значение, подсказка — путь, кнопка отвязки занимает место стрелки сброса.
- **исправлено** Настройки числового поля стороны показывают её живой диапазон. Точное касание склеивает стороны при правке числа и при отпускании прижатого разделителя.
- **исправлено** Инспектор получает значения параметров по общей подписке. Жесты сохраняют начальные координаты и границы при ресайзе. У `Wgui.snap_px` убран искусственный максимум.
- **добавлено** `Wgui.snap_px` задаёт порог склейки при отпускании. До отпускания разделитель останавливается у соседней группы. Инспектор показывает допустимый диапазон стороны по текущей раскладке.
- **добавлено** Правила выбора архитектурного решения и скиллы для обсуждения фич до реализации и архитектурного ревью.
- **исправлено** Стороны групп Wgui объявляют диапазон `0…1` в Lattice. Движение у минимума и сворачивание сохраняют связи сторон.
- **исправлено** Раскладка `standard` связывает правые стороны навигации и инспектора через общую границу колонки.
- **сломано** Группы Wgui хранят `left`, `top`, `right`, `bottom` как параметры Lattice. Сохранённые варианты `rects` используют именованные стороны вместо массивов. Размеры групп из прежнего профиля восстанавливаются из выбранного варианта.
- **добавлено** Склейка групп сохраняется как ссылки Lattice на стороны. Инспектор двигает стороны по ходу жеста. Главное и вынесенные окна поддерживают раскладки из произвольных прямоугольников.
- **исправлено** Инспектор использует стандартное поле `&путь` для ссылок между сторонами групп.
- **исправлено** Serialization восстанавливает ссылки на параметры экземпляров, объявленных дальше в том же файле.
- **исправлено** Инспектор показывает компоненты вектора в одну строку, а настройки отображают нулевой шаг и рассчитанную чувствительность каждой оси.
- **исправлено** Числа в инспекторе можно перетаскивать прямо за поле. Скаляры и векторы открывают общие настройки `ParamSettings`.
- **сломано** Геометрия окна Wgui сохраняется в `position` и `size` типа `vec2`. Прежние `x`, `y`, `width` и `height` в профиле заменяются текущей геометрией окна при сохранении.
- **добавлено** В инспекторе можно перетаскивать числа и каждый компонент вектора.
- **исправлено** Положение и размер окна Wgui обновляются по ходу перетаскивания. При правке положения в инспекторе относительное движение мыши исключает влияние перемещения окна.

- **добавлено** ↺ у `Wgui/layout` восстанавливает всю выбранную раскладку. «Сохранить как вариант» сохраняет текущие окна и группы в `user/config/wgui/layout/`.
- **добавлено** Кнопка «Привязать к полю» в закреплённых всплывающих редакторах сбрасывает их положение.

- **сломано** Геометрия Wgui хранится в узлах `Group`. Удалены `Window.grid` и `Window.floating`. Сохранённые панели из старого профиля размещаются по выбранному пресету.
- **исправлено** Запись обычного параметра Lattice `Panel.group` переносит панель в существующую группу с сохранением ID.

- **сломано** Удалён `composition.toml` Wgui. Панели объявляют начальные группы в веб-модулях, геометрию задаёт выбранный `Wgui/layout`. Обычные вкладки открываются при первом запуске.
- **исправлено** Инспектор панели Wgui показывает текущую группу из дерева. Вид панели отображается в заголовке.

- **сломано** У панелей Wgui убран параметр `order`. Порядок вкладок берётся из дерева, а пользовательский профиль хранит упорядоченные экземпляры. Старые значения `order` не переносятся.

- **исправлено** Правки размера, положения и режима окна Wgui из инспектора применяются к открытому окну. Отложенный отчёт от окна сохраняет правки до их применения.
- **добавлено** Wgui хранит открытые панели под группами и окнами. Перенос сохраняет узлы и настройки, пустые группы видны в дереве. Старые профили переводятся во вложенную структуру при сохранении.
- **добавлено** `Wgui/layout` выбирает файл геометрии через Serialization. `standard`, `wide` и `dual-monitor` меняют размещение открытых вкладок в дереве `Window → Group → Panel`. Сброс применяет текущий вариант.
- **исправлено** В раскладке `standard` навигация и инспектор образуют левую колонку, нижняя группа `activity` занимает место при открытии панели.
- **исправлено** Serialization сообщает о сохранённых значениях при смене варианта с учётом полной замены параметров-таблиц.
- **добавлено** Serialization переключает варианты поддерева по одному адресу, заменяя объявленные ими дочерние компоненты и сохраняя общие экземпляры с пользовательскими значениями.
- **добавлено** Serialization создаёт варианты из файлов ресурсов по адресу выбора. `FileVariants` задаёт имя, расширения и функцию-приёмник пути.
- **сломано** `Theme/style` использует файловые варианты Serialization. Пользовательские CSS-темы надо перенести из `user/config/themes/` в `user/config/theme/style/`. Сниппеты по-прежнему читаются из `user/config/themes/snippets/`.
- **исправлено** В дереве Lattice-wgui выделение охватывает стрелку раскрытия и подпись узла, заканчиваясь у правого края панели.
- **сломано** `Theme/style` по умолчанию равен `standard`. Штатное оформление лежит в `packages/wgui/config/theme/style/standard.css`, другие темы и сниппеты накладываются поверх. В сохранённых профилях замените `default` на `standard`.
- **исправлено** Тема `compact` задаёт плотность дерева и инспектора общими переменными Wgui. Поиск в дереве использует ту же высоту, что поля инспектора.
- **добавлено** Wgui подключает базовые стили панелей из пакетных `config/style.css` перед темой и сниппетами. CSS пакета действует в его панелях и всплывашках. Общие классы задают оформление секций, полей и панели действий.
- **сломано** веб-модуль `wgui` публикует общие компоненты `NumberSlider`, `NumberDrag`, `ValueInput`, `ColorSwatch` и `FloatingPanel`. `ParamRow`, `ParamEditor`, `overrides`, `revert` и `saveVariant` перенесены во внутренний код `Lattice-wgui`. Панель сцены выбирает камеру через общий клиент Wgui.
- **сломано** Editors переименован в `ParamSettings`. Обновите имя в `[Startup]`, сохранённые профили `Editors` читаются автоматически. Кнопка числовых настроек появляется при активном пакете.
- **исправлено** Serialization и StdIo: выключенные ветки пакетов сохраняются в YAML без запуска, запись сохраняет комментарии.
- **исправлено** Wgui: фокус числовых полей в настройках обозначается тонкой обводкой цветом акцента темы.
- **исправлено** Wgui: числовые настройки показывают действующий шаг и чувствительность. Если шаг не задан и редактор его не использует, поле остаётся пустым.
- **исправлено** Wgui и Serialization: откат диапазона подстраивает выходящее за границы число, а стрелка шага и шкалы доступна у профилей, восстановленных из `runtime.yaml`.
- **исправлено** Wgui и Serialization: значение параметра откатывается из строки, диапазон и настройки редактора — из всплывающего окна. Оставшиеся переопределения сохраняются отдельно.
- **исправлено** Wgui: ползунки и перетаскиваемые числа отправляют значения с точностью шага.
- **исправлено** Wgui: в окне числовых настроек расширены поля, откат вынесен в заголовок, шаг ползунка вводится в процентах дорожки.
- **добавлено** Wgui: палитра и числовые настройки перемещаются за заголовок, закрываются щелчком вне панели и запоминают позицию отдельно.
- **добавлено** ParamSettings и Wgui: общий конфиг шага, шкалы и чувствительности. Ползунок использует границы Lattice и применяет их по Enter, подстраивая число к ближайшей границе при необходимости.
- **добавлено** Wgui: числовые параметры без диапазона можно менять перетаскиванием. Alt даёт точную подстройку, Shift ускоряет изменение.
- **исправлено** Wgui: ползунки в инспекторе получили широкую дорожку с прямоугольным бегунком.
- **исправлено** Lattice-wgui: дерево показывает подписи `Тип:имя`, открывается со свёрнутыми ветками верхнего уровня и отмечает вложенность тонкими линиями. Поиск сохраняет контекст ветки, добавлена навигация с клавиатуры.
- **исправлено** Wgui: ползунки применяют значения при перетаскивании, палитра связанного цвета обновляет его сразу и восстанавливает ссылку по Escape.
- **добавлено** Graphics: бенчи `BoundaryAnalytic` измеряют полную перестройку объединения
  скруглённого куба с капсулой и кадр 1920×1080 в трёх режимах каркаса при `resolution` 128 и 512.
- **сломано** Graphics: `edges` теперь общая галка каркаса; режим — `edgeMode`: `visible`, `hidden-dashed`
  (видимые сплошные и скрытые пунктиром), `hidden-solid` (все одинаковыми сплошными). Острые и касательные кромки
  показываются вместе. `edgeColor` и `edgeWidth` общие; `tangentEdges`, `tangentPhantom`, `hiddenColor`,
  `hiddenWidth` удалены. В старой конфигурации любой включённый `edges`/`tangentEdges` заменяется на `edges = true`;
  при скрытых линиях — `edgeMode = "hidden-dashed"`, иначе `"visible"`; оба выключены — `edges = false`.
  `cullBack`, `xray` и `xrayOpacity` перенесены в конец параметров.
- **исправлено** Lattice-wgui: инспектор не показывает параметр с единственным уже выбранным вариантом
  (например, `renderer = Shaded`); ссылки остаются доступны, появление альтернатив возвращает выбор.


- **сломано** Graphics: `SdfMesher`, CPU-эталон `DualContour` и старый вывод линий по меткам вершин удалены;
  `BoundaryMesher` строит поверхности и геометрические кромки из программы формы через Open CASCADE.
  `Round` и `Shell` сохраняют смысл исходной формулы; `smooth` остаётся численной поверхностью с кромками
  пересечения уровней формул. Узел `vessel/generator` и имя параметра `resolution` сохраняются, но для
  аналитических форм `resolution` теперь задаёт допуск стрелы прогиба `max(Space.size) / resolution²`.
  `MeshData::edges` — явный каркас, `MeshEdge` — концы, расстояния вдоль кривой и класс `Mesh`/`Sharp`/`Tangent`.
  Силуэт и искусственные швы удалены; у сферы каркас пуст, у цилиндра — окружности торцов.
- **сломано** Boundaries: удалены неиспользуемые `faceOf`, `FaceShift`, `FaceHalf`, `FaceSide`,
  `Cpu::Geometry::face`, `Wgpu::generateFace` и их шейдерные функции. Физические расстояния, нормали и материалы не менялись.
- **исправлено** Graphics: аналитические кромки используют вершины границ той же триангуляции, что пишет глубину;
  нормали острых граней разделены, копланарные фрагменты CSG объединены. Линии больше не сдвигаются к камере
  на долю расстояния, пересечение ближней плоскости обрезается; ширина интерполируется в экранных координатах,
  штрих продолжается вдоль кривой; допуск глубины учитывает наклон поверхности и ширину линии.

- **сломано** Graphics: сетка и её генератор из SDF разделены: `SdfMesh` (наследник `GpuMesh`) → `SdfMesher`, генератор, который пишет в обычный `GpuMesh`. В дереве у стенок `vessel/mesh` — сетка (`GpuMesh`, только данные), `vessel/generator` — генератор (`SdfMesher`); параметр `resolution` переехал с `vessel/mesh` на `vessel/generator` (`Graphics.main.Walls.vessel.mesh.resolution` → `…vessel.generator.resolution` в `user/runtime.yaml`). `GpuMesh::reserve`, `reserveEdges`, `setIndexCount`, `setEdgeCount` — публичные, для генераторов; бенч `SdfMesh` → `SdfMesher`.
- **сломано** Graphics: режим отображения меша `display` разложен на независимые оси, как в CAD: `surface` (`shaded` — `fillColor` со светом, `flat` — без света, `none` — без поверхности), два класса линий — `edges` (контур: изломы, силуэт, граница) и `tangentEdges` (касательные кромки) — каждый `none`, `visible`, `hidden` (невидимые части штрихом `hiddenColor`) или `all`; `tangentPhantom` — видимые касательные тонким штрих-пунктиром; `triangles`; `xray` и `xrayOpacity` (поверхность насквозь, независимо от прозрачности материала; свои невидимые линии остаются невидимыми). Цвет поверхности — `fillColor` во всех режимах, материал задаёт только отклик на свет (блик, блеск, прозрачность): цвет стенок перенесён из материала `walls` в `fillColor` сосуда (`config/Scene.toml`). Появились сочетания, которых не было: свет со штриховыми невидимыми линиями, рентген с контуром, только невидимые линии, сетка треугольников без поверхности; без поверхности линии по-прежнему делятся на видимые и невидимые — по глубине невидимой поверхности. В конфигурации и `user/runtime.yaml` `display` → `shaded`: `surface = "shaded"`; `shaded-edges`: + `edges = "visible"`; `hidden-removed`: `surface = "flat"`, `edges = "visible"`; `hidden-visible`: то же, `edges = "all"`; `wireframe`: `surface = "none"`, `edges = "visible"`. `tangentEdges = "phantom"` → `"visible"` и `tangentPhantom = true`, `"removed"` → `"none"`.
- **добавлено** Graphics, Boundaries: касательные кромки — линии, где грани сходятся гладко (скругление в плоскость, сопряжение `smooth`), и швы замкнутых поверхностей, как в CAD: сфера, бок и кромка цилиндра, капсула делятся на две половины (две полудуги меридиана, две образующие); параметры меша `tangentEdges` и `tangentPhantom` (см. оси отображения). Генератор строит линии между гранями программы на квадах сетки — изломы тоже: излом куба и капсулы больше не рвётся там, где цепочка вершин сетки уходила с него. Номер грани поверхности — `Boundaries::faceOf` (`FaceHalf` — половина у шва), `Cpu::Geometry::face`, `Wgpu::generateFace`; `MeshEdge::pad0` → `kind`: `Mesh` (излом, силуэт, граница), `Outline` (только силуэт и граница), `Face` (линия между гранями, косинус угла в `first.w`).
- **сломано** Boundaries: `rounded(a, r)` скругляет выпуклые рёбра и углы в размере формы: `rounded(cube(10), 4)` остаётся кубом 10, а не 18. Форма уменьшается на радиус до примитивов (разность — вычитаемое в обратную сторону) и наращивается обратно; точно для примитивов, пересечений и разностей, объединение скругляет каждую часть отдельно; радиус больше примитива — отказ. Скругление поверх скругления берёт больший радиус. Прежнее наращивание — `inflated(a, r)` (`Shape::inflated`); в формах, где на `rounded` рассчитан размер, его надо заменить на `inflated`.
- **исправлено** Graphics: острые рёбра и углы SDF-форм — dual contouring вместо surface nets (`DualContour`): пересечения уточняются по программе, вершина ячейки — минимум QEF, нормали — градиент программы; квад делится вдоль ребра. Раньше ребро не по сетке становилось пилой, свет у него размазывался, линии изломов зигзагили с петлями. Угол треугольника на изломе освещается нормалью грани (`creaseAngle`). Построение `SdfMesh` дороже: 128³ 2.12 → 5.95 мс, 512³ 29.6 → 73.5 мс; кадр без изменений, рисование мешей с нормалями изломов — тоже (бенч `Mesh`, 1 млн треугольников: 0.80 → 0.70 мс, в пределах шума).
- **добавлено** Boundaries: `periodic(a, x, y, z)` в языке форм — период по осям (0 — без периода), `Shape::periodic`, `period()`, `repeats()`; коробка по периодической оси — период с центром в нуле. Только снаружи: операция над периодической формой — отказ с участком текста, и для операторов `+ - &` тоже.
- **добавлено** Boundaries: `Shape::bounds()` — коробка формы: точно у примитивов, объединений и пересечений; разность — коробка уменьшаемого; `smooth` — с запасом k/4, `rounded` и `shell` — на радиус и половину толщины; у `tube` и `halfspace` открытые стороны бесконечны.
- **сломано** ClassicMD, Boundaries: у `space` один параметр — форма `shape`; коробка, по которой строятся стенки, расстановка атомов и сетка соседей, выводится из формы (`Domain::spaceOf`: границы с запасом 5%, по периодической оси — период). Параметры `origin` и `size` удалены — коробка обрезала форму (`cube(10)` в 6×12×12 показывался параллелепипедом 6×10×10); ключи `space.origin`, `space.size` в конфигурации и `user/runtime.yaml` надо убрать. Периодичность — `periodic(...)` в форме; форма, открытая по оси без периода (`tube(3)`), или с разрывом на шве — отказ записи, прежняя остаётся. Конструктор `Domain(Space, Shape)` → `Domain(Shape)`.
- **сломано** Theme: палитра — только базовые цвета (`bg`, `light`, `acc`, `h`, `h2`, `a`, `a2`, `ok`, `wrn`, `err`, `mut`, `mut2`); предметные цвета — параметры своих узлов: фон сцены — `Graphics/main/background` (был `Theme/palette/scene`), метки CLI — `CLI/param_color`, `CLI/action_color` (были `Theme/palette/param`, `action`). По умолчанию они идут за палитрой ссылками из конфигурации пакетов (`packages/graphics/config/scene.toml`, `packages/cli/config/cli.toml`); без Theme остаются свои цвета. Ключи `param`/`action` убраны из палитр — в everforest, monokai и rose-pine-dawn метки CLI теперь цвета `ok`/`wrn`. В `user/runtime.yaml` ключи `Theme.palette.scene`, `param`, `action` → `Graphics.main.background`, `CLI.param_color`, `CLI.action_color`.
- **добавлено** Wgui: `WGUI_DEBUG_PORT` — DevTools-протокол Electron на loopback для проверки страницы скриптом (JS, мышь, снимки).
- **сломано** Graphics: цвета — текст `"#rrggbb"`, а не массив: `fillColor`, `edgeColor`, `hiddenColor`, `triangleColor` меша, `color` материала и света (`Lattice::Rgb` — float внутри, текст разбирается один раз при записи). В конфигурации и `user/runtime.yaml` `color = [0.55, 0.65, 0.75]` → `color = "#8ca6bf"`. Один разбор hex на всё: палитра Theme, цвета Graphics, ячейки `Data::Color` Serialization.
- **добавлено** Wgui: параметр-цвет (`#rrggbb`, и стиль палитры `#7aa2f7 bold`) в инспекторе — образец рядом с полем текста, по клику — своя палитра в пределах окна (системная Chromium открывалась за краем): квадрат насыщенности и яркости, полоса оттенка, «было/стало» (клик по «было» возвращает), поля H S B и R G B (колесо и стрелки, Shift — по 10), hex, цвета текущей палитры Theme и последние выбранные. Правка видна сразу; Esc откатывает, Enter и клик мимо оставляют. Пипетка: `EyeDropper` Chromium по всему экрану, где он работает; на Wayland он отказывает — пипетка по окнам приложения через `capturePage` Electron (сцена тоже). Флаги стиля сохраняются. У ссылки (`&bg`) — образец её значения; выбранный цвет снимает ссылку при закрытии палитры.
- **сломано** Serialization: вариант из файла пакета называется по имени файла, как остальные, а не всегда `default`; он по-прежнему выбран, пока не выбран другой. Палитра пакета Theme — `dark-modern` (`packages/theme/config/dark-modern.toml`); сохранённый выбор `palette: "default"` надо заменить на `"dark-modern"`.
- **добавлено** Палитра `monokai`. Светлые палитры: мягкие `latte`, `rose-pine-dawn`, `everforest-light` и `solarized-light`, `gruvbox-light`. Производные цвета Wgui (глубина, рамки, кнопки) и тем `compact`, `soft`, `sharp`, `terminal`, `contrast` считаются от фона и текста, а не подмешиванием белого и чёрного; `color-scheme` следует яркости `bg` — светлые полосы прокрутки и флажки.
- **исправлено** Serialization: таблица под выбором варианта дочернего узла — всегда его значения; ключ с именем варианта (цвет `light` при палитре `light`) больше не принимается за выбор.
- **сломано** Theme: цвета палитры — на дочернем узле `Theme/palette`, файлы палитр — раздел `[Theme.palette]`; выбор палитры — `Theme/palette` (был `Theme/theme`). Serialization: раздел дочернего узла выбирается на родителе, как слот. В `user/runtime.yaml` ключ `Theme.theme` надо переименовать в `Theme.palette`, цвета — перенести под `Palette.palette`.
- **добавлено** Значения пользователя против конфигурации, как в слайсерах: у значения, отличного от конфига, — ↺ в инспекторе Wgui (вернуть к значению конфига) и `↺ <значение конфига>` в CLI; «Сохранить как вариант» у узла раздела пишет все его значения файлом `user/config/<раздел>/<имя>.toml` — самодостаточно, им можно делиться — и выбирает его: значения становятся конфигом, ↺ пропадают. Serializer: `overrides`, `revert`, `saveVariant`, `changes`.
- **добавлено** Graphics: фон сцен — цвет `scene` общей палитры (`Theme/scene`); по умолчанию ссылка `&bg` на фон интерфейса, меняется с палитрой, записанный цвет снимает ссылку и остаётся своим. Раньше фон был зашит (`#1a334d`).
- **добавлено** Ссылки параметров и действий (ядро Lattice): `> scene = &bg` в CLI или Wgui — параметр берёт значение другого, `\&` — буквальный `&`; CLI показывает `scene = &bg (#1b1b1f)`, у действия — `= &имя`; инспектор Wgui — `&bg` прямо в поле вместо значения (значение — в подсказке), обновляется вживую. Serialization хранит ссылку (`scene: "&bg"`), а не значение, и восстанавливает её при загрузке.
- **добавлено** Serialization: варианты конфигурации. Раздел, определённый в нескольких файлах (`packages/<пакет>/config/` — умолчание `default`, `config/`, `user/config/`), — выбор на узле раздела — параметр с именем раздела (`[Theme]` — `theme`); смена варианта пишет значения на месте, без пересборки ветки, явные значения пользователя остаются поверх; выбор сохраняется в слое пользователя.
- **сломано** Serialization: слой проекта читает `config/` с подпапками; файл конфигурации — тот, чьи верхние ключи называют ветки runtime, остальное — данные. Один раздел в двух файлах проекта — варианты, а не слияние с предупреждением «первый сохраняется».
- **добавлено** Theme: пакет вида приложения — общая палитра консоли и Wgui параметрами `Theme/<стиль>` (`bg`, `light`, `acc`, `a2`, `ok`, `wrn`, `err`, …). Модули добавляют в палитру свои цвета (`TextTheme::define` при загрузке библиотеки — так CLI определяет `param` и `action`), страница Wgui выставляет каждый цвет переменной `--palette-<имя>`. Правка цвета сразу перекрашивает и вывод CLI, и все окна Wgui. Палитра по умолчанию: фон и зелёный акцент GUI, синий `#17a7cc` — заголовки GUI, предупреждение `#ffff55`, ошибка `#e35d5d`. `style.css` Wgui — палитра из нескольких переменных, остальные цвета выводятся через `color-mix()`. Палитра — параметры прямо на узле `Theme` и варианты раздела `[Theme]`: умолчание в `config/` пакета, готовые в `config/palettes/` (`nord`, `gruvbox`, `solarized`, `dracula`), выбор — `Theme/theme`. Темы — CSS-файлы `config/themes/` (`compact`, `soft`, `sharp`, `terminal`, `contrast`) и `user/config/themes/`, выбор — `Theme/style`; сниппеты — маленькие правки поверх темы в `config/themes/snippets/` (`large-text`, `no-tab-close`) и `user/config/themes/snippets/`, флажок `Theme/<имя>`; правка файла видна без перезапуска.
- **сломано** CLI: параметры цветов переехали из `CLI/theme/*` в `Theme/*`; для правки цветов в `[Startup]` нужен `Theme = "on"`.
- **добавлено** Wgui, Graphics-wgui: кадры сцены без копии на Linux — источник рисует в буфер GPU (dmabuf из GBM, импортированный в Dawn), дескриптор идёт в главный процесс Electron по локальному сокету рядом с WebSocket (`WGUI_HANDLES`, нативный модуль `handles.node`), страница показывает тот же буфер через `sharedTexture`. `FrameSourceAPI` — `share`, `released` и `Frame::shared`; `frames` протокола — поле `shared`. В браузере, на Windows и macOS кадры по-прежнему копией; параметр `delivery` источника (`shared`/`copy`) переключает путь на лету; без буферов источник сам переходит на копию. Две панели при 75 Гц: CPU 241 % → 71 %, кадров 68–70 → 75.
- **исправлено** Wgui: скрытая панель сцены (вкладка на заднем плане, свёрнутая группа) больше не заказывает кадры 1×1 и не держит курсор. Раньше при возврате на вкладку поле заливалось цветом одного пикселя, а контроллер камеры мог уйти к вьюпорту шириной в пиксель — вращение становилось огромным. При переключении вкладок на месте панели остаётся последний кадр прежней, пока у новой не придёт свой первый кадр, — без пустого кадра и без скачка к старой картинке. Устаревшие кадры источник не отдаёт, а первый кадр открытого потока рисует и читает в том же такте.
- **сломано** Реализация WebGPU — Dawn из Chromium вместо wgpu-native: пакет `dawn` (`xmake/repo`) берёт готовую сборку с GitHub и собирает одну разделяемую `libwebgpu_dawn.so` в `lib/` корня приложения. `Wgpu::Timer::pass`/`renderPass` и `RenderPass` принимают `WGPUPassTimestampWrites`. Dawn даёт общую память текстур и барьеры — путь кадра Wgui без копии. Пока только Linux: рецепт для Windows и macOS не написан. Большая запись (`writeBuffer` от 1 МБ) идёт кусками по 8 МБ через свои переиспользуемые промежуточные буферы, а не путём Dawn, который выделял память на каждую запись; построение `SdfMesh` быстрее на 21–32 %.
- **добавлено** Wgui: `FrameView` — общий канвас кадров любого источника на GPU (3D-сцена, график, картинка) со слотом для элементов управления панели, и редакторы параметров `ParamRow`/`ParamEditor` в общем модуле `wgui` (переехали из Lattice-wgui). Панель кадров объявляется одной строкой `frames: "<Пакет>::<Реализация>"` в `panels.js`; `frames` протокола принимает `source` — какая реализация рисует. При изменении размера панели прежний кадр до прихода нового остаётся пиксель в пиксель по центру — обрезается поровну с двух сторон, — а не чернеет и не растягивается.
- **добавлено** Wgui, Graphics-wgui: панель «Сцена» — вьюпорт сцены обычной панелью, а не только под сеткой окна. Панелей сколько угодно, у каждой своя камера: выбор камеры в углу панели, мышь над панелью двигает её камеру. Источник кадров панели — под её узлом `Panel` и живёт вместе с ней, выбор камеры сохраняется в слое пользователя.
- **сломано** Wgui: протокол 2 — операции `frames`, `shown`, `pointer`, `stopFrames` принимают `area` (имя окна или панели) вместо `window`, у `frames` есть `panel`.
- **добавлено** Graphics: камеры сцены — кандидаты выбора только для её вьюпортов (`candidates<Camera>()` ядра): камеры из `compose` и из конфигурации (`[Graphics.main.Camera.top]`, реализация `Graphics::Camera`). С двумя камерами и больше у сцены появляется выбор `camera`, у каждого вьюпорта — свой.
- **сломано** Graphics: камера сцены называется `front`, а не `camera`: имя совпадало с параметром выбора камеры. Ключи `Graphics.main.camera.*` слоя пользователя → `Graphics.main.front.*`.
- **исправлено** `Serializer`: выбор среди детей (`camera` сцены), который появляется только со вторым ребёнком из той же конфигурации, применяется после их сборки, а не пропускается как неизвестный ключ.
- **добавлено** Graphics: `rotationSpeed` контроллера камеры — множитель вращения мышью, по умолчанию 1,5 (вращение быстрее прежнего).
- **добавлено** Wgui: сцена под сеткой окна — настоящий кадр рендера вместо заглушки. Цикл Wgui идёт тактами экрана страницы, как цикл окна Shell: ввод, затем кадры; Graphics-wgui рисует вьюпорт сцены в текстуру и читает без ожидания GPU, кадр уходит бинарным сообщением. Тип `FrameSourceAPI` в `Wgui.api`, операции `frames`, `shown`, `pointer`, `stopFrames`; цель биндов Wgui — контроллер камеры сцены.
- **исправлено** Actions: бинды находят экспорт на каждом тике, а не хранят его: замена реализации слота (`controller FreeCamera`) роняла runtime — роутер обращался к экспортам ушедшего объекта.
- **исправлено** Graphics: сдвиг и вращение камеры меряются по настоящему размеру вьюпорта, а не по запасным 1280×720 — сдвиг идёт за мышью пиксель в пиксель при любом размере окна.
- **исправлено** Shell: `cursor` окна — глобальный параметр; после отделения сцены бинд `MousePos` его не находил.
- **исправлено** Wgui: мышь над пустыми местами раскладки областями доходит до сцены — её перехватывал контейнер сетки `.stage`.
- **сломано** Graphics: сцена отдельно от кадров. Сцена — ветка `Graphics:main` из `[Startup]` (`Graphics.main = "on"`), а не дети вьюпорта окна; ключи `config/Scene.toml` переехали из `[Shell.render.*]` и `[Shell.render.main.*]` в `[Graphics.main.*]`, слоты `lighting` и `controller` — у сцены. Окно Shell вкладывает `Graphics::WindowFrame`: его вьюпорт строится под сценой, камера — фокус среди камер сцены. `Render` рисует в `FrameTarget` (поверхность окна или текстура), контроллер один на сцену и двигает камеру вьюпорта под курсором. В слое пользователя ключи `Shell.render.*` больше не применяются.
- **сломано** Wgui: раскладка областями — одна модель вместо трёх механизмов. Хранятся только панели, пустые места строятся из того, что они оставили; двигаются, толкают и упираются только панели (минимум, край окна, свёрнутая полоска). Что тянется, решается при нажатии: обычно — склеенные края линии, Ctrl — панели под курсором (на стыке двух отъезжает та, что отступает), Shift — через перекрёстки; направление можно менять в том же перетаскивании. Магнит — только при отпускании, ближе 8 px. Разведение панелей двойным кликом убрано.
- **исправлено** Wgui: страницы `wgui://` отдаются без HTTP-кеша, а при запуске он очищается — после сборки или обновления загружалась старая страница из кеша Chromium.
- **исправлено** Wgui: при запуске группы не съезжают — Dockview загонял их в ещё маленький корень окна, и до первого перетаскивания они стояли не на своих местах. Свёрнутая полоска с закладками справа больше не пустая: группа не держит ширину минимума панелей, и закладка видна и разворачивает её.
- **исправлено** Wgui: с Ctrl отрывается участок, заданный панелями: у пустого места — весь край панели, между двумя панелями — их стык; панель тянется и в пустое место, раньше такой отрыв ничего не делал.
- **исправлено** Библиотеки с общим состоянием — Async, Tasks, Transfer, Transfer.cpu, Transfer.wgpu, Wgpu и wgpu-native — разделяемые и лежат по одной копии в `lib/` корня приложения (на Windows — рядом с ним), а не вшиты в каждый пакет; пакеты стали меньше, на Windows GPU-устройство и пул больше не расходятся по копиям в разных DLL. В старом каталоге сборки удали `build/lib/lib{Async,Tasks,Transfer,Transfer.cpu,Transfer.wgpu,Wgpu}.a`: иначе линкер возьмёт их вместо разделяемых.
- **исправлено** Симуляция больше не падает с `no free buffer for field 'Pos'`: `Data::Publication` не просит новую версию, пока прошлая не доставлена, — каждый запрос держал свой буфер, и шаги быстрее обслуживания host-потоком занимали все буферы поля.
- **исправлено** `Tasks::Loop` после исключения шага перестаёт обслуживать очередь: команды идут у вызывающих, а не ждут ушедший поток; раньше чтение экспортов упавшей симуляции и остановка приложения зависали до второго SIGTERM.
- **исправлено** `Serializer`: раздел слоя проекта для пакета, ветка которого не запущена (`[Shell.render]`, `[ClassicMD.space]`, `[CLI.keys]`), больше не собирает её на пробу. Раньше так появлялись лишние ветки `Shell:render` со скрытым окном GLFW («default 0.1.4» на панели задач), `ClassicMD:space` и `CLI:keys`.
- **исправлено** Wgui: окна Electron называются `LatticeLab` (app id и класс), поэтому в панели задач одна запись с иконкой `LatticeLab.desktop`, а не отдельная «electron»; данные Electron теперь в `~/.config/LatticeLab`.
- **сломано** Бинды: `config/Shell/keybinds.toml` → `config/Input/binds.toml`, раздел `[binds]`, `KeybindsLoader` из Shell → `BindsLoader` в Actions (узел `binds`). Клавиши называются значениями `code` W3C UI Events (`KeyW`, `ControlLeft`, `Digit1`), модификаторы любой стороны — `Control`, `Shift`, `Alt`, `Meta`; прежние `W`, `Ctrl`, `LCtrl` не работают.
- **добавлено** Wgui: горячие клавиши и мышь над сценой работают с экспортами через бинды, как в окне Shell; команда протокола `input`.
- **сломано** Сборка идёт в корень приложения `build/<mode>/<plat>/LatticeLab/` с раскладкой поставки: пакеты, шейдеры, `config/`, собранный веб; на Linux и macOS ресурсы — ссылки на исходники. Запуск — `xmake run LatticeLab` или из этого каталога; слой пользователя теперь в его `user/`. Поставка копирует корень.
- **сломано** Wgui: своих панелей больше нет, их добавляют пакеты реализацией `PanelSet` (`wgui/PanelSet.hpp`, цель `Wgui.api`) и файлами `web/*.vue` с `panels.js`; модуль собирает `Wgui.web`. Дерево и инспектор — пакет `Lattice-wgui`, сцена — `Graphics-wgui`; без них окно Wgui пустое.
- **исправлено** `Serializer` пересоздаёт дочерние узлы, собранные из каталога во время работы, а не только заданные конфигурацией.
- **добавлено** Автосохранение слоя пользователя: раз в 30 секунд при изменениях (`StdIo/autosave.interval`) и всегда при штатном выходе.
- **добавлено** Wgui: раскладка областями (ключ `areas` в `composition.toml`) с раскладками без сквозного разреза, отрывом участка линии, растягиванием за угол и подстройкой под размер окна.
- **исправлено** Wgui: режим переноса закладки больше не зависает после её переезда, из-за этого пропадали разделители и сцена переставала получать мышь.
- **сломано** Wgui: параметр `background` окна и ключ `background` в `composition.toml` удалены; если он мешает запуску, убери его из `user/runtime.yaml`.
- **добавлено** Wgui: у всех окон общий заголовок; панели смыкаются разделителем и разводятся двойным кликом, сцена видна через пустые места; вид и край закладок — в меню закладки.
- **добавлено** Wgui: сворачивание групп панелей в полоску закладок, иконки закладок.
- **добавлено** Восстановление окон Wgui при запуске: размер, состояние и позиция, на KDE Wayland — через скрипт KWin и D-Bus (на Linux нужен `libdbus-1`).
- **добавлено** Формат JSON в StdIo: `JsonParser` и преобразование `Lattice::Value` (`stdio/Json.hpp`).
- **добавлено** Пакет `Wgui`: веб-интерфейс на Vue и Dockview в окне Electron (системные 42 и 43 или `WGUI_ELECTRON`), запуск и остановка из runtime; окно без рамки, композиция с фоновым слоем в `composition.toml`, раскладка сохраняется в `user/runtime.yaml`, панели и окна — узлы дерева; сервер на loopback, панели дерева и инспектора: живые значения, запись параметров, вызов действий.
- **добавлено** Проект и план GUI; сравнение основ и хостов, проверка передачи GPU-кадра в Electron без копирования.

- **добавлено** Узел `Nodes/topology`: граф Topology своей ноды из её устройств и сетевых рёбер к готовым нодам
  (паспорт и замер ping/`databench` рядом), рассылка кусков по Control с пересылкой дальше соседей; команды
  `topology` (таблица связей: транспорт, паспорт и бенч рядом, встречные рёбра одной строкой: `⇄` независимые, `↔` зависимые, `→` односторонние) и `route`.
- **добавлено** В topology — настоящий линк: PCIe GPU (`pcie 3.0 x16`) и сетевая карта до ноды (`lan 1G`, `wifi`) с номиналом вместо умолчаний; Wi-Fi — зависимая связь. Нужно ядро с новым `lattice-sysinfo`.
- **сломано** Пакет `Bench` (`packages/latticebench`) стал `Checks` (`packages/checks`), узел — `Runner:run`: единый запуск проверок, включён по умолчанию.
- **добавлено** Бенчи рёбер как часть рантайма: `measure` в `Nodes/Router:topology` меряет GPU по направлениям библиотекой бенчей и заполняет столбец bench.
- **добавлено** Команда `carry` в `Router:topology`: настоящая передача от устройства этой ноды до устройства другой через `Transfer::Route` с обеих сторон.
- **добавлено** `Transfer::Route`: цепочка `Link` через промежуточные домены одним объектом.
- **добавлено** `measure <нода>` в `Router:topology` меряет сетевое ребро в одну сторону через `Transfer.fabric`; полосу ребра задаёт он, а не `databench`.
- **добавлено** `Transfer.fabric`: тот же `Link` между нодами через Fabric, CPU → CPU, потребитель сам запрашивает диапазоны.
- **добавлено** Копия между хостом и GPU идёт кусками (`Wgpu::Limits::chunkBytes`, 4 МиБ): шина работает, пока хост копирует соседний кусок.
- **добавлено** `measure` показывает этапы копии (память, шина) и независимость встречных передач; `TransferStats::hostCopyNanoseconds`.
- **добавлено** Команда `sysinfo` в CLI: сводка о машине, как при старте.
- **исправлено** Сводка при старте показывала версию 0.0.0: версию теперь задаёт приложение.
- **сломано** `Node::describe` и `Node::databench` отдают структуры (`Description`, `DataBench`), текст строит `compose.cpp`.
- **добавлено** Правило «данные отдельно от представления» в Rules и антипаттерн «Строка вместо данных».

- **добавлено** `libs/topology` — модель устройств, рёбер-транспортов и общих ресурсов: маршрут по размеру
  данных, оценка одновременных передач с делением полосы; кусок ноды целиком с версией (`summary`/`apply`),
  отрезок неизвестного куска — от его владельца; у ребра паспорт (`cost`) и замер (`measured`), маршрут берёт замер.

- **добавлено** Бэкенд Fabric `ucx://` (Linux, системный UCX, `--fabric_ucx=n` — без него): active messages,
  rendezvous прямо в буфер получателя; тесты Fabric идут для каждой собранной схемы.

- **сломано** API Fabric зафиксирован: `Endpoint(listen)` и `connect(address, token)` с адресом `tcp://host:port`
  вместо хоста и порта, `address()` вместо `port()`; отказы — `Fabric::Error` с кодом (`Closed`, `Refused`,
  `TooLarge`, `DoesNotFit`, `Cancelled`, `Unsupported`, `Address`). Протокол 2: сообщения идут кадрами по
  1 МиБ, большое сообщение не задерживает другие теги.
- **добавлено** Fabric: `Peer::cancel(tag)`, `receive(tag)` в собственный буфер, `stats()`, `Endpoint::serve(wait)`.

- **добавлено** Ноды обмениваются данными через Fabric: порт `data` (по умолчанию `listen` + 1), соединение
  поднимается запросом по каналу команд и закрывается с нодой; `databench <размер>` — круг и полоса до
  другой ноды. Данные не шифруются.

- **добавлено** `libs/fabric` — объёмные данные между нодами: `Fabric::Endpoint` и `Peer`, `send`/`receive`
  с тегом из host-памяти вызывающего и в неё поверх TCP (standalone asio), соединение по одноразовому
  `Token`; круг 16 Б ~20 мкс, 1 МиБ 0,31 мс на loopback.

- **исправлено** Планы: Execution разделён на Data, Execution и Cluster; готовые задачи свёрнуты
  в строку, готовые блоки — в конце файла; в Roadmap не больше двух блоков «в работе».

- **исправлено** Документация согласована с текущим шагом ClassicMD: схемы интеграторов,
  поля частей и ограничения публикации, TCP/UCX, прогресс работ и статусы Roadmap;
  заменённые решения в планах отмечены явно, Кулон отделён от возможностей текущего пакета.

- **сломано** Ядра половин интеграторов — обычные классы `Integrators::Cpu::VerletPredict`,
  `VerletCorrect`, `KdkKickDrift`, `KdkKick` и те же в `Integrators::Wgpu`, без шаблона `Half` и
  специализаций; `Integrators::Timestep` удалён — модели половин держат `const float& dt`
  схемы (`Scheme::dt`).
- **сломано** `ParticlePublisher` удалён: `ParticleSource<Kind>` публикует поля `Pos` и вида частей
  читателям без копии (`Data::Publication`), `ParticleSourceAPI::particles()` — публикация.
  `Spheres` рисуют по частям из одного-двух полей части (`Spheres::Part`); у `Attribute` —
  номер поля, у шейдера — вторая привязка элементов.
- **добавлено** `Data::Publication` — поля таблицы для читателей в согласованной точке;
  `FieldInput` над публикацией.
- **сломано** Одна таблица вместо трёх: `Data::SoA`, `NamedSoA`, прежние `Data::Table`,
  `TableInput`, `TableView`, `ColumnsBlock` и `Data::Parts` удалены. `Data::Table` — части и поля
  из колонок любых типов (по тегу или во время работы), версии на (поле, часть), рост ёмкости
  (`reserve`); буфер поля — блоки колонок, заголовок со строками в конце. `Data::Rows` — таблица
  одной части как `Lattice::Table` со строками по ключу; `Data::FieldInput` — поле в домене
  читателя. `AtomData` — `Rows` с одним полем; `ParticleSourceAPI` отдаёт таблицы частиц и видов,
  рендер читает поля без копии видов. TSV-справочники — раздел `[Rows]`.
- **добавлено** `Transfer::Versions::relayout` — новая раскладка следующих версий.
- **сломано** Удалены шаг над одной таблицей и его стадии: `ParticleDynamics::ParticleStorage`,
  `BoundaryCondition`, `ForceField`; `Boundaries::Cpu::PeriodicWrap`, `HardWalls`, `SoftWalls`,
  `Boundaries::ParticleLayout`; `ForceFields::Cpu::PairForces` (`StableStep` — у
  `ForceFields::Pairs`); `Integrators::Verlet` и `KDK` над таблицей. `Walls` и `wrapPositions`
  — только над колонками строк. Теги полей — `particledynamics/Fields.hpp`. Замеры прежнего
  шага — прогоны `lbm` r0019–r0021.
- **добавлено** Программа шага: `Parallel::build(stages, parts)` — инструкции «стадия × часть»
  со ссылками на инструкцию-производителя или версию начала шага (`Parallel::StepStart<T>`);
  `Parallel::Cpu::Executor` исполняет её на одной дорожке CPU прямыми вызовами.
- **сломано** `StageAccess::reads`/`writes` — `Parallel::Name` (тип тега и имя) вместо имён;
  `PartIo::input`/`output` и `Data::Parts::field` принимают и тип тега. `Parallel` и
  `Parallel.cpu` — статические библиотеки.
- **сломано** ClassicMD шагает программой по полям частей: `atoms` — `ClassicMD::Atoms`
  (4 части, таблица `atoms` больше не экспортируется), стадии — модели с ядром `cpu`
  (`Boundaries::Wrap`, `WallConstraint`, `WallForce`, `ForceFields::Pairs`), шаг — `program`
  перед `publish`. `AtomStorage` удалён, `fillRegion` пишет поля частей (`ClassicMD::place`).
- **сломано** `ParticleDynamics::IntegratorAPI` — схема с половинами-детьми (`before()`), а не
  стадия; реализация — `Integrators::Scheme`. `Integrators::Verlet`/`KDK` над таблицей —
  `Lattice::PipelineAPI`. `Integrators::PrevForce` — `Parallel::StepStart<Force>`.
  `ParticlePublisher` публикует поля частей (`Particles`).
- **сломано** `Wgpu::GpuSoA` и `Boundaries::Wgpu::GpuWalls` удалены: на GPU стенки — ядра стадий
  над полями частей; `Wgpu` не зависит от `Data`. `Boundaries::Wgpu::GpuDistances` удалён:
  сверка машины геометрии GPU с CPU — в тестах. Бенч `Walls/ConstrainOffload` удалён.
- **добавлено** `Parallel::Wgpu::KernelAPI::timer` — время проходов ядра на GPU.
- **добавлено** Ядра стадий на GPU над полями частей: `Parallel::Wgpu::KernelAPI`, `PartIo`,
  `Uniforms`; половины Verlet и KDK (`Integrators.wgpu`), `Boundaries::Wgpu::Wrap`,
  `WallConstraint`, `WallForce`, `ForceFields::Wgpu::Pairs` (`ForceFields.wgpu`). Совпадают с CPU
  с точностью округления.
- **добавлено** Стадии над полями частей: `Boundaries::Wrap`, `WallConstraint`, `WallForce` и
  `ForceFields::Pairs` с ядрами CPU; `Parallel::Cpu::run(team, kernel, io)` — строки части на
  потоках; `StageModelAPI::prepare()`; `Data::carry` — строки прежней версии поля в новую.
- **добавлено** Половины Verlet и KDK над полями частей: модели `Integrators::VerletPredict`,
  `VerletCorrect`, `KdkKickDrift`, `KdkKick` и их ядра CPU; прошлые силы — прежняя версия Force.
  `ParticleDynamics::Particles` — части с подвижными строками; у `Pos`, `Vel`, `Force` — `Columns`.
- **добавлено** `Parallel::StageModelAPI` (доступ к полям и `Reach`), `Parallel::PartIo` и
  `Parallel::Cpu::KernelAPI` — ядро стадии над строками одной части; `Parallel.cpu` зависит от Data.
- **добавлено** `Data::Parts`: части строк с полями, у поля каждой части свои версии
  (`Transfer::Versions`); виды полей `Data::Cpu::read/write<Tag>` и `Data::Wgpu::FieldView`.
- **добавлено** `Transfer::Versions`: версии одного Dataset в доменах писателей, точная доставка
  в домен читателя (`Delivery`) без промежуточных версий; `LinkOptions::latest = false` — Link
  только точных запросов.
- **сломано** Имена без `try`: `write()`, `read()`, `acquire()`, `Parallel::Cpu::execute()` вместо
  `tryWrite`, `tryRead`, `tryAcquire`, `tryExecute` (Transfer, Data, Geometry, Parallel).
- **сломано** `Boundaries::Cpu::Domain`: `setBox` → `setOrigin`, `setSize`; `setShapeText` разбирает
  текст; умолчание — `cube(10)` в коробке [-2, 2). `WallLaws::changed()` удалён: сеттеры законов
  сами перестраивают стенки. Неверное значение — `std::expected` с причиной.
- **сломано** ClassicMD: `compose.cpp` — оглавление из `compose<Ветка>`, параметры — сеттеры классов.
- **сломано** ClassicMD — только композиция: класса `ClassicMD` нет. Шаг — конвейер `step`:
  слот `integrator` (сама стадия), затем `publish` — `particles` и `boundaries`; то, что интегратор
  запускает между половинами, — `interactions` (было `step`). `ParticleDynamics::IntegratorAPI` —
  стадия (`run()` вместо `step()`).
- **добавлено** Стадии публикации: `ParticleDynamics::ParticlePublisher<Kind>` (`ParticleSourceAPI`)
  и `Boundaries::Cpu::BoundaryPublisher` (`BoundarySourceAPI`).
- **сломано** `ClassicMD::Domain`, `WallLaws`, `HardWalls`, `SoftWalls` → `Boundaries::Cpu::…`
  (`boundariescpu/`); `ClassicMD::fillRegion` — в `classicmd/FillRegion.hpp`.
- **добавлено** `Async::Job` — работа: завершение, ленивый прогресс, отмена; `Transfer::Operation::job()`.
- **добавлено** `Tasks::Loop`: шаг на потоке-владельце очереди — команды между шагами, период;
  `runSteps` возвращает работу. Сервис ветки ClassicMD.
- **сломано** ClassicMD: цикл, `runSteps` и сервис — у `Tasks::Loop` (объект ветки), симуляция —
  узел `simulation`, `ClassicMD::run()` — один шаг (`PipelineAPI`); действия `progress` у ветки
  больше нет — `run <steps> --watch` следит за работой прогона; мёртвый параметр `cell_size` удалён.
- **сломано** CLI: `--watch` следит за работой, которую вернуло действие, а не за действием
  `progress` узла; команда без работы — «Nothing to watch».
- **добавлено** Стадии с объявленным доступом: `Parallel::StageAPI` (`access()` — колонки чтения и
  записи), конфликт стадий и `Parallel::waves`; `ForceField` и `BoundaryCondition` — такие стадии.
- **сломано** `ClassicMD::PairForces` → `ForceFields::Cpu::PairForces`, `ClassicMD::PeriodicWrap` →
  `Boundaries::Cpu::PeriodicWrap` (берут `Boundaries::Space`, а не `Domain`).
- **добавлено** `Wgpu::Kernel`: вычислительное ядро, привязки группы 0 и размер рабочей группы
  читаются из WGSL; `Data::Wgpu::run` — ядро над версиями массивов без ручных completion.
- **сломано** `Boundaries::Wgpu::GpuWalls::WorkgroupSize` удалён: размер группы — в шейдере.
- **добавлено** `Data::TableInput`: последняя версия выбранных колонок таблицы в домене
  читателя со смещениями и ёмкостью её раскладки — читатель не следит за раскладкой.
- **сломано** `Data::Table::tryWrite(rows)` вместо `tryWrite()` и `Write::resize`.
- **сломано** Обслуживание асинхронной работы — `serve()` вместо `progress()`: `Transfer::DomainAPI`,
  `Transfer::ServeAPI` (было `ProgressAPI`), `Wgpu::Device`. `progress()` теперь только отчёт
  «сколько сделано» (`Async::ProgressAPI`).
- **сломано** Data и Geometry: владелец, view и вход — отдельные файлы (`TableView.hpp`,
  `TensorView.hpp`, `datawgpu/ArrayView.hpp`, `datawgpu/ArrayInput.hpp`, `geometry/MeshInput.hpp`);
  выбор колонок `Table::View` → `Table::Columns` (`indices()` вместо `columns()`),
  `ParticleSourceAPI::particleView()` → `particleColumns()`.

- **сломано** Tasks: `Pool` — арена oneTBB; параметр `spin` удалён из `Pool` и `CpuDevice`, в
  ответе `pool` устройства ноды больше нет `spin`. Работы из разных потоков и работа внутри
  части пула идут одновременно, а не по очереди.

- **сломано** Algorithms: `reduce`, `exclusiveScan`, `inclusiveScan` принимают `Tasks::Team` вместо
  `pool, workers`, размер блока — константа `Blocks::size`; описания `Scan`/`Reduce` и
  `Algorithms::Cpu::tryExecute` удалены. **добавлено** `Algorithms::Cpu::copy`.

- **добавлено** Nodes: нода готова на старте — `self.toml` с `name` и `listen = "tcp://*:7401"`,
  ключи, сеть слушает до первой команды; занятый порт — ошибка с причиной.
- **добавлено** Nodes: маяк в локальной сети (UDP multicast `239.255.74.1:7400`), `nearby`,
  адрес известной ноды обновляется по маяку.
- **добавлено** Nodes: `connect <имя>` по маяку; незнакомая нода ждёт ответа — сразу
  `Node:<имя>` со статусом `connecting`, её `trust` ∈ {reject, once, trust} — ожидающий выбор;
  `trust` есть у каждой чужой ноды и меняется в любой момент.
- **сломано** Протокол нод: нода, которой не доверяют, не получает отказ сразу, а ждёт ответа
  (`ask = false` — прежнее поведение).
- **добавлено** Nodes: другой экземпляр программы на той же машине — другая нода: именованная
  ветка (`Nodes.second = "on"`) — свой каталог `user/nodes/second/`, имя и свободный порт.
- **сломано** Nodes: `connect` принимает только имя из `nearby`; ноду без маяка — файлом.
- **добавлено** Удалённая сессия CLI: `session <нода>` в `/Nodes` — терминал этой ноды работает
  с CLI той; там — `ChannelTerminal` в ветке CLI.
- **добавлено** Nodes: `devices` — все ноды и их устройства деревом; нода сообщает о себе доверенным
  при подключении и при изменении (сообщение `Summary`).
- **добавлено** ClassicMD: закон стенок `law ∈ {hard, soft, open}` и мягкий слой — `stiffness`,
  `range`, `exponent` в `space/laws`.
- **добавлено** `libs/forcefields`: Леннард-Джонс; ClassicMD — стадия `step/forces/lj` (`epsilon`,
  `sigma`, `cutoff`), атомы расставляются не ближе σ.
- **сломано** ClassicMD: шаг интегратора по умолчанию 0.002 вместо 0.01 — с Леннард-Джонсом при
  0.01 атомы разлетаются.
- **добавлено** Tasks: `Team::forRows(rows, rowCost, kernel)` — строки дороже потоковых делятся раньше.
- **исправлено** Рендер: частицы не доходили до GPU — память устройств снова обслуживается в
  каждом `maintain` (копия на GPU начинается и завершается только там); в окне был один фон.
- **исправлено** Конфигурация: коробка пространства вмещает сосуд `cylinder(5, 10)` — стенки
  строятся только внутри коробки и не были видны.
- **исправлено** CLI: `logo` — вывод команды, а не строка лога: виден только в терминале, который его вызвал.
- **исправлено** Shell: без дисплея окно не создаётся — ошибка с причиной, а не падение процесса.
- **добавлено** Сборка: ядро по номеру релиза или хешу коммита, `xmake lattice-update`.
