# Fabric

Объёмные данные между нодами: сообщения с тегом уходят прямо из памяти вызывающего и приходят
прямо в неё. Команды и маленькие сообщения идут по [Control](../control/README.md), данные —
здесь ([план](../../docs/ru/plans/Cluster.md#бэкенды-транспорта)).

**API зафиксирован** (2026-11-08). Новое добавляется, существующее не меняется: бэкенд — новой
схемой адреса (`ucx://`, `ofi://`), память устройства — перегрузкой `send`/`receive` с dma-buf.

## Граница

- **Слой:** инфраструктура.
- **Зависит от:** `Async`; заголовков ядра — `Lattice::ExceptionBase` в ошибках; standalone asio
  внутри реализации, потребители его не видят.
- **Подключение:** `add_deps("Fabric")`, `#include <fabric/Endpoint.hpp>`.
- **Не делает:** не шифрует данные; не раздаёт адреса и токены — их передаёт канал, которому
  стороны уже доверяют (Control); не знает о памяти GPU — транзит GPU↔host↔сеть связывает
  маршрут Transfer; не заводит потоков.

```cpp
namespace Fabric {

struct Token {                                       // одноразовый секрет соединения
    std::array<std::byte, 16> bytes;
    static Token random();
};
using Tag = uint64_t;

struct Limits {
    uint64_t message = 1 << 32;                      // больше — соединение закрывается
    uint64_t unexpected = 256 << 20;                 // байты сообщений без receive; сверх — сокет не читается
    uint32_t hello = 5;                              // секунд на предъявление токена
};

class Error : public Lattice::ExceptionBase {        // им отказывают результаты и бросают конструктор, connect
public:
    enum class Code { Closed, Refused, TooLarge, DoesNotFit, Cancelled, Unsupported, Address };
    Code code;
};

class Peer {                                         // одно соединение; владелец закрывает его деструктором
public:
    enum class Status { Connecting, Ready, Closed };
    struct Stats { uint64_t bytesSent, bytesReceived, messagesSent, messagesReceived, held; };
    Status status() const;
    const std::string& reason() const;               // почему закрыто
    Stats stats() const;                             // held — байты сообщений, пришедших раньше receive
    Async::Result<void> send(Tag, std::span<const std::byte>);      // байты живы и не меняются до результата
    Async::Result<size_t> receive(Tag, std::span<std::byte> into);  // следующее сообщение тега; не влезло — DoesNotFit
    Async::Result<std::vector<std::byte>> receive(Tag);             // в свой буфер: размер не известен заранее
    void cancel(Tag);                                // ждущие receive тега, чьё сообщение не началось, — Cancelled
    void close();
};

class Endpoint {                                     // только поток владельца
public:
    explicit Endpoint(const std::string& listen = "tcp://127.0.0.1:0", Limits = {});
    std::string address() const;                     // tcp://0.0.0.0:7402 — с занятым портом
    Peer expect(const Token&);                       // входящее соединение с этим токеном
    Peer connect(const std::string& address, const Token&);
    void serve();                                    // готовая сетевая работа и результаты; не ждёт
    void serve(std::chrono::microseconds wait);      // то же, ждёт сеть не дольше wait
};

}
```

## Использование

Сторона, к которой подключаются, ждёт токен; адрес и токен уходят второй стороне по Control.

```cpp
Fabric::Endpoint data{"tcp://0.0.0.0:0"};            // свободный порт: data.address()
auto token = Fabric::Token::random();
Fabric::Peer peer = data.expect(token);              // адрес и токен — соседу по Control

auto got = peer.receive(halo, std::span{buffer});    // приём сразу в buffer
while (got.status() == Async::Completion::Status::Pending) data.serve(std::chrono::milliseconds{1});
```

```cpp
Fabric::Peer peer = data.connect(address, token);    // хост 0.0.0.0 — заменить хостом соединения Control
auto sent = peer.send(halo, std::span{positions});   // positions живы до конца отправки
```

* **Порядок.** Сообщения одного тега приходят в порядке отправки. Сообщение идёт кадрами по
  1 МиБ, кадры разных тегов — по очереди: большое сообщение не задерживает другие теги.
* **Приём.** Если `receive` уже ждёт, байты читаются прямо в его буфер. Пришедшее раньше
  `receive` держится в памяти соединения и копируется при приёме (`receive(tag)` без буфера —
  без копии); после `Limits::unexpected` соединение не читается, и отправитель ждёт в TCP,
  пока получатель не разберёт очередь.
* **Токен** одноразовый: второе подключение с ним, чужой токен или молчание дольше
  `Limits::hello` закрывают соединение, `reason` у подключавшегося — `refused`.
* **Отказ.** Код в `Error::code`: так транспорт отличает закрытое соединение от сообщения,
  не влезшего в буфер. Обрыв закрывает соединение: ждущие результаты — отказ `Closed`
  (`Refused`, если соединения ещё не было); результат операции, которая уже читает или пишет
  буфер вызывающего, — в ближайшем `serve`, после того как сокет его отпустил. Деструктор
  `Endpoint` закрывает всё и дожидается этого.
* **Протокол 2.** Приветствие — `LFAB`, версия, токен; ответ — `LFAB`, версия. Кадр — тег и
  размер сообщения (по 8 байт), размер кадра (4 байта), little-endian, и сами байты.
* **Задержка и полоса** — `Fabric.bench`, круг сообщения через loopback, обе стороны опрашивают
  без сна (Ryzen 7 5700X): 16 Б — ~20 мкс (`Control::Channel` ~59 мкс), 1 МиБ — 0,31–0,34 мс
  (голый ZeroMQ ~0,6 мс), 16 МиБ — 5,8–6,7 мс, ~5 ГБ/с в каждую сторону. Кадр запрашивается у
  ядра целиком: куски asio по 64 КиБ давали вдвое меньшую полосу. Эталон `socket` —
  блокирующий TCP: он обмен не перекрывает и уже с нескольких КиБ медленнее.
