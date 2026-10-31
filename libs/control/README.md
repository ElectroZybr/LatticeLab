# Control

Сеть управления между нодами ([проект](../../docs/ru/articles/Cluster.md#сеть-управления),
[план](../../docs/ru/plans/Execution.md#несколько-машин)): двоичные сообщения поверх ZeroMQ.
Обычный C++ без runtime. Подключение: `#include <control/Endpoint.hpp>`, в xmake —
`add_deps("Control")`.

| Заголовок | Что внутри |
| --- | --- |
| `Wire.hpp` | `Writer`/`Reader`: числа фиксированной ширины little-endian, строки и байты с длиной; `message(type, encode)` — тип `u16` впереди. Тип значения не пишется — раскладку задаёт тип сообщения. `Reader` отказывает на обрезанном, лишнем и на счётчике больше остатка |
| `Endpoint.hpp` | Конец ноды: слушает порт и подключается к другим, одно соединение несёт сообщения в обе стороны. `Keys` — пара ключей CurveZMQ; входящий пир принимается, только если его ключ разрешён (`allow`). Ничего не ждёт; только поток владельца |
| `Handshake.hpp` | Первое сообщение соединения в обе стороны: версия протокола, `instance` процесса, имя, публичный ключ, пакеты и их версии; `conflicts` — почему ноды несовместимы |
| `Channel.hpp` | Поверх `Endpoint`: отправка из любого потока в очередь, запрос с номером → `Async::Result` с разобранным ответом, отказом или `Timeout`; события и запросы — обработчики по типу в потоке владельца; ответ можно дать позже из любого потока |
| `Beacon.hpp` | Объявление ноды в локальной сети: UDP multicast через каждый поднятый интерфейс, приём без ожидания; адаптер сокета — `platform/` (POSIX, Windows) |

* **Границы сообщений, переподключение, очереди** — у ZeroMQ. Сообщение больше 16 МиБ
  разрывает соединение.
* **Шифрование — `Endpoint(keys, listen, encrypt)`**, по умолчанию с CurveZMQ. Без него
  данные не шифруются и ключи не проверяются: `keyOf` входящего пира пуст, а `allows(key)` —
  для проверки ключа, который пир назвал сам. Оба конца должны совпадать, иначе соединение не
  устанавливается.
* **Незнакомые ключи — `admitStrangers(true)`.** Входящий пир с неразрешённым ключом всё равно
  подключается, ключ доказан; что ему можно, решает владелец по `keyOf` и `allows`. Выключено —
  отказ на уровне ZeroMQ.
* **Ключи.** Подключаясь, нода знает публичный ключ того, к кому идёт; принимающая сверяет
  ключ пира со списком разрешённых. Проверка ключей (ZAP) отвечается в `receive`, поэтому
  подключение завершается, когда владелец в следующий раз заберёт сообщения.
* **Версия протокола** — `Control::Protocol`, меняется при любой смене раскладки сообщения.
  `Handshake` чужой версии читается только до номера версии.
* **Типы сообщений.** `1` — `Handshake`, `2`/`3` — запрос и ответ канала; свои типы — от 16.
  Виды запросов — своё пространство номеров.
* **Запрос отвечается ровно один раз.** Обработчик отвечает сразу или забирает `Request`
  себе; исключение обработчика — отказ с его текстом, `Request`, уничтоженный без ответа, —
  отказ. Ответ после срока и ответ чужого пира отбрасываются. `fail(peer, причина)` — все
  ожидающие запросы к пиру сразу (нода ушла, замолчала).
* **Задержка** — `Control.bench`, круг сообщения через loopback, обе стороны опрашивают без
  сна: 16 Б — ~40 мкс у голого ZeroMQ, ~44 / ~47 мкс у `Endpoint` без шифрования и с ним,
  ~53 мкс у `Channel` (номер, очередь, `Async::Result`); 1 МиБ — 0,48 / 0,94 / 3,9 / 4,6 мс:
  копии и шифрование. Разбор и пути ускорения — [Производительность](../../docs/ru/plans/Perf.md#сеть-управления).
  Большие данные идут не здесь, а Link Transfer.

## Использование

### Сообщение

Тип — первые два байта, поля пишутся и читаются в одном порядке.

```cpp
struct Line {
    static constexpr uint16_t Type = 10;
    uint32_t session;
    std::string text;

    Control::Bytes encode() const {
        return Control::message(Type, [&](Control::Writer& writer) {
            writer.u32(session);
            writer.string(text);
        });
    }

    static Line decode(Control::Reader& reader) { // reader — после типа
        Line line{reader.u32(), reader.string()};
        reader.finish();                          // лишние байты — другая раскладка
        return line;
    }
};
```

### Нода

У каждой ноды один `Endpoint`. Он и принимает подключения, и подключается сам; обе стороны
шлют когда угодно, не только в ответ.

```cpp
auto keys = loadKeys();                                  // пара ключей ноды из конфигурации
Control::Endpoint self(keys, "tcp://*:7400");
for (const auto& key : allowedKeys) self.allow(key);     // кому можно подключаться к нам

auto node1 = self.connect("tcp://machine:7400", node1Key); // к работающей ноде
self.send(node1, handshake.encode());

while (running) {                                        // maintain владельца
    while (auto message = self.receive()) {              // от любого пира; не ждёт
        Control::Reader reader{message->bytes};
        switch (reader.u16()) {
        case Control::Handshake::Type: {
            auto peer = Control::Handshake::decode(reader);
            if (auto conflicts = handshake.conflicts(peer); !conflicts.empty()) refuse(message->peer, conflicts);
            else ready(message->peer, peer);              // ответный Handshake, если подключились к нам
            break;
        }
        case Line::Type:
            // Чужое состояние — только командой очереди его владельца.
            post(sessionOf(message->peer), Line::decode(reader));
            break;
        }
    }
    self.send(node1, heartbeat());                       // и события по своей инициативе
}
```

### Канал

```cpp
Control::Channel channel(self);                          // поверх Endpoint ноды
channel.on(Note::Type, [](Control::PeerId peer, Control::Reader& reader) { /* событие */ });
channel.onRequest(Exec, [&](Control::Channel::Request& request) {
    auto reader = request.read();
    auto line = reader.string();
    reader.finish();
    request.reply([&](Control::Writer& writer) { writer.string(run(line)); });
    // или: waiting.push_back(std::move(request)) — ответить позже, из любого потока
});

// Из любого потока; ответ разбирается в потоке владельца.
auto output = channel.request<std::string>(peer, Exec, payload, 5s,
                                           [](Control::Reader& reader) { return reader.string(); });

while (running) channel.serve();                         // maintain владельца: очередь, приём, сроки
```

`Reader` бросает исключение на испорченных данных: такое сообщение отбрасывается, пир
считается ненадёжным.
