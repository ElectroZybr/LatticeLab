# Fabric

Объёмные данные между нодами: сообщения с тегом уходят прямо из памяти вызывающего и приходят
прямо в неё, поверх TCP. Команды и маленькие сообщения идут по [Control](../control/README.md),
данные — здесь ([план](../../docs/ru/plans/Cluster.md#бэкенды-транспорта)).

## Граница

- **Слой:** инфраструктура.
- **Зависит от:** `Async`; заголовков ядра — `Lattice::Exception` в ошибках; standalone asio
  внутри реализации, потребители его не видят.
- **Подключение:** `add_deps("Fabric")`, `#include <fabric/Endpoint.hpp>`.
- **Не делает:** не шифрует данные; не раздаёт адреса и токены — их передаёт канал, которому
  стороны уже доверяют (Control); не знает о памяти GPU; не заводит потоков.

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

class Peer {                                         // одно соединение; владелец закрывает его деструктором
public:
    enum class Status { Connecting, Ready, Closed };
    Status status() const;
    const std::string& reason() const;               // почему закрыто
    Async::Result<void> send(Tag, std::span<const std::byte>);      // байты живы и не меняются до результата
    Async::Result<size_t> receive(Tag, std::span<std::byte> into);  // следующее сообщение тега; не влезло — отказ
    void close();
};

class Endpoint {                                     // только поток владельца; ничего не ждёт
public:
    explicit Endpoint(const std::string& host = "127.0.0.1", uint16_t port = 0, Limits = {});
    uint16_t port() const;
    Peer expect(const Token&);                       // входящее соединение с этим токеном
    Peer connect(const std::string& host, uint16_t port, const Token&);
    void serve();                                    // готовая сетевая работа и результаты
};

}
```

## Использование

Сторона, к которой подключаются, ждёт токен; токен и порт уходят второй стороне по Control.

```cpp
Fabric::Endpoint data{"0.0.0.0"};                    // свободный порт: data.port()
auto token = Fabric::Token::random();
Fabric::Peer peer = data.expect(token);              // порт и токен — соседу по Control

auto got = peer.receive(halo, std::span{buffer});    // приём сразу в buffer
while (got.status() == Async::Completion::Status::Pending) data.serve();
```

```cpp
Fabric::Peer peer = data.connect(host, port, token); // host — тот же, что у соединения Control
auto sent = peer.send(halo, std::span{positions});   // positions живы до конца отправки
```

* **Порядок.** Сообщения одного тега приходят в порядке отправки; разные теги не ждут
  друг друга, но сообщения не дробятся: большое сообщение занимает сокет до конца.
* **Приём.** Если `receive` уже ждёт, байты читаются прямо в его буфер. Пришедшее раньше
  `receive` держится в памяти соединения и копируется при приёме; после `Limits::unexpected`
  соединение не читается, и отправитель ждёт в TCP, пока получатель не разберёт очередь.
* **Токен** одноразовый: второе подключение с ним, чужой токен или молчание дольше
  `Limits::hello` закрывают соединение, `reason` у подключавшегося — `refused`.
* **Отказ.** Обрыв закрывает соединение: ждущие результаты — отказ с причиной; результат
  операции, которая уже читает или пишет буфер вызывающего, — в ближайшем `serve`, после того
  как сокет его отпустил. Деструктор `Endpoint` закрывает всё и дожидается этого.
* **Протокол.** Приветствие — `LFAB`, версия, токен; ответ — `LFAB`, версия. Кадр — тег и размер
  (little-endian, по 8 байт) и сами байты.
* **Задержка и полоса** — `Fabric.bench`, круг сообщения через loopback, обе стороны опрашивают
  без сна (Ryzen 7 5700X): 16 Б — ~20 мкс (`Control::Channel` ~59 мкс), 1 МиБ — 0,31 мс (голый
  ZeroMQ ~0,6 мс), 16 МиБ — 5,8 мс, ~5,8 ГБ/с в каждую сторону. Сообщение запрашивается у ядра
  целиком: куски asio по 64 КиБ давали вдвое меньшую полосу. Эталон `socket` — блокирующий TCP:
  он обмен не перекрывает и с 2 КиБ медленнее.
