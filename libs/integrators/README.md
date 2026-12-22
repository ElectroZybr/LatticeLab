# Integrators

Схемы интегрирования шага по времени (velocity Verlet и KDK) поверх автономного движка `Compute`.

## Граница

- **Слой:** библиотеки симуляции (`libs/`), без runtime Lattice и без `Parallel`.
- **Зависит от:** `Integrators` → `ParticleDynamics`, `Compute`; `Integrators.cpu` → `Integrators`, `Compute.cpu`; `Integrators.wgpu` → `Integrators`, `Compute.wgpu`.
- **Подключение:** `<integrators/Signature.hpp>`, `<integrators-cpu/{Verlet,Kdk}.hpp>`, `<integrators-wgpu/{Verlet,Kdk}.hpp>`.
- **Чего не делает:** не обнуляет `Force` (за это отвечает контракт `Compute::Sum<Force>`), не знает о `particles_.mobile`, не владеет буферами и не зависит от `Lattice::PipelineAPI`.

```cpp
// Общие параметры и сигнатуры (integrators/Signature.hpp)
struct StepParams { float dt = 0.01f; };                  // WgslUniformCompatible

// Verlet
using PrevForce = Compute::Initial<Force>;                // версия Force на входе в функцию
struct VerletPredict { using Signature = void(const Pos&, Compute::Write<Pos>, const Vel&,
                                              const PrevForce&, const InvMass&, const StepParams&); };
struct VerletCorrect { using Signature = void(Vel&, const Force&, const PrevForce&,
                                              const InvMass&, const StepParams&); };

// KDK
struct KdkKickDrift  { using Signature = void(const Pos&, Compute::Write<Pos>, Vel&,
                                              const Force&, const InvMass&, const StepParams&); };
struct KdkKick       { using Signature = void(Vel&, const Force&, const InvMass&, const StepParams&); };

// Привязка реализаций напрямую к Compute::fn<Desc>()
auto predict = Compute::fn<Integrators::VerletPredict>("predict");
predict.impl("scalar", Integrators::Cpu::verletPredictScalar);
predict.impl("avx2",   Integrators::Cpu::verletPredictAvx2, Compute::CpuCaps::AVX2 | Compute::CpuCaps::FMA);
predict.impl("wgpu",   Integrators::Wgpu::verletPredict, &Integrators::Wgpu::kVerletPredictShader);
```

## Устройство

| Цель | Каталог | Файлы |
| --- | --- | --- |
| `Integrators` | `integrators/` | `Signature.hpp` (`StepParams`, `Verlet*`, `Kdk*`) |
| `Integrators.cpu` | `integrators-cpu/` | `Verlet.{hpp,cpp}`, `Kdk.{hpp,cpp}` (`scalar` / `avx2`) |
| `Integrators.wgpu` | `integrators-wgpu/` | header-only: `Verlet.hpp`, `Kdk.hpp` (`Wgpu::ShaderSpec`) |

Шейдеры `shaders/{VerletPredict,VerletCorrect,KdkKickDrift,KdkKick}.wgsl` читаются при компиляции программы и раскладываются рядом с артефактами через `lab.layout`.

## Проверка

```sh
xmake build -y Integrators.tests Integrators.bench
./build/tests/Integrators.tests
./build/bench/Integrators.bench -v
```
