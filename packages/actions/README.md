# Actions: маршрутизация ввода

Модуль без своей ветки (`Actions.core`, без `compose.cpp`). `ActionRouter` связывает
триггеры устройств ввода с runtime-экспортами (действия и параметры), `BindsLoader` читает
бинды из раздела `[binds]` документа (`config/Input/binds.toml`). Зависит от StdIo (`LoaderAPI`,
`IOSubsystem`) и Lattice. Роутер имеет смысл только в контексте окна, поэтому его создаёт
пакет окна в своей ветке — Shell или Wgui:

```text
Shell / Wgui
├── ActionRouter:router
└── BindsLoader:binds
```

Устройства ничем не выделены: каждое само называет свои триггеры. Чтобы один файл биндов
подходил к любому окну, имена берутся из открытых стандартов: клавиши — значения `code` из
W3C UI Events (`KeyW`, `ControlLeft`, `Digit1`), модификатор любой стороны — значение `key`
(`Control`, `Shift`, `Alt`, `Meta`), мышь — `MouseLeft`, `MouseDelta`, `MouseWheel`, `MousePos`.
Имя, которого ещё не зарегистрировало ни одно устройство, бинд создаёт сам: устройству,
сообщающему триггеры по имени (клавиши веб-страницы), свой список не нужен; опечатка
ничего не связывает и видна в логе бинда. `InputState` — состояние кнопок и осей для
реализаций устройств.

Shell передаёт роутер кейбиндам и циклу окна, а цикл вызывает `tick()` (glfw опрашивается
в главном потоке):

```cpp
auto router = root.emplace<ActionRouter>("router", root.exports(), root.id());
router->registerInput(keyboard);
router->bind("quit", "Control+KeyQ");
router->tick();                    // раз в кадр
router->unregisterInput(keyboard); // до уничтожения устройства
```

* `ActionRouter` — обычный класс: `ExportsView` и узел контекста приходят через конструктор.
* `InputAPI` — обычный интерфейс устройства ввода с виртуальным деструктором.
* Более специфичная цепочка модификаторов (`A+Shift`) подавляет общую (`A`).

```sh
xmake build Actions.tests && xmake run Actions.tests
```
