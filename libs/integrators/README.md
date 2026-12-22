# Integrators

Схемы интегрирования шага по времени (velocity Verlet и KDK) поверх автономного движка `Compute`.

## Граница

- **Слой:** библиотеки симуляции (`libs/`), без runtime Lattice и без `Parallel`.
- **Зависит от:** `Integrators` → `ParticleDynamics`, `Compute`; `Integrators.cpu` → `Integrators`, `Compute.cpu`; `Integrators.wgpu` → `Integrators`, `Compute.wgpu`.
- **Подключение:** `<integrators/{StepParams,Verlet,Kdk}.hpp>`, `<integrators-cpu/{Verlet,Kdk}.hpp>`, `<integrators-wgpu/{Verlet,Kdk}.hpp>`.
- **Чего не делает:** не обнуляет `Force` (за это отвечает контракт `Compute::Sum<Force>`), не знает о `particles_.mobile`, не владеет буферами и не зависит от `Lattice::PipelineAPI`.

```cpp
// Общие параметры (integrators/StepParams.hpp)
struct StepParams { float dt = 0.01f; };                  // WgslUniformCompatible

// Verlet (integrators/Verlet.hpp)
using PrevForce = Compute::Initial<Force>;                // версия Force на входе в функцию
struct VerletPredict { using Signature = void(const Pos&, Compute::Write<Pos>, const Vel&,
                                              const PrevForce&, const InvMass&, const StepParams&); };
struct VerletCorrect { using Signature = void(Vel&, const Force&, const PrevForce&,
                                              const InvMass&, const StepParams&); };

// KDK (integrators/Kdk.hpp)
struct KdkKickDrift  { using Signature = void(const Pos&, Compute::Write<Pos>, Vel&,
                                              const Force&, const InvMass&, const StepParams&); };
struct KdkKick       { using Signature = void(Vel&, const Force&, const InvMass&, const StepParams&); };

// Регистрация бэкендов в каталоге Compute::Runtime
Integrators::Cpu::registerVerlet(rt);   // "scalar", на x86_64 также "avx2" (AVX2 | FMA)
Integrators::Cpu::registerKdk(rt);
Integrators::Wgpu::registerVerlet(rt);  // "wgpu" с прогревом шейдеров из shaders/
Integrators::Wgpu::registerKdk(rt);
```

## Устройство

| Цель | Каталог | Файлы |
| --- | --- | --- |
| `Integrators` | `integrators/` | `StepParams.hpp`, `Verlet.hpp`, `Kdk.hpp` |
| `Integrators.cpu` | `integrators-cpu/` | `Verlet.{hpp,cpp}`, `Kdk.{hpp,cpp}` (`scalar` / `avx2`, `registerVerlet` / `registerKdk`) |
| `Integrators.wgpu` | `integrators-wgpu/` | `Verlet.{hpp,cpp}`, `Kdk.{hpp,cpp}` (`Wgpu::ShaderSpec`, `registerVerlet` / `registerKdk`) |

Шейдеры `shaders/{VerletPredict,VerletCorrect,KdkKickDrift,KdkKick}.wgsl` читаются при компиляции программы и раскладываются рядом с артефактами через `lab.layout`.

## Проверка

```sh
xmake build -y Integrators.tests Integrators.bench
./build/tests/Integrators.tests
./build/bench/Integrators.bench -v
```
