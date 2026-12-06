# Units

Инфраструктурный пакет открытых размерных осей (`@Axis`), семейств приставок, формул производных
единиц и систем отображения (`si`, `imperial`, `md`, `cgs`) для интернированных единиц экспортов Lattice.

## Граница

Слой — инфраструктурные пакеты. Зависит только от **Lattice**.
Пакеты-источники объявляют нативную единицу прямо на экспорте (`.unit("ms")`, `.unit("fps")`),
интернируя строковую метку в `uint16_t` средствами ядра Lattice без зависимости от `Units`.
`Wgui` и `Telemetry` работают с `/Units` по договорённости через экспорты (`describe`, `resolve`, `divide`, `convert`, `revision`).

```cpp
struct Units::Dimension;                                    // нормализованный вектор степеней осей (AxisId, int8_t)
class Units::Engine;                                        // реестр осей, приставок, парсер формул и стабильных UnitId (uint16_t)
class Units::ObservedTable;                                 // Lattice::Table, обновляющая счётчик при правках
struct Units::DisplaySystem;                                // активная система отображения ([Units.system])
class Units::Manager;                                       // корень /Units: синхронизация таблиц, проверка меток ядра и действия
```

## Устройство

```text
Units                     Manager: revision (ro), actions describe(id), resolve(expr), divide(num, den), convert(v, from, to)
├── prefixes              ObservedTable: Symbol | Family | Scale | Name | Auto | Display
├── units                 ObservedTable: Symbol | Def | Offset | Name | Prefixes | Display (`@Axis` для базовых осей)
└── system                DisplaySystem: варианты [Units.system] (si, imperial, md, cgs)
```

- **Расширение таблиц:** `config/Units.toml` подключает TSV-файлы базовых и доменных пакетов массивом в одну общую таблицу `units` (как `AtomData` в `ClassicMD`).
- **Неизвестные метки и работа без `/Units`:** при отсутствии пакета `Units` инспектор показывает бейдж по метке из словаря ядра; при загруженном `Units` неизвестная метка попадает в статус `/Units` и помечается в описании (`unknown = true`).
- **Системы отображения:** варианты `Serialization` для `[Units.system]` (`packages/units/config/si.toml`, `config/units/systems/*.toml`, `user/config/units/systems/*.toml`). Значения параметров в памяти и сериализации всегда остаются в нативных единицах.

## Проверка

```sh
xmake build -y Units Units.tests && xmake run Units.tests
```
