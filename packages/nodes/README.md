# Nodes: ресурсы машины

Пакет. `compose.cpp` собирает ветку этой машины из обычных классов
[`libs/machine`](../../libs/machine/README.md): объект узла и его устройства. Через
устройство потребитель получает память, в которой работает, — домен
[Transfer](../../libs/transfer/README.md) с провайдером, транспортом и обслуживанием.

```text
Nodes
└── self                   Machine::Node — описание машины (lattice-sysinfo), события доставок; обслуживание в maintain
    ├── cpu0               Machine::CpuDevice [shared, DeviceAPI] — узел NUMA 0, host: домен host-памяти
    └── gpu0               Machine::GpuDevice [shared, DeviceAPI] — устройство WGPU и его память; actions adapter, resources
```

* **Устройство CPU — узел NUMA.** На машине с двумя сокетами — `cpu0` и `cpu1`, у каждого своя
  память. Первый — устройство host-потока.
* **Один `Wgpu::Instance` на процесс.** Адаптеры всех GPU берутся из него; каждое устройство
  его удерживает, узлом он не является.
* **Как найти устройство.** Локальный доступ — по конкретному типу:
  `mount<Machine::GpuDevice>()` → `device()`, `memory()`; `mount<Machine::CpuDevice>()` →
  `memory()`. Роль `Machine::DeviceAPI` — для выбора места исполнения (`focus` ветки).
* **Закрытие.** Устройство уходит после своих потребителей: закрывает транспорт и само
  обслуживает свою память, пока она не опустошится.
