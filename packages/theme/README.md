# Theme: вид приложения

Инфраструктурный пакет (`id = "Theme"`): одна палитра на консоль и графические интерфейсы.
Цвета живут в `Lattice::TextTheme::system()` — по ней раскрашивают вывод Logger, CLI и
форматтеры, — пакет выставляет каждый стиль параметром. Правка цвета сразу видна в консоли и в
окнах Wgui: страница следит за этими параметрами и выставляет из них CSS-переменные.

```text
Theme ── Stylesheets       font, font_mono (системные + config/theme/fonts/); font_size ∈ [8..36];
│                          scale ∈ [50..250] % (масштаб интерфейса);
│                          palette ∈ {dark-modern, палитры} — выбор варианта от Serialization
├── Palette:palette        params bg, light, acc, h, h2, a, a2, ok, wrn, mut, mut2, err — только базовые цвета
├── FileVariants:style     selected ∈ {standard, compact, …} (выбор стиля), path (путь файла, read-only)
└── FileSet:snippets       флажок на каждый сниппет (no-tab-close, …) и paths (активные пути, read-only)
```

Значение — стиль текста строкой: цвет `#rrggbb` и флаги `bold`, `dim` (`"#7aa2f7 bold"`).
Роли стилей:

| Стиль | Консоль | Wgui |
| --- | --- | --- |
| `bg` | фон встроенной консоли | `--bg` |
| `light` | обычный текст | `--text` |
| `mut2`, `mut` | служебный текст | `--text-secondary`, `--text-muted` |
| `acc` | — | `--accent`: кнопки, слайдеры, выделение |
| `a2` | имена устройств, пометки | `--heading`: заголовки панелей |
| `a` | имена узлов | `--name` |
| `h`, `h2` | заголовки вывода | — |
| `ok`, `wrn`, `err` | успех, предупреждение, ошибка | `--ok`, `--warning`, `--danger` |

Палитра — только базовые цвета, роли `TextTheme::defaults()`; экспорт палитры («Сохранить как вариант») — только они.
Каждый цвет палитры страница Wgui выставляет переменной `--palette-<имя>`.

Предметные цвета — параметры своих узлов, а не палитры: фон сцены — `Graphics/main/background`, метки CLI —
`CLI/param_color`, `CLI/action_color`. По умолчанию они идут за палитрой ссылкой из конфигурации своего пакета
(`background = "&/Theme/palette/bg"`); без Theme ссылка не ставится и остаётся свой цвет, записанный цвет её снимает.
Так же можно связать любой цвет — `edgeColor = "&/Theme/palette/acc"`. Модулю, которому нужен свой стиль в разметке
текста (`<param>`), его по-прежнему объявляет `TextTheme::system().define(...)` при загрузке библиотеки, а параметром
выставляет на своём узле.

## Палитры, темы, сниппеты

**Палитра** — вариант раздела `[Theme.palette]` ([варианты конфигурации](../serialization/README.md#варианты)), то есть
ровно цветов узла `Theme/palette`: умолчание — `config/dark-modern.toml` пакета (вариант `dark-modern`), готовые — `config/palettes/*.toml` (тёмные `nord`,
`gruvbox`, `solarized`, `dracula`, `monokai`; светлые `latte`, `rose-pine-dawn`, `everforest-light` — мягкие, и `solarized-light`, `gruvbox-light`), свои — `user/config/` («Сохранить как вариант» в инспекторе узла `palette` пишет
полную палитру в `user/config/theme/palette/<имя>.toml`). Выбор — `Theme/palette`, в корне рядом с `style`. Смена пишет
цвета на месте, поправленный вручную цвет остаётся поверх. Светлая палитра — та же, со светлым `bg` и тёмным `light`
(текст): производные цвета Wgui считаются от `bg` и текста, нативные элементы следуют яркости `bg`. Консоль тоже берёт
эти цвета, так что светлая палитра рассчитана на светлый терминал.

```toml
# config/palettes/nord.toml
[Theme.palette]
bg  = "#2e3440"
acc = "#88c0d0"
h   = "#81a1c1 bold"
```

`Theme/style/selected` — файловый выбор Serialization (`Lattice::exportFileVariants` на узле `FileVariants:style`). По умолчанию он выбирает `standard`, который поставляет Wgui.
Дополнительные стили лежат в `config/theme/style/` (`compact`, `contrast`, `sharp`, `soft`, `terminal`).
Одноимённый CSS в `user/config/theme/style/` имеет приоритет. Новые варианты находятся при индексации
конфигурации на запуске.

**Сниппет** — файл `<имя>.css` в `packages/*/config/theme/snippets/`, `config/theme/snippets/` или `user/config/theme/snippets/` (`glass`, `hover-tab-close`, `no-animations`, `no-tab-close`, `panel-gaps`). Узел `FileSet:snippets` (`Lattice::exportFileSet`) публикует флажок `Theme/snippets/<имя>` на каждый найденный файл и read-only массив путей `Theme/snippets/paths`.

**Шрифты, размер текста и масштаб** — `Theme/font` (интерфейс), `Theme/font_mono` (моноширинный текст), `Theme/font_size` (целое `[8..36]`, по умолчанию `13`) и `Theme/scale` (целое `[50..250]`, единица `%`, по умолчанию `100` — общий масштаб окон Wgui, независимо от `font_size`).
По умолчанию `font` и `font_mono` подставляют реальные системные шрифты ОС (через заголовок выбора `theme/platform/Platform.hpp` + `Linux.hpp` / `Windows.hpp` / `Apple.hpp`).
Списки вариантов `font` и `font_mono` формируются на старте из файлов `.ttf`/`.otf`/`.woff2`/`.woff` в слоях `packages/*/config/theme/fonts/` → `config/theme/fonts/` → `user/config/theme/fonts/` и установленных системных шрифтов. Имя семейства файла берётся по имени файла без расширения.

Wgui читает пути выбранных CSS через параметры `Theme/style/path` и `Theme/snippets/paths`, подключает их поверх штатного оформления и следит за
изменениями файлов. Палитра, шрифты из конфигов (`@font-face`) и `font`/`font_mono`/`font_size` применяются поверх CSS. Свойства темы описаны в [README Wgui](../wgui/README.md#тема).

## Граница

- **Слой:** инфраструктурные пакеты.
- **Зависит от** `Lattice`, `Lattice::FileVariants` и `Lattice::FileSet` из `lattice-tools`.
- **Не делает:** не применяет стили и не знает разметки GUI; не читает конфигурацию сам — её применяет Serialization; не знает, кто читает палитру: CLI берёт её из `TextTheme::system()`, Wgui — параметрами
  узла `Theme`; без пакета действуют значения по умолчанию, но править их нечем.

```toml
[Packages]
Theme = true
```
