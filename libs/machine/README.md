# Machine: узел и его устройства

Библиотека без runtime: машина и её устройства как обычные объекты. В дерево их ставит
пакет [Nodes](../../packages/nodes/README.md).

| Цель | Что внутри |
|---|---|
| `Machine` | `Node` — описание машины, как его собирает `lattice-sysinfo` (`info()`: процессоры, память по узлам NUMA, GPU), и события доставок; `DeviceAPI` — устройство и его память; `CpuDevice` — узел NUMA как домен host-памяти; `Events` — очередь доставок на host |
| `Machine.wgpu` | `GpuDevice` — устройство WGPU из общего `Wgpu::Instance` (`adapterInfo()`: имя и PCI-идентификаторы) и его память как домен |

```cpp
Machine::Node node;
Machine::CpuDevice cpu{node.info().memory.nodes.at(0), {1}, node.events(), true};
Machine::GpuDevice gpu{std::make_shared<Wgpu::Instance>(), {2}, node.events()};
Transfer::Input positions{source, gpu.memory()};
node.serve();                                  // доставки — на host, раз за maintain
```

`Machine` не зависит от GPU: симуляция подключает её без `Machine.wgpu`.
