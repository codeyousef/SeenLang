// Concurrent seen_gpu_init / seen_gpu_shutdown must leave one consistent
// context: every init caller agrees on the outcome, nothing is created twice,
// and readers never see a half-built context. Run (plain and UBSan) by
// tests/misc_root_tests/seen_gpu_init_race.sh. It needs a usable Vulkan
// device: without one every init fails, nothing is raced, and it reports SKIP.
#include "../../seen_runtime/seen_gpu.c"
#include <assert.h>
#include <pthread.h>

#define THREADS 4
#define ROUNDS 25

static pthread_barrier_t g_start;
static int64_t g_results[THREADS];

static void* init_worker(void* arg) {
    int index = (int)(intptr_t)arg;
    pthread_barrier_wait(&g_start);
    g_results[index] = seen_gpu_init();
    // A caller told "ready" must see a usable context.
    if (g_results[index] == 1) assert(seen_gpu_is_available() == 1);
    return NULL;
}

static void* shutdown_worker(void* arg) {
    (void)arg;
    pthread_barrier_wait(&g_start);
    seen_gpu_shutdown();
    return NULL;
}

static void run_round(void* (*worker)(void*)) {
    pthread_t threads[THREADS];
    pthread_barrier_init(&g_start, NULL, THREADS);
    for (int i = 0; i < THREADS; i++) {
        assert(pthread_create(&threads[i], NULL, worker, (void*)(intptr_t)i) == 0);
    }
    for (int i = 0; i < THREADS; i++) pthread_join(threads[i], NULL);
    pthread_barrier_destroy(&g_start);
}

int main(void) {
    int64_t first = -1;
    for (int round = 0; round < ROUNDS; round++) {
        run_round(init_worker);
        for (int i = 0; i < THREADS; i++) {
            if (first < 0) first = g_results[i];
            assert(g_results[i] == first);
        }
        assert(seen_gpu_is_available() == first);
        run_round(shutdown_worker);
        assert(seen_gpu_is_available() == 0);
    }
    if (first != 1) {
        // Every init failed, so no context was ever built: the race this
        // test exists for was not exercised (the old code passes here too).
        printf("SKIP: no usable Vulkan device; GPU init race not exercised\n");
        return 0;
    }
    printf("PASS: concurrent GPU init/shutdown agree on a real device\n");
    return 0;
}
