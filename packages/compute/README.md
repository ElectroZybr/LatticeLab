# Compute

Инфраструктурный пакет Lattice: единый сервис-владелец `Compute::Runtime` на процесс. Отдаёт
`Compute::ComputeAPI` через Context (`root.mount<Compute::ComputeAPI>()`): каталог реализаций ядер
(`KernelRegistry`) и RAII-программы (`createProgram` → `ProgramHandle`), автоматически синхронизирует
устройства `Machine::CpuDevice` / `Machine::GpuDevice` из `Nodes`, лениво доносит изменённые
`Data::Uniform` / `Data::Array`, перебалансирует таблицы с `PartitionPolicy::Rebalance`,
перекомпилирует при смене размещения/устройств, ведёт политику (`Manual` | `HEFT`) и публикует
неизменяемые снимки таблиц `functions`, `placement`, `ops`, `edges`, `model`.

## Граница

- **Слой:** инфраструктурные пакеты.
- **Зависит от:** `Compute.cpu`, `Compute.wgpu`, `Topology`, `Lattice` (зависимость пакета — `Nodes`).
- **По договорённости в runtime:** читает кандидатов `Machine::CpuDevice`, `Machine::GpuDevice` и `Topology::TopologyAPI` через Context.
- **Отдаёт:** ветку `Compute` [service] с `Compute::ComputeAPI`, слотом `policy` (`Manual` | `HEFT`), параметром `programs_count` и таблицами `functions`, `placement`, `ops`, `edges`, `model`.
- **Не делает:** не владеет таймерами/циклами симуляций, не владеет буферами предметных моделей (`Data::Table`, `Data::Uniform<T>`, `Data::Publication`) и не дублирует железо `Nodes`.

```text
Compute [service]              Compute::Manager (ComputeAPI, onMaintain / onRetire),
│                              programs_count (read-only), таблицы: functions | placement | ops | edges | model
└── policy                     слот Compute::PolicyAPI: Manual | HEFT (warmup_steps, replan_interval, hysteresis, action reprofile)
```
