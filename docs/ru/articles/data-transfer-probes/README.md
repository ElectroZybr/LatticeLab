# Автономные пробы готовых библиотек

Дополнение к [сравнению](../DataTransferAlternatives.md). Это исследовательские программы,
а не подключённые зависимости приложения или цели тестов его модулей. Они проверяют
конкретные свойства API на маленьких массивах; производительность и GPU не измеряются.
Не отключать assert при сборке этих проб: в проверках находятся вызовы API.

## Проверенное окружение

- Linux x86_64, компиляторы `cc`/`c++`, autotools, CMake/Ninja и hwloc 2.15.0.
- StarPU master `5d217c323bb38257c3007eef58bc2f236b257a1d` (1.4.99), CPU-only.
- Realm main `331cc9de4bc840989519037737ad5e384f2ee3ad`, CPU-only shared library.
- UCX 1.20.1 уже был установлен; тест использовал только TCP между локальными workers.

Выполнять в отдельном временном каталоге. Не устанавливать библиотеки в систему.
Пути `starpu`, `realm`, `realm-build` ниже относительны к этому каталогу; исходники
проб скопировать сюда из данного каталога документации.

## StarPU

```sh
git clone https://github.com/starpu-runtime/starpu.git starpu
git -C starpu checkout 5d217c323bb38257c3007eef58bc2f236b257a1d
(cd starpu && ./autogen.sh)
(cd starpu && ./configure --prefix="$PWD/../starpu-install" --disable-cuda --disable-opencl --disable-hip --disable-fortran --disable-mpi --disable-build-doc --disable-build-tests --disable-build-examples --disable-socl --disable-openmp)
make -j4 -C starpu/src
cc -std=c11 -D_POSIX_C_SOURCE=200809L -Istarpu/include starpu_probe.c -Lstarpu/src/.libs -Wl,-rpath,"$PWD/starpu/src/.libs" -lstarpu-1.4 -lpthread -o starpu_probe
STARPU_HOME="$PWD/starpu-home" STARPU_WORKERS_NOBIND=1 timeout 25 ./starpu_probe
```

`STARPU_HOME` держит perfmodel/cache в эксперименте, не в пользовательском профиле.
Проба проверяет конфликт R/RW, callback после release и отдельную явную копию handle.

## Realm

```sh
git clone https://github.com/StanfordLegion/realm.git realm
git -C realm checkout 331cc9de4bc840989519037737ad5e384f2ee3ad
cmake -S realm -B realm-build -G Ninja -DCMAKE_BUILD_TYPE=Release -DREALM_ENABLE_CUDA=OFF -DREALM_ENABLE_HIP=OFF -DREALM_ENABLE_HDF5=OFF -DREALM_ENABLE_OPENMP=OFF -DREALM_ENABLE_UCX=OFF -DREALM_ENABLE_GASNETEX=OFF -DREALM_ENABLE_PYTHON=OFF -DREALM_ENABLE_LTO=OFF -DREALM_BUILD_TESTS=OFF -DREALM_BUILD_EXAMPLES=OFF -DREALM_BUILD_BENCHMARKS=OFF -DREALM_BUILD_TUTORIALS=OFF -DREALM_BUILD_DOCS=OFF -DBUILD_SHARED_LIBS=ON
cmake --build realm-build -j4
c++ -std=c++17 -Irealm/src -Irealm-build/include realm_probe.cc -Lrealm-build -Wl,-rpath,"$PWD/realm-build" -lrealm -lpthread -o realm_probe
timeout 25 ./realm_probe -ll:cpu 1 -ll:util 1 -ll:io 0 -ll:csize 16
```

Проба не регистрирует пользовательских задач. Проверяет UserEvent как предусловие,
копирование только строк `[2,4)` и сохранение старого содержимого в отдельном instance.
`external_wait` допустим в этой автономной проверке, но не предлагается для host-цикла Lattice.

## UCX

```sh
cc -std=c11 ucx_probe.c -lucp -luct -lucs -lucm -o ucx_probe
UCX_TLS=tcp timeout 25 ./ucx_probe
```

Нужны доступ к локальным сетевым интерфейсам и TCP-сокетам. Принудительный
`UCX_NET_DEVICES=lo` в проверенном окружении не смог создать маршрут; без этого ограничения
тест прошёл. Транспорт задаётся `UCX_TLS=tcp`, не выбирается автоматически между self/shm/TCP.
Проверяются два диапазона и отсутствие автоматической синхронизации после изменения source.
Два workers находятся в одном процессе: тест не подтверждает удалённый запуск и GPU-direct.

## Результаты

Все три программы завершились с кодом 0; StarPU — 3 PASS, Realm — 3 PASS, UCX — 2 PASS.
StarPU при первом запуске создал модель шины в своём временном каталоге; Realm сообщил
о fallback IPC mailbox в ограниченном окружении. Эти сообщения не использовались для
выводов о производительности. Для сравнительных замеров нужен отдельный бенч, а для
решения о текущем рендере — проверка WGPU, указанная в статье.
