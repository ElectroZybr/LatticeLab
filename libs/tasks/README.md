# Tasks

Потоки CPU: очередь команд потока-владельца и пул, который делит ядро над строками между
потоками. `Team` — доля пула одной задачи; её первым аргументом принимают алгоритмы
([Algorithms](../algorithms/README.md)).

## Граница

- **Слой:** инфраструктура.
- **Зависит от:** Async (`Result` команд); oneTBB — арена пула, только в `Pool.cpp`, наружу
  не видна.
- **Подключение:** `add_deps("Tasks")`, `#include <tasks/Team.hpp>`, `<tasks/Queue.hpp>`, `<tasks/Loop.hpp>`.
- **Не делает:** не знает устройств, памяти и других машин — пул работает в одном процессе;
  какой пул у какого узла NUMA, решает Machine; не привязывает потоки к ядрам.

```cpp
namespace Tasks {
// Pool.hpp — арена oneTBB на threads потоков, вызывающий — один из них. Работы из разных
// потоков и работа внутри части идут одновременно.
class Pool {
public:
    explicit Pool(size_t threads = hardware_concurrency, size_t cores = 0); // cores — потоки на своих ядрах (0 — все)
    size_t threads() const noexcept;
    size_t cores() const noexcept;
    // [0, rows) — не больше workers смежных частей, кратных grain; kernel(begin, end) на каждой;
    // возвращает, когда готовы все; первое исключение ядра — здесь. Одна часть — без арены.
    void forPartitions(size_t rows, size_t workers, Kernel&& kernel, size_t grain = 64);
};

// Team.hpp — доля пула: сколько потоков взять, решает по объёму работы.
class Team {
public:
    explicit Team(Pool& pool, uint32_t workers = 0, uint32_t grain = 16384);
    uint32_t workers; // 0 — по потоку на ядро
    uint32_t grain;   // строк на поток, не меньше
    Pool& pool() const noexcept;
    size_t threadsFor(size_t rows, size_t rowCost = 1) const noexcept;
    void forRows(size_t rows, Kernel&& kernel) const;                 // kernel(begin, end)
    void forRows(size_t rows, size_t rowCost, Kernel&& kernel) const; // дорогие строки делятся раньше
};

// Queue.hpp — команды потоку-владельцу состояния. Пока владелец обслуживает очередь, команда
// ждёт его между шагами; без владельца — выполняется сразу у вызывающего. Команды никогда не
// идут одновременно друг с другом и с работой владельца.
class Queue {
public:
    void post(std::function<void()> task);
    Async::Result<R> submit(F&& task);  // результат или исключение команды — в Result, не владельцу
    R call(F&& task);                   // submit и ожидание
    void beginServing();
    void endServing();
    void runUntil(std::chrono::steady_clock::time_point deadline, Stop&& stop);
    bool serving() const;
    void wake();
    void runPending();
};

// Loop.hpp — шаг (`std::function<void()>`) на потоке-владельце очереди: между шагами — её команды;
// раз в период, а во время прогона runSteps — подряд. Без run шаги идут сразу у вызывающего.
// У самого цикла прогресса нет — он бесконечен; прогресс у прогона.
class Loop {
public:
    using Duration = std::chrono::nanoseconds;
    Loop(std::function<void()> step, Queue& commands, Duration period = 16ms,
         std::function<void()> onStep = {});
    void step();                                      // один шаг
    const Async::Job& runSteps(uint64_t count);       // работа из count шагов подряд; новый прогон отменяет прежний
    void run();                                       // сервис: шагает до requestStop
    Duration period() const noexcept;                 // текущий период между шагами (0 — без ожидания)
    void setPeriod(Duration period) noexcept;         // меняет период на лету и будит цикл
    bool paused() const noexcept;
    void setPaused(bool value) noexcept;              // пауза автоматических шагов; очередь и runSteps работают
    void requestStop();
    uint64_t steps() const noexcept;
};

// Workers.hpp — ось бенчей «число потоков» и общий пул бенчей процесса.
struct Workers;
Pool& benchPool();
}
```

## Проверки

```sh
xmake build -y Tasks.tests
xmake run Tasks.tests
```
