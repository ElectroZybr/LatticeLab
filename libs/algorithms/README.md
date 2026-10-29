# Algorithms: параллельные алгоритмы

Библиотека без runtime: модель (`Algorithms`, `<algorithms/...>`) и бэкенды рядом.
Сейчас — CPU-бэкенд Reduce и Scan над локальными данными (`Algorithms.cpu`). Описания этих
операций как задач с объявленным доступом к данным (как `Parallel::Cpu::tryExecute`) и
GPU-бэкенд — следующие шаги; CPU-функции станут реализацией исполнителя.

Модель — `Blocks`: фиксированное разбиение работы, от которого зависит результат.

## CPU

`<algorithmscpu/Algorithms.hpp>`, цель `Algorithms.cpu` — Reduce и Scan над локальными данными на `Tasks::Pool`:

```cpp
float sum = Algorithms::Cpu::reduce(pool, workers, std::span<const float>{values}, 0.f, std::plus<>{});
// смещения строк CSR из их длин: offsets[i] — сумма длин до i, total — число значений
auto total = Algorithms::Cpu::exclusiveScan(pool, workers, std::span<const uint32_t>{lengths},
                                          std::span<uint32_t>{offsets}, 0u, std::plus<>{});
```

- **Воспроизводимость.** Работа делится на блоки фиксированного размера (`Blocks{4096}`)
  независимо от числа workers; блок считается `Blocks::parts` (8) смежными частями бок о бок, блоки
  объединяются по порядку. Результат побитово одинаков при любом `workers`, в том числе для float.
- **Оператор.** Ассоциативный, `identity` — его нейтральный элемент; порядок операндов
  сохраняется, коммутативность не нужна. `reduce(pool, workers, n, identity, op, map)` читает
  элемент через `map(i)` — для SoA и нескольких массивов.
- **Scan** — inclusive и exclusive, можно на месте (`out == in`), возвращает сумму всех
  элементов, равную `reduce` тех же данных; два прохода: суммы блоков, затем каждый блок
  по порядку с суммой предыдущих. Для float префикс в конце блока может отличаться от начала
  следующего на округление: внутри блока порядок последовательный, а суммы блоков — по `Blocks`.

Замер `Algorithms` (Ryzen 7 5700X, float, 16 потоков — `cpu×16`), медианы для 10 млн:
reduce — accumulate 9,05 мс, cpu 2,14 мс, cpu×16 0,47 мс; scan — std 8,96 мс, cpu 11,25 мс,
cpu×16 3,55 мс. Один поток scan медленнее std: к цепочке прохода добавляются суммы блоков.

## Проверки и замеры

```sh
xmake build -y Algorithms.tests Algorithms.bench
xmake run Algorithms.tests
xmake run Algorithms.bench Algorithms
```
