#include <starpu.h>
#include <assert.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>

struct update {
    starpu_data_handle_t handle;
    int* data;
    atomic_int done;
};
static void write_ready(void* arg) {
    struct update* u = arg;
    u->data[2] = 99;
    starpu_data_release(u->handle);
    atomic_store(&u->done, 1);
}
int main(void) {
    struct starpu_conf cfg;
    starpu_conf_init(&cfg);
    cfg.ncpus = 1;
    cfg.ncuda = 0;
    cfg.nopencl = 0;
    assert(starpu_init(&cfg) == 0);
    int values[8] = {0, 1, 2, 3, 4, 5, 6, 7}, copy[8] = {0};
    starpu_data_handle_t h, snapshot;
    starpu_vector_data_register(&h, STARPU_MAIN_RAM, (uintptr_t)values, 8, sizeof(int));
    starpu_vector_data_register(&snapshot, STARPU_MAIN_RAM, (uintptr_t)copy, 8, sizeof(int));
    assert(starpu_data_acquire(h, STARPU_R) == 0);
    struct update u = {.handle = h, .data = values, .done = ATOMIC_VAR_INIT(0)};
    assert(starpu_data_acquire_cb(h, STARPU_RW, write_ready, &u) == 0);
    assert(!atomic_load(&u.done));
    assert(values[2] == 2);
    puts("PASS: external read lease blocks conflicting asynchronous writer");
    starpu_data_release(h);
    struct timespec pause = {0, 1000000};
    for (int i = 0; !atomic_load(&u.done) && i < 5000; ++i) nanosleep(&pause, 0);
    assert(atomic_load(&u.done) && values[2] == 99);
    puts("PASS: writer callback runs after external read release");
    assert(starpu_data_cpy(snapshot, h, 0, NULL, NULL) == 0);
    assert(starpu_data_acquire(snapshot, STARPU_R) == 0);
    assert(starpu_data_acquire(h, STARPU_RW) == 0);
    values[2] = 123;
    starpu_data_release(h);
    assert(copy[2] == 99);
    starpu_data_release(snapshot);
    puts("PASS: separate copied handle preserves old values while source changes");
    starpu_data_unregister(snapshot);
    starpu_data_unregister(h);
    starpu_shutdown();
    return 0;
}
