# Шаг симуляции и форма сосуда

Шаг ClassicMD — интегратор-слот и конвейер `step` из узлов; сосуд — узел `space` с формой
в виде строки (`rounded(sphere(25) + cylinder(5, 100), 1)`) и законами стенок. Проект
границ — [Boundaries.md](../articles/Boundaries.md); запись формы с ошибкой — [проверка
параметров](ParamValidation.md).

Дерево симуляции:

```text
ClassicMD::Universe1 [service]           шаг: integrator.step()
├── commands, data, atoms
├── space            Domain              shape (строка, свой сеттер), size, periodic
│   └── laws         WallLaws            материалы стенок: restitution [0..1], soft: stiffness, range
├── integrator       slot IntegratorAPI  Verlet: dt — predict → step.run() → correct
└── step             Pipeline            всё между половинами интегратора, по порядку детей
    ├── boundary     Pipeline            BoundaryCondition: wrap (PeriodicWrap), walls (HardWalls)
    └── forces       Pipeline            ForceField: walls (SoftWalls); позже LJ, coulomb
```

## Язык форм (`libs/boundaries`, модель)

- [ ] `parseShape(text)` → `Shape` или ошибка с позицией (код, сообщение, участок, ожидаемые имена)
- [ ] Примитивы `cube`, `box`/`rectangle`, `sphere`, `cylinder`, `capsule`, `halfspace`; операторы `+ - &`; `smooth`, `rounded`, `shell`, `move`, `rotate` (градусы), `scale`
- [ ] Тесты: каждая конструкция совпадает с формой из `Shape` на сетке точек; ошибки — с верной позицией

## ClassicMD

- [x] `ParticleDynamics::IntegratorAPI { step() }`; `Verlet(atoms, step)`: `predict` → `step.run()` → `correct`
- [x] Интегратор — слот `IntegratorAPI`, реализация `Verlet` в `lattice_package.implementations` пакета (`dt` на ней); симуляция получает его из `configure` (`setIntegrator` через очередь, между шагами), смена слота её не задевает; без интегратора шаг ничего не делает
- [x] `Domain`: коробка и `Cpu::Geometry` внутри; `origin`, `size` со своими сеттерами; смена поднимает версию границ
- [ ] `shape` строкой со своим сеттером (`parseShape`); `periodic` — когда у параметров будет `bvec3`
- [x] `WallLaws` (ребёнок `space`) — данные стенок: материалы и `Cpu::Walls`, следует версии `Domain`; `restitution [0..1]`
- [x] Контракты стадий в `ParticleDynamics`: `ForceField` и `BoundaryCondition` (оба — `PipelineAPI`); `PeriodicWrap`, `HardWalls` — граничные условия, `SoftWalls` — сила; переходник `CallStage` не нужен
- [ ] Мягкий слой и материалы по поверхностям в параметрах законов
- [x] `step` — `Pipeline` с группами `boundary` и `forces`
- [x] Переходник `Boundary` и узлы `geometry`/`walls` удалены
- [x] Имена столбцов уникальны: `Pos/Vel/Force::X` назывались одинаково (`X`), и стенки по имени писали скорость и силу в позицию; теперь тег объявляет `name` (`x`, `vx`, `fx`), `SoA` отказывает на повторе
- [x] Тесты: шаг без интегратора, отскок с восстановлением, стенки следуют за формой и законами, частицы внутри и энергия
- [ ] Тесты: смена формы сеттером, отказ на неверной формуле

## Потом

- [x] Смена варианта слота из CLI — параметр выбора ядра (`integrator Verlet`)
- [ ] Коробка из габаритов формы
