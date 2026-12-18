// Allocation-failure backtraces without a startup unwinder load (0.24 WP-5).
//
// glibc's backtrace() loads libgcc_s on first use. The runtime used to call it
// at startup so an allocation failure could still print frames; that mapped
// ~400 KB into every program. Startup now reserves untouched address space
// instead and returns it before the first backtrace. This contract checks:
//   1. after seen_runtime_init, libgcc_s is not mapped (no startup cost);
//   2. with RLIMIT_AS exhausted, a runtime allocation failure still aborts
//      with exit 134 and prints a backtrace with real frames.
// Without the reserve, step 2 prints "(0 frames)".
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

void seen_runtime_init(int argc, char** argv);
void* HashMap_new_with_capacity(int64_t capacity);

#define CHECK(condition)                                                        \
    do {                                                                        \
        if (!(condition)) {                                                     \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
            exit(1);                                                            \
        }                                                                       \
    } while (0)

static void* volatile sink;

static int mapped(const char* name) {
    FILE* maps = fopen("/proc/self/maps", "r");
    CHECK(maps != NULL);
    char line[1024];
    int found = 0;
    while (fgets(line, sizeof(line), maps)) {
        if (strstr(line, name)) found = 1;
    }
    fclose(maps);
    return found;
}

static long vm_bytes(void) {
    FILE* statm = fopen("/proc/self/statm", "r");
    CHECK(statm != NULL);
    long pages = 0;
    CHECK(fscanf(statm, "%ld", &pages) == 1);
    fclose(statm);
    return pages * sysconf(_SC_PAGESIZE);
}

__attribute__((noinline)) static void fail_allocation(void) {
    // 2^40 entries can never be satisfied: the runtime aborts.
    sink = HashMap_new_with_capacity((int64_t)1 << 40);
}

static void exhaust_and_fail(void) {
    struct rlimit limit;
    CHECK(getrlimit(RLIMIT_AS, &limit) == 0);
    rlim_t wanted = (rlim_t)vm_bytes() + ((rlim_t)16 << 20);
    if (limit.rlim_max == RLIM_INFINITY || wanted < limit.rlim_max)
        limit.rlim_cur = wanted;
    else
        limit.rlim_cur = limit.rlim_max;
    CHECK(setrlimit(RLIMIT_AS, &limit) == 0);
    // Use up the remaining address space so loading the unwinder can only
    // succeed through the runtime's reserve.
    for (size_t size = (size_t)8 << 20; size >= 4096;) {
        void* block = malloc(size);
        if (!block) {
            size /= 2;
            continue;
        }
        memset(block, 1, 64);
        sink = block;
    }
    fail_allocation();
    _exit(3);  // not reached: the failure must abort
}

int main(int argc, char** argv) {
    seen_runtime_init(argc, argv);
    CHECK(!mapped("libgcc_s"));

    int err[2];
    CHECK(pipe(err) == 0);
    pid_t child = fork();
    CHECK(child >= 0);
    if (child == 0) {
        close(err[0]);
        dup2(err[1], 2);
        close(err[1]);
        exhaust_and_fail();
    }
    close(err[1]);
    char output[16384];
    size_t used = 0;
    ssize_t got;
    while (used + 1 < sizeof(output) &&
           (got = read(err[0], output + used, sizeof(output) - 1 - used)) > 0)
        used += (size_t)got;
    output[used] = '\0';
    close(err[0]);
    int status = 0;
    CHECK(waitpid(child, &status, 0) == child);
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 134) {
        fprintf(stderr, "child status %d, output:\n%s\n", status, output);
        CHECK(!"allocation failure must exit 134");
    }
    const char* marker = strstr(output, "Seen runtime backtrace (");
    CHECK(marker != NULL);
    int frames = atoi(marker + strlen("Seen runtime backtrace ("));
    if (frames < 3) fprintf(stderr, "child output:\n%s\n", output);
    CHECK(frames >= 3);
    printf("PASS: allocation-failure backtrace without startup unwinder (%d frames)\n",
           frames);
    return 0;
}
