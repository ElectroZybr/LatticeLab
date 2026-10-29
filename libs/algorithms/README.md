# Algorithms: параллельные алгоритмы

Библиотека без runtime: модель (`Algorithms`, `<algorithms/...>`) и бэкенды рядом.
Модель — описания операций Reduce и Scan и `Blocks`, фиксированное разбиение работы, от
которого зависит результат. CPU-бэкенд (`Algorithms.cpu`) исполняет описания и даёт те же
алгоритмы над локальными данными. GPU-бэкенд — следующий шаг.

## Операции

Описание — точная входная версия (`Parallel::Dependency`), объявленный выход
(`Parallel::Access::write`) и оператор. Где и на скольких потоках исполнять, решает
исполнитель; результат — новая версия выходного ресурса, её снимок — точный вход следующей
операции. Вход и выход — массивы `Data::Array<T>`; вход другого типа элементов отклоняется
при описании, выход другого размера — при исполнении. Результат Reduce — массив из одного
элемента.

```cpp
auto prefix = Algorithms::scan<uint32_t>(lengthsSnapshot, offsets.source().dataset()); // exclusive, +
auto done = Algorithms::Cpu::tryExecute(pool, workers, offsets.source(), prefix);
// done.status: WaitingInputs | Backpressure | Published; done.snapshot — версия offsets
auto sum = Algorithms::reduce<uint32_t>(*done.snapshot, total.source().dataset());
Algorithms::Cpu::tryExecute(pool, workers, total.source(), sum);
```

`tryExecute` вызывается в контексте владельца выходного Source и следует протоколу
`Parallel::Cpu::tryExecute`: при Pending входе ничего не исполняется и выходной буфер не
берётся, при нехватке буферов — Backpressure, ошибка оставляет прежнюю версию.

## Алгоритмы над локальными данными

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

Вариант `operation` бенча — то же через описание и ресурсы: постоянная часть ≈0,45 мкс против
≈0,13 мкс у прямого вызова (точный снимок, приватная запись, публикация), на элемент — та же.

Замер `Algorithms` (Ryzen 7 5700X, float, 16 потоков — `cpu×16`), медианы для 10 млн:
reduce — accumulate 9,05 мс, cpu 2,14 мс, cpu×16 0,47 мс; scan — std 8,96 мс, cpu 11,25 мс,
cpu×16 3,55 мс. Один поток scan медленнее std: к цепочке прохода добавляются суммы блоков.

## Проверки и замеры

```sh
xmake build -y Algorithms.tests Algorithms.bench
xmake run Algorithms.tests
xmake run Algorithms.bench Algorithms
```
