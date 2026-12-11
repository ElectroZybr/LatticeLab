# Actions: маршрутизация ввода

Модуль без своей ветки (`Actions.core`, без `compose.cpp`). `ActionRouter` связывает
триггеры устройств ввода с runtime-экспортами (действия и параметры) и реализует
`Lattice::Table` (строки `verb`, `triggers`, `mode`, `op`, `delta`), `BindsLoader` читает
и снимает раздел `[binds]` документов через заголовочный контракт `Lattice::DocumentIO`
из `lattice-tools`. Зависит только от Lattice. Роутер имеет смысл только в контексте окна, поэтому его
создаёт пакет окна в своей ветке — Shell или Wgui:

```text
Shell / Wgui
├── ActionRouter:router       Lattice::Table, view/addRow, add/edit/remove
├── BindsLoader:bindsLoader   → router, io; action load
└── FileVariants:bindsVariants  варианты binds (standard и пользовательские) через Serialization
```

Сам `Actions` ничего не знает о конкретных устройствах, ОС и клавиатурных модификаторах:
любое сочетание `A+B` для него — неупорядоченное множество триггеров (для осей первый токен
задаёт ось, остальные — кнопки-условия). Чтобы один файл биндов подходил к любому окну,
адаптеры клавиатуры (`GlfwKeyboard` в Shell, `input.js` в Wgui) публикуют единые имена:
клавиши — значения `code` из W3C UI Events (`KeyW`, `ControlLeft`, `Digit1`), модификатор любой
стороны — `Control`, `Shift`, `Alt`, `Meta` и кроссплатформенный `Mod` (`Meta` на macOS,
`Control` на Linux/Windows), мышь — `MouseLeft`, `MouseDelta`, `MouseWheel`, `MousePos`.
Имена, которых ещё не зарегистрировало ни одно устройство, бинд создаёт сам: устройству,
сообщающему триггеры по имени (клавиши веб-страницы), свой список не нужен; опечатка
ничего не связывает и видна в логе бинда. `InputState` — состояние кнопок и осей для
реализаций устройств.

Композиция пакета-потребителя размещает `ActionRouter` с контрактом `Lattice::Table`
(`Lattice::exportTable(router)` + действия `add`, `edit`, `remove`) и при необходимости
подключает `FileVariants` к `BindsLoader::loadPreset` / `capture` и `ActionRouter::changes`.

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
