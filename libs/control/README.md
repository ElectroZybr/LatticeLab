# Control

Сеть управления между нодами ([проект](../../docs/ru/articles/Cluster.md#сеть-управления),
[план](../../docs/ru/plans/Execution.md#несколько-машин)): двоичные сообщения поверх ZeroMQ.
Обычный C++ без runtime. Подключение: `#include <control/Endpoint.hpp>`, в xmake —
`add_deps("Control")`.

| Заголовок | Что внутри |
| --- | --- |
| `Wire.hpp` | `Writer`/`Reader`: числа фиксированной ширины little-endian, строки и байты с длиной; `message(type, encode)` — тип `u16` впереди. Тип значения не пишется — раскладку задаёт тип сообщения. `Reader` отказывает на обрезанном, лишнем и на счётчике больше остатка |
| `Endpoint.hpp` | Конец ноды: слушает порт и подключается к другим, одно соединение несёт сообщения в обе стороны. `Keys` — пара ключей CurveZMQ; входящий пир принимается, только если его ключ разрешён (`allow`). Ничего не ждёт; только поток владельца |
| `Handshake.hpp` | Первое сообщение соединения в обе стороны: версия протокола, `instance` процесса, имя, пакеты и их версии; `conflicts` — почему ноды несовместимы |

* **Границы сообщений, переподключение, очереди** — у ZeroMQ. Сообщение больше 16 МиБ
  разрывает соединение.
* **Ключи.** Подключаясь, нода знает публичный ключ того, к кому идёт; принимающая сверяет
  ключ пира со списком разрешённых. Проверка ключей (ZAP) отвечается в `receive`, поэтому
  подключение завершается, когда владелец в следующий раз заберёт сообщения.
* **Версия протокола** — `Control::Protocol`, меняется при любой смене раскладки сообщения.
  `Handshake` чужой версии читается только до номера версии.
* **Задержка** — `Control.bench`, круг сообщения через loopback, обе стороны опрашивают без
  сна: 16 Б — ~37 мкс у голого ZeroMQ и ~44 мкс у `Endpoint` (CurveZMQ); 1 МиБ — 0,43 мс и
  3,9 мс, шифрование. Большие данные идут не здесь, а Link Transfer.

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

`Reader` бросает исключение на испорченных данных: такое сообщение отбрасывается, пир
считается ненадёжным.
