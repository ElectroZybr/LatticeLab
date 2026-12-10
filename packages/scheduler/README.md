# Scheduler: глобальный планировщик размещения

Инфраструктурный пакет Lattice: координирует размещение всех программ шага (`Parallel::SchedulableAPI`)
в дереве рантайма поверх их `PlacementTable`, считывает цены рёбер из `Topology::TopologyAPI` и
публикует прозрачные таблицы программ и замеров. Сами программы (например, `ClassicMD/step`) ничего
не знают о планировщике и политиках распределения.

## Граница

- **Слой:** инфраструктурные пакеты.
- **Зависит от:** `Parallel`, `Topology`, `Lattice`.
- **По договорённости в runtime:** находит в дереве все активные узлы `Parallel::SchedulableAPI` и `Topology::TopologyAPI` (если загружены, например, `ClassicMD` и `Nodes`), не подключая эти пакеты в `xmake.lua`. Работает и без `Nodes` (опирается на замеры `Copy` и дефолт PCIe).
- **Отдаёт:** ветку `Scheduler` со слотом `policy` (`Manual` | `HEFT`), read-only таблицами `programs` и `model` (`readBinaryWindow`) и экспортом `programs_count`.
- **Не делает:** не владеет потоками исполнения программ, не лезет внутрь шага симуляции и не вызывает `TopologyAPI` из рабочих потоков.

```text
Scheduler                  Scheduler::Manager (onMaintain / onRetire), programs_count (read-only)
├── policy                 слот PolicyAPI: Manual | HEFT (warmup_steps, replan_interval, hysteresis, action reprofile)
├── programs               Scheduler::ProgramsTable — read-only (program | phase | placement | predicted_us | actual_us | replans)
└── model                  Scheduler::ModelTable — read-only (program | stage | device | rows | us | samples)
```
