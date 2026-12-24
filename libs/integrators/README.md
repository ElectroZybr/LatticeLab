# Integrators

Схемы интегрирования шага по времени (velocity Verlet и KDK) поверх автономного движка `Compute`.

## Граница

- **Слой:** библиотеки симуляции (`libs/`), без runtime Lattice и без `Parallel`.
- **Зависит от:** `Integrators` → `ParticleDynamics`, `Compute`; `Integrators.cpu` → `Integrators`, `Compute.cpu`; `Integrators.wgpu` → `Integrators`, `Compute.wgpu`.
- **Подключение:** `<integrators/{Signature,Schemes}.hpp>`, `<integrators-cpu/{Verlet,Kdk,Register}.hpp>`, `<integrators-wgpu/{Verlet,Kdk,Register}.hpp>`.
- **Чего не делает:** не обнуляет `Force` (за это отвечает контракт `Compute::Sum<Force>`), не знает о `particles_.mobile`, не смешивает CPU и WGPU-заголовки и не зависит от `Lattice::PipelineAPI`.

```cpp
// Модель и сигнатуры (integrators/Signature.hpp, Schemes.hpp)
struct StepParams { float dt = 0.01f; };                  // WgslUniformCompatible
class Verlet : public ParticleDynamics::IntegratorAPI;    // Data::Uniform<StepParams> по значению, buildStep()
class Kdk    : public ParticleDynamics::IntegratorAPI;    // Data::Uniform<StepParams> по значению, buildStep()

// Регистрация реализаций в Compute::KernelRegistry (Runtime / ComputeAPI)
Integrators::Cpu::registerKernels(registry);
Integrators::Wgpu::registerKernels(registry);
```

## Устройство

| Цель | Каталог | Файлы |
| --- | --- | --- |
| `Integrators` | `integrators/` | `Signature.hpp` (`StepParams`, `Verlet*`, `Kdk*`, `SyncInvMass`), `Schemes.hpp` (`Verlet`, `Kdk`) |
| `Integrators.cpu` | `integrators-cpu/` | `Verlet.{hpp,cpp}`, `Kdk.{hpp,cpp}` (`scalar` / `avx2`), `SyncInvMass.hpp`, `Register.hpp` |
| `Integrators.wgpu` | `integrators-wgpu/` | header-only: `Verlet.hpp`, `Kdk.hpp`, `SyncInvMass.hpp` (`Wgpu::ShaderSpec`), `Register.hpp` |

Шейдеры `shaders/{VerletPredict,VerletCorrect,KdkKickDrift,KdkKick,SyncInvMass}.wgsl` читаются при компиляции программы и раскладываются рядом с артефактами через `lab.layout`.

## Проверка

```sh
xmake build -y Integrators.tests Integrators.bench
./build/tests/Integrators.tests
./build/bench/Integrators.bench -v
```
