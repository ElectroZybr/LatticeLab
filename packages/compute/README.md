# Compute

Инфраструктурный пакет Lattice: единый сервис-владелец `Compute::Runtime` на процесс. Отдаёт
`Compute::ComputeAPI` через Context (`root.mount<Compute::ComputeAPI>()`): каталог реализаций ядер
(`KernelRegistry`) и RAII-программы (`createProgram` → `ProgramHandle`), автоматически синхронизирует
устройства `Machine::CpuDevice` / `Machine::GpuDevice` из `Nodes`, лениво доносит изменённые
`Data::Uniform` / `Data::Array`, перебалансирует таблицы с `PartitionPolicy::Rebalance`,
перекомпилирует при смене размещения/устройств, ведёт политику (`Manual` | `HEFT`) и публикует
неизменяемые снимки таблиц устройств, ядер и дочерних узлов `Compute::Program`.

## Граница

- **Слой:** инфраструктурные пакеты.
- **Зависит от:** `Compute.cpu`, `Compute.wgpu`, `Topology`, `Lattice` (зависимость пакета — `Nodes`).
- **По договорённости в runtime:** читает кандидатов `Machine::CpuDevice`, `Machine::GpuDevice` и `Topology::TopologyAPI` через Context.
- **Отдаёт:** ветку `Compute` [service] с `Compute::ComputeAPI`, слотом `policy` (`Manual` | `HEFT` с таблицей `model` у `HEFT`), параметрами `default_device`, `timings` и `programs_count`, глобальными таблицами `devices` и `kernels` (`module | function | backend | variant`) и автосинхронизируемыми дочерними узлами `Compute::Program` на каждую активную программу (редактируемый параметр `parts`, `data` с типом/строками/версией/числом доменов/буферами/памятью и автоуправлением пулами, `functions` с регулярными шагами `run`/`copy`, короткими именами `name`, редактируемой колонкой `device`, расчётными `[start_us, end_us]` планировщика и замеренным `dur_us` через аппаратный `Wgpu::Timer`, `triggers` с условными подграфами `name | condition | part | ops | device [editable] | fires | last_us`, `edges` с коротким кодом `access` (`r`/`rw`/`in`/`w`/`re`), счётчики шагов, `in_place`, `cow`, `cross_domain_copies`).
- **Не делает:** не владеет таймерами/циклами симуляций, не владеет буферами предметных моделей (`Data::Table`, `Data::Uniform<T>`, `Data::Publication`) и не дублирует железо `Nodes`.

```text
Compute [service]              Compute::Manager (ComputeAPI), default_device, timings, programs_count,
│                              таблицы: devices | kernels (module, function, backend, variant)
├── policy                     слот Compute::PolicyAPI: Manual | HEFT (warmup_steps, replan_interval, hysteresis, reprofile, таблица model)
└── Program:<name>             дочерний узел Compute::Program каждой активной программы:
                               params (program, phase, parts [editable], steps, actual_us, predicted_us, hz, replans, in_place, cow, cross_domain_copies),
                               таблицы: data | functions (kind: run/copy, device [editable], плановые start_us/end_us, dur_us) | triggers (condition, device [editable], fires, last_us) | edges (access: r/rw/in/w/re)
```
