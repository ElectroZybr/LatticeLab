# Topology

Модель устройств, транспортов между их памятью и маршрутов данных — только данные. Ею
пользуются выбор маршрута, планировщик размещения и прогноз кластера, которого нет
([проект](../../docs/ru/articles/Placement.md#модель-topology),
[план](../../docs/ru/plans/Execution.md#ресурсы-и-маршруты)).

## Граница

- **Слой:** инфраструктура.
- **Зависит от:** заголовков ядра — `Lattice::Exception` в ошибках.
- **Подключение:** `add_deps("Topology")`, `#include <topology/Graph.hpp>`.
- **Не делает:** не перевозит байты и не знает транспортов — маршрут исполняет цепочка `Link`
  в Transfer; не ходит в сеть — отрезок внутри чужой ноды даёт переданная функция, сводку
  возит Nodes; не меряет рёбра — цены ставят бенчи рёбер или паспорт.

```cpp
namespace Topology {

using Seconds = std::chrono::duration<double>;
struct DomainName { std::string node, device; };     // память одного устройства одной ноды

struct Cost {
    Seconds latency;
    double bandwidth;                                // байт/с одной передачи на ребре, больше нуля
    std::vector<ResourceId> resources;               // делит их полосу с другими рёбрами
    bool alias;                                      // получатель может читать источник на месте
    std::string transport;                           // чем идут данные, для людей: pcie, numa, lan
    std::vector<ExecutorId> send, recv;              // кто делает работу на сторонах: исполнители from и to
    Seconds time(uint64_t bytes) const;              // latency + bytes / bandwidth
};
struct Executor { DomainId domain; std::string name; uint32_t slots; bool cpu; }; // pool, copy, compute, dma.up, nic
struct Measured { std::optional<Seconds> latency; std::optional<double> bandwidth, independence; }; // пусто — не мерили
struct Edge {                                        // один транспорт в одну сторону
    DomainId from, to;
    Cost cost;                                       // паспорт
    Measured measured;                               // замер бенча; маршрут берёт его, где он есть
    bool usable;
    Seconds latency() const; double bandwidth() const; Seconds time(uint64_t bytes) const;
};

struct Hop { DomainName from, to; std::optional<EdgeId> edge; Seconds time; }; // edge пуст — отрезок чужой ноды
struct Route { std::vector<Hop> hops; Seconds time; bool found; };
using Segments = std::function<std::optional<Route>(const DomainName& from, const DomainName& to, uint64_t bytes)>;

struct Summary {                                     // кусок ноды целиком, как она его рассказывает
    struct Link { std::string from; DomainName to; Cost cost; Measured measured; std::vector<std::string> resources; };
    struct Resource { std::string name; double bandwidth; };
    struct Executor { std::string device, name; uint32_t slots; bool cpu; };
    std::string node;
    uint64_t version;                                // более новая заменяет прежнюю
    std::vector<std::string> devices;
    std::vector<Link> links;                         // все рёбра из её доменов: внутри ноды и наружу
    std::vector<Resource> resources;                 // по имени: id — у каждого графа свои
    std::vector<Executor> executors;                 // исполнители своих доменов; у Link — send, recv по имени
};

struct Movement { Route route; uint64_t bytes; };
struct Work { ExecutorId executor; Seconds duration; };          // задача на исполнителе
struct Estimate { std::vector<Seconds> finish; Seconds total; }; // finish: передачи, затем задачи

class Graph {
public:
    explicit Graph(std::string self = "self");      // нода, чьё нутро граф знает
    DomainId domain(const DomainName&);              // есть — тот же, нет — новый
    std::optional<DomainId> find(const DomainName&) const;
    void remove(DomainId);                           // уходит со своими рёбрами; id остальных прежние
    ResourceId resource(const std::string& name, double bandwidth = 0); // то же имя — тот же ресурс; 0 — известная полоса не меняется, новый без предела
    ExecutorId executor(DomainId, const std::string& name, uint32_t slots = 1, bool cpu = false); // то же имя в домене — тот же
    const Executor& executorAt(ExecutorId) const;
    std::vector<ExecutorId> executors(DomainId) const;
    EdgeId edge(DomainId from, DomainId to, Cost);
    void setCost(EdgeId, Cost);                      // паспорт
    void setMeasured(EdgeId, Measured);              // замер; новая версия куска, если изменился
    void setUsable(EdgeId, bool);                    // транспорт отказал: ребро есть, маршрут через него не идёт
    void removeEdge(EdgeId);
    Route route(DomainId from, DomainId to, uint64_t bytes, const Segments& owner = {}) const;
    Estimate estimate(std::span<const Movement>, std::span<const Work> = {}) const; // вместе, с делением полосы и слотов
    Summary summary() const;                         // свой кусок; версия растёт с каждым его изменением
    bool apply(const Summary&);                      // более новый кусок ноды заменяет известный; false — не новее
    void forget(const std::string& node);            // нода потеряна или ушла: её кусок уходит
};

}
```

## Использование

```cpp
Topology::Graph graph;
auto host = graph.domain({"self", "cpu0"});
auto gpu = graph.domain({"self", "gpu0"});
auto pcie = graph.resource("pcie0", 12e9);
graph.edge(host, gpu, {.latency = 10us, .bandwidth = 12e9, .resources = {pcie}});
auto route = graph.route(host, gpu, 64 << 20);       // рёбра по порядку и ожидаемое время
```

* **Маршрут зависит от размера.** Цена ребра — `задержка + n / полоса`, поиск — кратчайший по
  времени путь для данного `n`: маленькие данные идут прямым медленным ребром с малой
  задержкой, большие — через промежуточный домен (staging), если так быстрее. Перенос по
  маршруту — звено за звеном: следующее начинается, когда кончилось предыдущее.
* **Паспорт и замер.** `cost` — что транспорт обещает, `measured` — что намерил бенч ребра;
  задержка и полоса берутся из замера по отдельности, где он есть, иначе из паспорта. Кусок
  везёт оба, так что у чужой ноды тоже видно, мерили ли её рёбра.
* **Одновременные передачи.** `estimate` двигает их от нуля вместе: звено сначала ждёт свою
  задержку, потом везёт байты со скоростью, поделённой поровну между передачами на том же
  ребре и на каждом его ресурсе (меньшая из долей). Две передачи по одной шине идут вдвое
  дольше, по разным — рядом; закончившаяся отдаёт свою долю остальным.
* **Исполнители** делают работу внутри домена: пул потоков, очередь GPU, движок копирования,
  сетевая карта; `cpu` — занимают ли они потоки CPU. На исполнителе одновременно идут `slots`
  операций, лишние делят его поровну: задача из `Work` и звено, чьи `send` или `recv` — этот
  исполнитель (звено держит их, пока везёт байты). Загрузка WGPU через `compute` и ядро на нём
  замедляют друг друга, загрузка через свой `dma.up` идёт рядом. Общий ресурс делит полосу,
  исполнитель — время.
* **Каждая нода — свой кусок целиком.** `summary` рассказывает о своих доменах и всех рёбрах
  из них — внутри ноды и наружу; версия растёт, когда меняется сам кусок (новый домен, ребро,
  цена, полоса ресурса своих рёбер), но не когда граф узнаёт о чужих. `apply` берёт только более
  новую версию и заменяет кусок той ноды целиком: домены, которых больше нет, уходят, её рёбра
  заменяются, рёбра других нод в неё остаются. Так хост, собрав куски всех нод, держит полный
  граф для планировщика, CLI и GUI; правда о куске — у его ноды.
* **Неизвестный кусок — у владельца.** Если кусок ноды не рассказан, отрезок внутри неё даёт
  `owner` — роутер той ноды: в начале, когда `from` у неё, и в конце, когда там `to`; лучший
  выход и вход выбирает поиск. id рёбер отрезка принадлежат чужому графу, поэтому у его
  звеньев `edge` пуст.
* **Виртуальный кластер** — тот же граф, где нутро каждой ноды записано целиком: маршрут
  ищется без `owner`.
* **Цена пересчёта** — `Topology.bench`, кластер из узлов по хосту и три GPU с шиной и
  сетевой картой (Ryzen 7 5700X): маршрут на 1024 доменах — ~32 мкс, оценка 16 передач — ~47 мкс.
