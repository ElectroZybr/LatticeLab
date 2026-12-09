# Journal-wgui

Адаптер пакета [Journal](../journal/README.md) к веб-интерфейсу [Wgui](../wgui/README.md):
всплывающие уведомления на базе общего компонента `FloatingPanel` (с перетаскиванием,
возвратом к якорю `bottom-right`, кнопкой открытия настроек `/Journal` в инспекторе
и настраиваемым параметром `/Journal-wgui/timeout`, по умолчанию `3` с), панель истории `journal`
с действиями прочитать все (`markRead`) и очистить (`clear`) в шапке панели и отправкой
системных уведомлений ОС по `systemLevels`.

## Граница

Слой — инфраструктурные пакеты (адаптер). Зависит от **Wgui** (`Wgui.api`, `Wgui.web`),
**Journal** (метаданные зависимости и runtime-узел `/Journal`) и **Lattice**. `Journal` о `Journal-wgui` не знает.

Реализации каталога и экспорты:
- параметр `/Journal-wgui/timeout` (`double`, по умолчанию `3.0` с, диапазон `0..60`, `0` отключает автоскрытие);
- `Journal-wgui::Messages` (`PanelView`, `kind = "journal"`) — панель журнала сообщений;
- `Journal-wgui::Notifications` (`FloatingView`, `kind = "journal-notifications"`) — плавающее окно уведомлений (`FloatingPanel`).

## Проверка

```sh
xmake build -y Journal-wgui
```
