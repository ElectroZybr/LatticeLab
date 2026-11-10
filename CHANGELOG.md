# Изменения

Правила — [Версии](docs/ru/Versioning.md). Пометки: **сломано**, **добавлено**, **исправлено**.

## Не выпущено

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
