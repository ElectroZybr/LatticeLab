# Async

Завершение асинхронной работы, подписки на него и ленивый прогресс работы. Обычный C++ без
runtime, нижний модуль LatticeLab: на нём стоят Tasks, Transfer и Control.

## Граница

- **Слой:** инфраструктура.
- **Зависит от:** только заголовков ядра — `Lattice::Exception` в ошибках.
- **Подключение:** `add_deps("Async")`, `#include <async/Completion.hpp>`.
- **Не делает:** не запускает работу и не владеет потоками — это Tasks; не ждёт завершения
  блокировкой; не считает прогресс сам — его отдаёт исполнитель.

```cpp
namespace Async {

// Completion.hpp — завершение работы; копии Completion делят одно состояние.
class Completion {
public:
    enum class Status { Pending, Ready, Failed };
    Completion();                                         // уже Ready
    Status status() const;
    void requireReady() const;                            // Pending — бросает, Failed — пробрасывает ошибку работы
    Subscription subscribe(std::function<void()> callback) const; // один вызов: сразу, если уже не Pending, иначе в потоке, разрешившем работу
    std::exception_ptr observerError() const;             // первое исключение из callback подписчиков; работу не меняет
    void retain(std::shared_ptr<const void> pin) const;   // держит ресурс до конца работы; после конца не держит
};

// Сторона исполнителя, некопируемая; живёт, пока идёт работа.
class CompletionSource {
public:
    Completion completion() const;
    bool succeed();                                       // false — уже разрешено
    bool fail(std::exception_ptr error);                  // error обязателен
    ~CompletionSource();                                  // не разрешена — Failed, pin отпускаются
};

// reset и деструктор отменяют ещё не начатый callback, но не ждут идущий:
// получатель живёт сам (weak_ptr).
class Subscription {
public:
    void reset();
};

// Result.hpp — Completion со значением; копии делят значение, создаёт ResultSource.
template<class T>
class Result {
public:
    const Completion& completion() const;
    Completion::Status status() const;
    Subscription subscribe(std::function<void()> callback) const;
    std::add_lvalue_reference_t<T> get() const;           // как requireReady, затем значение
};

// Как CompletionSource: уничтожение до разрешения — Failed.
template<class T>
class ResultSource {
public:
    Result<T> result() const;
    template<class F> void run(F& work);                  // значение work() или его исключение
    template<class... V> bool set(V&&... value);          // значение, известное извне (ответ по сети); false — уже разрешено
    bool fail(std::exception_ptr error);
};

// Observer.hpp — callback под мьютексом для своих списков подписчиков (Transfer: Source, Replica, Link).
struct Observer {
    std::mutex mutex;
    std::function<void()> callback;
};
std::exception_ptr invoke(const std::shared_ptr<Observer>& observer); // исключение callback возвращается, не бросается

// Progress.hpp — прогресс по запросу из состояния, которое работа и так ведёт; своих счётчиков нет.
struct Progress {
    std::string_view phase;
    uint64_t done = 0;
    uint64_t total = 0;                                   // 0 — неизвестен
    std::string_view unit;
};
struct ProgressAPI {
    virtual Progress progress() const = 0;                // из любого потока, без ожидания работы
};
// Смотрит ли кто-то на работу; копии делят флаг.
class ProgressInterest {
public:
    ProgressWatch watch() const;                          // пока жив watch, исполнитель вправе дробить работу
    bool watched() const noexcept;                        // одно atomic-чтение
};
class ProgressWatch {                                     // перемещаемый; работа может пережить его и наоборот
public:
    void reset();
};

// Job.hpp — работа с объёмом: прогон шагов, передача, загрузка. Копии делят одну работу.
class Job {
public:
    Job();                                                // пустая: уже готова, без прогресса
    Job(Completion completion, std::shared_ptr<const ProgressAPI> progress, std::function<void()> cancel = {});
    const Completion& completion() const noexcept;        // готова ли, чем кончилась
    Progress progress() const;                            // из любого потока; без прогресса — пустой
    void requestCancel() const;                           // просьба остановиться
};
}
```

Прогресс — свойство работы, а не узла или сервиса: у бесконечного цикла его нет, у прогона
N шагов — есть. Кто запустил работу, тот её и смотрит; консоль следит за работой, которую
вернуло действие (`--watch`).

Семантика Completion в передаче данных — в [Transfer](../transfer/README.md): Transfer
отдаёт эти типы под своими именами (`Transfer::Completion`).
