/* Launcher used by benchmarks/run_language_comparison.sh for every measured
 * run. Runs argv[2..] and writes one line to the file named by argv[1]:
 *
 *   <wall_ns> <peak_rss_kb> <status> <exit_rss_kb> <exit_anon_kb>
 *
 * wall_ns      monotonic wall time from fork to reaping the child
 * peak_rss_kb  ru_maxrss of the reaped child (the counter /usr/bin/time -v
 *              prints)
 * status       exit code, or 128 + signal number
 * exit_rss_kb  VmRSS of the child when it exits, read from /proc/<pid>/status
 *              at the PTRACE_EVENT_EXIT stop: the process has finished all of
 *              its work, but its address space is still mapped. This is the
 *              memory the program still held at the end ("leftover").
 * exit_anon_kb RssAnon at the same point: leftover heap and stacks, without
 *              the file-backed pages of the executable and shared libraries.
 *
 * The child is traced only for the exit event (PTRACE_O_TRACEEXIT); there is
 * no system-call tracing, so the cost is two extra stops per run. The
 * launcher itself is small because ru_maxrss counts from fork: a large
 * parent (such as a Python interpreter) would put a floor under every result.
 * -1 is written for an exit RSS that could not be read. */
#define _GNU_SOURCE
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ptrace.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static void read_exit_rss(pid_t pid, long *rss_kb, long *anon_kb) {
    char path[64];
    char line[256];
    snprintf(path, sizeof path, "/proc/%d/status", (int)pid);
    FILE *in = fopen(path, "r");
    if (!in) return;
    while (fgets(line, sizeof line, in)) {
        if (strncmp(line, "VmRSS:", 6) == 0) *rss_kb = strtol(line + 6, NULL, 10);
        else if (strncmp(line, "RssAnon:", 8) == 0) *anon_kb = strtol(line + 8, NULL, 10);
    }
    fclose(in);
}

int main(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: measure_child <result-file> <program> [args...]\n");
        return 2;
    }
    struct timespec start, end;
    clock_gettime(CLOCK_MONOTONIC, &start);
    pid_t pid = fork();
    if (pid < 0) return 2;
    if (pid == 0) {
        if (ptrace(PTRACE_TRACEME, 0, NULL, NULL) != 0) _exit(126);
        execv(argv[2], argv + 2);
        _exit(127);
    }
    int status = 0;
    struct rusage usage;
    long exit_rss = -1, exit_anon = -1;
    int options_set = 0;
    for (;;) {
        if (wait4(pid, &status, 0, &usage) < 0) {
            if (errno == EINTR) continue;
            return 2;
        }
        if (WIFEXITED(status) || WIFSIGNALED(status)) break;
        if (!WIFSTOPPED(status)) continue;
        int sig = WSTOPSIG(status);
        int deliver = 0;
        if (!options_set && sig == SIGTRAP) {
            /* The stop after execv: from here on, report only the exit. */
            ptrace(PTRACE_SETOPTIONS, pid, NULL,
                   (void *)(long)(PTRACE_O_TRACEEXIT | PTRACE_O_EXITKILL));
            options_set = 1;
        } else if (sig == SIGTRAP && (status >> 16) == PTRACE_EVENT_EXIT) {
            read_exit_rss(pid, &exit_rss, &exit_anon);
        } else {
            deliver = sig; /* an ordinary signal: pass it on unchanged */
        }
        ptrace(PTRACE_CONT, pid, NULL, (void *)(long)deliver);
    }
    clock_gettime(CLOCK_MONOTONIC, &end);
    long long wall_ns = (long long)(end.tv_sec - start.tv_sec) * 1000000000LL + (end.tv_nsec - start.tv_nsec);
    int code = WIFSIGNALED(status) ? 128 + WTERMSIG(status) : WEXITSTATUS(status);
    FILE *out = fopen(argv[1], "w");
    if (!out) return 2;
    fprintf(out, "%lld %ld %d %ld %ld\n", wall_ns, usage.ru_maxrss, code, exit_rss, exit_anon);
    fclose(out);
    return 0;
}
