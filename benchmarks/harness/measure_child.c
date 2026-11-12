/* Tiny launcher used by benchmarks/run_language_comparison.sh when GNU
 * /usr/bin/time is not installed. Runs argv[2..] and writes
 * "<wall_ns> <ru_maxrss_kb> <status>" to the file named by argv[1].
 *
 * ru_maxrss survives exec, so the launcher must be small: measuring from a
 * large parent (e.g. a Python interpreter) would put a floor of that parent's
 * own resident size under every result. This program is the same mechanism
 * /usr/bin/time -v uses (wait4 + ru_maxrss). */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

int main(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: measure_child <result-file> <program> [args...]\n");
        return 2;
    }
    struct timespec start, end;
    clock_gettime(CLOCK_MONOTONIC, &start);
    pid_t pid = vfork();
    if (pid < 0) return 2;
    if (pid == 0) {
        execv(argv[2], argv + 2);
        _exit(127);
    }
    int status = 0;
    struct rusage usage;
    if (wait4(pid, &status, 0, &usage) < 0) return 2;
    clock_gettime(CLOCK_MONOTONIC, &end);
    long long wall_ns = (long long)(end.tv_sec - start.tv_sec) * 1000000000LL + (end.tv_nsec - start.tv_nsec);
    int code = WIFSIGNALED(status) ? 128 + WTERMSIG(status) : WEXITSTATUS(status);
    FILE *out = fopen(argv[1], "w");
    if (!out) return 2;
    fprintf(out, "%lld %ld %d\n", wall_ns, usage.ru_maxrss, code);
    fclose(out);
    return 0;
}
