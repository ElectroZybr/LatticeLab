# Симуляция

Шаг ClassicMD, сосуд и стенки, силы и интеграторы. Проект границ —
[Boundaries.md](../articles/Boundaries.md).

## Шаг симуляции и форма сосуда

Задачи шага ClassicMD, размещения атомов в `Data::Table` и вывода в CLI — в
[packages/classicmd/TODO.md](../../../packages/classicmd/TODO.md).

## Границы симуляции

`Space`, SDF-геометрия, законы стенок, модель и бэкенды CPU/WGPU — в
[libs/boundaries/TODO.md](../../../libs/boundaries/TODO.md). Отрисовка геометрии —
[отрисовка геометрии](Interface.md#отрисовка-геометрии).

## Физика: силы и интеграторы

Новые силы, сетка соседей для взаимодействий и энергия стадий — в
[libs/forcefields/TODO.md](../../../libs/forcefields/TODO.md).

## Генераторы начальных данных

Подсистема генераторов и снятие временного `fillRegion` из `ClassicMD` — в
[packages/classicmd/TODO.md](../../../packages/classicmd/TODO.md).

## Проверка модели

Серия проверок `verify`, физические эталоны и термостат — в
[packages/classicmd/TODO.md](../../../packages/classicmd/TODO.md).
