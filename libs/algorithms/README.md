# Algorithms

Параллельные примитивы над массивами: reduce, scan и copy с результатом, который не зависит
от числа потоков. Модель (`Algorithms`) — общая для бэкендов группировка `Blocks`;
CPU-бэкенд (`Algorithms.cpu`) — функции над `span` с `Tasks::Team` первым аргументом.

## Граница

- **Слой:** инфраструктура.
- **Зависит от:** Tasks (`Team`); из ядра — `Lattice::Exception`.
- **Подключение:** `add_deps("Algorithms.cpu")`, `#include <algorithmscpu/Algorithms.hpp>`.
- **Не делает:** не знает версий, памяти устройств и дерева — вход и выход уже лежат в
  `span`; не выбирает потоки сам — их даёт `Team`; деление строк на потоки — `team.forRows`.

```cpp
// algorithms/Blocks.hpp — группировка, от которой зависит результат: блоки по size элементов,
// блок — parts смежных частей, всё объединяется по порядку. Константа библиотеки, а не параметр.
struct Blocks {
    static constexpr size_t size = 4096;
    static constexpr size_t parts = 8;
};

namespace Algorithms::Cpu {
// op(identity, values…) в группировке Blocks; op ассоциативна, коммутативность не нужна
template<class T, class Op = std::plus<>>
T reduce(const Tasks::Team& team, std::span<const T> values, T identity = T{}, Op op = {});
template<class T, class Op, class Map>
T reduce(const Tasks::Team& team, size_t n, T identity, Op op, Map map); // map(i) — элемент i: SoA, несколько массивов

// out[i] — op префикса до i (exclusive) или включая i (inclusive); возвращает сумму всего,
// равную reduce тех же данных; out может быть in; другой размер out — исключение
template<class T, class Op = std::plus<>>
T exclusiveScan(const Tasks::Team& team, std::span<const T> in, std::span<T> out, T identity = T{}, Op op = {});
template<class T, class Op = std::plus<>>
T inclusiveScan(const Tasks::Team& team, std::span<const T> in, std::span<T> out, T identity = T{}, Op op = {});

template<class T>
void copy(const Tasks::Team& team, std::span<const T> from, std::span<T> to); // другой размер — исключение
}
```

## Использование

```cpp
Tasks::Team team{pool};
float sum = Algorithms::Cpu::reduce(team, std::span<const float>{values});
// смещения строк CSR из их длин: offsets[i] — сумма длин до i, total — число значений
auto total = Algorithms::Cpu::exclusiveScan(team, std::span<const uint32_t>{lengths}, std::span<uint32_t>{offsets});
```

- **Воспроизводимость.** Блоки делятся между потоками команды, но считаются и объединяются
  в одном порядке: результат побитово одинаков при любом числе потоков, в том числе для float.
- **Потоки.** Сколько потоков взять, решает `Team` по размеру входа (`team.threadsFor(n)`):
  на малых входах — меньше, чем дано. Вход до одного блока считается в вызывающем потоке.
- **Scan** — два прохода: суммы блоков, затем каждый блок по порядку с суммой предыдущих. Для
  float префикс в конце блока может отличаться от начала следующего на округление: внутри
  блока порядок последовательный, а суммы блоков — по `Blocks`.

Замер (Ryzen 7 5700X, float, 16 потоков — `cpu×16`), медианы для 10 млн: reduce — accumulate
9,05 мс, cpu 2,19 мс, cpu×16 0,46–0,56 мс; scan — std 8,96 мс, cpu 11,27 мс, cpu×16 3,3–3,8 мс.
Один поток scan медленнее std: к цепочке прохода добавляются суммы блоков.

## Проверки и замеры

```sh
xmake build -y Algorithms.tests Algorithms.bench
xmake run Algorithms.tests
xmake run Algorithms.bench Algorithms
```
