# Границы модулей

Развести то, что срослось не по смыслу: пакет зависит от пакета ради контрактов, общий
алгоритм заперт в одной симуляции, пакет-монолит, мёртвый код. Правила раскладки —
[Rules.md](../Rules.md), устройство — [Architecture.md](../articles/Architecture.md).
`libs/transfer` здесь не трогаем — у него свой [план](DataTransfer.md).

Целевая карта:

```text
libs        stddata, tasks, wgpu
            platform          контракты окна и кадра (из Shell)
            boundaries        форма, язык форм, стенки, граничные условия и Domain; .cpu/.wgpu
            meshing           SDF → сетка (из Graphics)
            render            растеризация и сцена на wgpu (из Graphics)
            particledynamics  хранилище и контракты шага, ParticleSourceAPI
            integrators, forcefields
packages    classicmd (атомы, симуляция), graphics (вьюпорты, камеры), shell (GLFW, ввод),
            cli, actions, stdio (форматы), serialization, wgpu, bench
```

## 1. Мёртвый код

- [x] `libs/particledynamics`: удалить `IThermostat` (ссылается на несуществующий `StepContext`) и `INeighborSearch` — не используются
- [x] `libs/particledynamics`: `NeighborList` (не собирается), `SpatialGrid`, `SpatialIndexAPI` — удалить вместе с тестом; вернутся с сеткой соседей по `Space` ([границы](Boundaries.md))
- [x] `libs/integrators`: `StepOps.hpp` удалён; `KDK` — реализация `IntegratorAPI` (kick-drift-kick), в ClassicMD — второй вариант слота `integrator`, тест против Верле на пружине
- [x] `packages/forcefields` (закомментированный `xmake.lua`, `LJForceField` старого образца) — удалить; LJ переписывается в `libs/forcefields` (п. 6)
- [x] `packages/graphics`: `TestObject` — из кода продукта в `tests/`

## 2. Контракты окна и кадра — `libs/platform`

`Graphics.core` зависит от `Shell.core` ради `WindowAPI`, `NativeWindow`, `FrameAPI`: рендер
нельзя собрать без GLFW.

- [ ] `libs/platform` (только заголовки): `WindowAPI`, `NativeWindow`, `FrameAPI`, контракты клавиатуры и мыши, которые им нужны
- [ ] Graphics и Shell зависят от `platform`, не друг от друга; Shell — реализация (`GlfwWindow`, ввод, keybinds)
- [ ] Проверка: `Graphics.core` собирается без `Shell.core` и GLFW

## 3. Serialization — свой пакет

Сериализатор собирает пакет `StdIo` (`config`, действия `load`/`save`): форматы знают о
сохранении состояния runtime — зависимость перевёрнута.

- [ ] Пакет `Serialization` с `compose`: `Serializer` над `IOSubsystem`, найденным через Context; действия `load`, `save`, `status`
- [ ] `StdIo` — парсеры и `IOSubsystem`, без `Serialization.core`
- [ ] Запуск и тесты: конфигурация загружается и сохраняется как раньше; `[Startup]` включает оба пакета

## 4. Контракты источников симуляции

`ParticleSystemAPI` (частицы, `BoundaryView`, очередь) лежит в `particledynamics` и тянет в
него `Boundaries` и `Tasks`; рендер узнаёт о стенках через интерфейс частиц.

- [ ] `ParticleDynamics::ParticleSourceAPI` — частицы и очередь владельца
- [ ] `Boundaries::BoundarySourceAPI` — коробка, программа, версия
- [ ] ClassicMD реализует оба; Graphics берёт частицы для сфер, границы для `SdfMesh` — по отдельности
- [ ] `ParticleDynamics` не зависит от `Boundaries`; `ParticleSystemAPI` удалён

## 5. Граничные условия и Domain — из ClassicMD в `libs/boundaries`

`Domain`, `WallLaws`, `PeriodicWrap`, `HardWalls` не относятся к MD: это обвязка
«частицы + `Boundaries.cpu` + контракты шага», нужная любой симуляции частиц.

- [ ] `Domain` (коробка, форма с текстом, версия) — в модель `Boundaries`
- [ ] `WallLaws`, `PeriodicWrap`, `HardWalls` — в `Boundaries.cpu` как реализации `BoundaryCondition`; `particleLayout()` — из столбцов `ParticleStorage`
- [ ] ClassicMD — атомы, симуляция и `compose`; его тесты на стенки — в тесты `boundaries`
- [ ] Решить: `Boundaries.cpu` зависит от `ParticleDynamics` (контракты стадий) или контракты стадий опускаются в общий заголовок без хранилища

## 6. Силы — `libs/forcefields`

- [ ] `libs/forcefields`: реализации `ForceField` с раскладкой по бэкендам, как у `boundaries` (модель, `.cpu`, позже `.wgpu`)
- [ ] `SoftWalls` — из ClassicMD
- [ ] Леннард-Джонс заново под `ForceField` (без соседей — полный перебор, с бенчем); соседи — отдельным пунктом сетки
- [ ] Тесты: сила и энергия против аналитики; бенч cpu

## Потом

- [ ] Разбор Graphics: движок растеризации и сцена — `libs/render`, SDF → сетка (`SurfaceNets`, `SdfMesh`) — `libs/meshing` или `Boundaries.wgpu`; в пакете остаются вьюпорты, камеры, контроллеры и `compose`
- [ ] Имена папок пакетов по их id: `packages/latticebench` (`Bench`), `packages/wgpu` (`WGPU`)
