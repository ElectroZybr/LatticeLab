# Сборка и запуск

## Что нужно

- xmake, компилятор C++23 (GCC или Clang);
- ядро Lattice рядом: по умолчанию `../Lattice` (опция `lattice_source`). Ядро подключается как
  xmake-пакет — сторонние зависимости (glm, wgpu-native, yaml-cpp, toml++) xmake ставит сам.

## Сборка

```sh
xmake f -y                                  # конфигурация (по умолчанию — все пакеты)
xmake build -y                              # всё
xmake build -y Graphics                     # одна цель
```

- `--lab_packages=stdio,cli` — собрать только перечисленные пакеты (библиотеки собираются всегда).
- `--lattice_source=<path>` — другая копия ядра.
- Всегда передавай `-y`: без него xmake может молча ждать ответа на вопрос о конфигурации.
- Сборка всего проекта занимает около 30 секунд, инкрементальная — секунды. Дольше — значит
  что-то не так в окружении, а не в коде.

### После правки ядра

Ядро ставится как пакет и само не пересобирается. После правки исходников в `../Lattice`:

```sh
xmake require -f -y lattice              # или lbm-runner, lattice-logger, …
xmake build -y -r <цели, которые его используют>
```

Без `-r` объекты сохранят старую раскладку классов из заголовков ядра, и бинарник упадёт.

## Запуск

```sh
./LatticeLab
```

Что запускать, задаёт `lattice.toml`:

```toml
[Startup]
StdIo = "on"
Nodes = "on"                # ресурсы машины: домены памяти, GPU
ClassicMD.Universe1 = "on"
Shell = ["on", "host"]      # сервис в host-потоке (окно)
CLI = ["on"]
```

Значения runtime по умолчанию — в `config/`. Изменения параметров, сделанные из CLI, сохраняются
в `user/runtime.yaml` и применяются при следующем запуске. Если удалённый или
переименованный параметр мешает запуску, убери его оттуда.

## Форматирование

Стиль — `.clang-format` в корне, весь код (кроме `legacy/`) ему соответствует. Короткий блок
из одного оператора остаётся в одну строку, если влезает в 120 символов; блок из нескольких
операторов clang-format всегда разворачивает.
Короткие `struct` из одной строки (`struct VZ { using type = float; };`) тоже остаются в одну
строку. Конфигурация проверена на clang-format 23; версия, где нет
`AllowShortRecordOnASingleLine`, откажется её читать.
Пустую строку между многострочными `struct` и `class` форматтер не добавляет, а только
сохраняет: ставь её сам. Группа однострочных тегов (`struct PX { using type = float; };` подряд)
обёрнута в `// clang-format off` / `// clang-format on`, чтобы остаться без пустых строк.

```sh
clang-format -i path/File.cpp path/File.hpp           # свои файлы целиком
clang-format --dry-run --Werror path/File.cpp         # только проверить
```

Весь код уже в стиле, поэтому файл форматируется целиком. Чужие незакоммиченные файлы не
трогай. `git clang-format` форматирует только изменённые строки, но без `--force` отказывается
работать с неиндексированными правками.

## Тесты

У каждого модуля одна цель тестов на [lattice-test](../../../Lattice/libs/lattice-test/README.md).
Тесты библиотек не линкуют runtime; интеграционные тесты композиции подключают его явно:

```sh
xmake build -y Boundaries.tests && xmake run Boundaries.tests
```

GPU-проверки пропускаются, если нет адаптера.

## Бенчи

Бенчи — цели `<Name>.bench` (BmRunner). Быстрый прогон:

```sh
xmake run Graphics.bench SdfMesh
```

С историей результатов — `lbm` (ставится в ядре: `xmake install-lbm` в `../Lattice`):

```sh
lbm list                                   # наборы
lbm run Graphics SdfMesh --save -m "что изменилось"
lbm log                                    # сохранённые прогоны
lbm compare                                # последний против baseline или предыдущего
lbm regressions                            # что стало хуже
```

Результаты — git-репозиторий `lbm-results/` в корне проекта. Подробно —
[BmRunner](../../../Lattice/docs/ru/articles/BmRunner.md), [BmHistory](../../../Lattice/docs/ru/articles/BmHistory.md).

### Поиск и запуск через ltest

```sh
ltest list                               # наборы
ltest run                                # всё, краткая сводка
ltest run Boundaries '*Walls*' --json
ltest list '*' '*Walls*'                 # что будет запущено
ltest run Tasks -v                       # живой ход тестов
```

Установка из ядра: `xmake install-ltest`. Логи прогона временные; `--logs <dir>` сохраняет их.
[Протокол и API](../../../Lattice/docs/ru/articles/Testing.md). Прямой вход до создания runtime —
те же аргументы после `-t`:

```sh
./LatticeLab -t                          # все тесты
./LatticeLab -t list                     # наборы
./LatticeLab -t Tasks -v                 # один набор, живой ход
./LatticeLab -t run Boundaries '*Walls*' --json
```

Набор можно запустить и сам: `./build/tests/Tasks.tests ['фильтр'] [-v] [--list] [--json]`.
