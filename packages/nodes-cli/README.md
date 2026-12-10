# Nodes-cli: CLI-адаптер для Nodes

Пакет связывает сеть нод ([Nodes](../nodes/README.md)) с консолью ([CLI](../cli/README.md))
без зависимости `Nodes` от интерфейса CLI.

## Граница

- **Слой:** инфраструктурные пакеты.
- **Зависит от:** `Nodes`, `CLI`, `Lattice`.
- **Отдаёт:**
  - обработчик удалённого выполнения команд (`exec` / `Nodes::Network::setRun`) через `Console::CommandDispatcher` и `CaptureTerminal` для каждой ветки `Nodes` (включая `Nodes.second` через `configure` + `candidateNodes<Nodes::Network>()`);
  - реализацию `Nodes-cli::Session` (`NodesCli::ChannelTerminal` в ветке `CLI`) для входящих удалённых сессий;
  - действие `/Nodes-cli/session <node>` (`<имя>` или `<ветка>/<имя>` при нескольких ветках `Nodes`).
- **Не делает:** не поднимает сокеты, не ведёт список известных нод и не строит топологию — это делает `Nodes`.
