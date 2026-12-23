# Compute

Инфраструктурный пакет Lattice: единый сервис-владелец `Compute::Runtime` на процесс. Отдаёт
`Compute::ComputeAPI` через Context (`root.mount<Compute::ComputeAPI>()`): каталог реализаций ядер
(`KernelRegistry`) и RAII-программы (`createProgram` → `ProgramHandle`), автоматически синхронизирует
устройства `Machine::CpuDevice` / `Machine::GpuDevice` из `Nodes`, лениво доносит изменённые
`Data::Uniform` / `Data::Array`, перебалансирует таблицы с `PartitionPolicy::Rebalance`,
перекомпилирует при смене размещения/устройств, ведёт политику (`Manual` | `HEFT`) и публикует
неизменяемые снимки таблиц устройств, ядер, программ, размещения и дочерние узлы `Compute::Program`.

## Граница

- **Слой:** инфраструктурные пакеты.
- **Зависит от:** `Compute.cpu`, `Compute.wgpu`, `Topology`, `Lattice` (зависимость пакета — `Nodes`).
- **По договорённости в runtime:** читает кандидатов `Machine::CpuDevice`, `Machine::GpuDevice` и `Topology::TopologyAPI` через Context.
- **Отдаёт:** ветку `Compute` [service] с `Compute::ComputeAPI`, слотом `policy` (`Manual` | `HEFT` с таблицей `model` у `HEFT`), параметрами `timings` и `programs_count`, глобальными таблицами `devices`, `kernels`, `placement` и автосинхронизируемыми дочерними узлами `Compute::Program` на каждую активную программу (`parts`, `data` с типом/доменом/резидентностью/буферами пула и редактируемым `max_buffers`, `functions` с явными шагами `run`/`copy` и диапазонами `[start_us, end_us, dur_us]` через аппаратный `Wgpu::Timer`, `edges`, счётчики шагов, `in_place`, `cow`, `cross_domain_copies`).
- **Не делает:** не владеет таймерами/циклами симуляций, не владеет буферами предметных моделей (`Data::Table`, `Data::Uniform<T>`, `Data::Publication`) и не дублирует железо `Nodes`.

```text
Compute [service]              Compute::Manager (ComputeAPI), timings, programs_count,
│                              таблицы: devices | kernels | placement
├── policy                     слот Compute::PolicyAPI: Manual | HEFT (warmup_steps, replan_interval, hysteresis, reprofile, таблица model)
└── Program:<name>             дочерний узел Compute::Program каждой активной программы:
                               params (program, phase, steps, actual_us, predicted_us, hz, replans, in_place, cow, cross_domain_copies),
                               таблицы: parts | data (max_buffers редактируемый) | functions (kind: run/copy, start_us, end_us, dur_us) | edges
```
