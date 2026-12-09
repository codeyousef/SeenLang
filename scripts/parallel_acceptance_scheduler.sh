#!/usr/bin/env bash
# Run Stage-1 acceptance groups concurrently inside the caller's verified
# aggregate memory scope.
#
# This scheduler never creates a cgroup and never changes a kernel limit: the
# aggregate scope's memory.max stays the total for every group combined. It
# adds two userspace defenses below that kernel cap:
#
#   * admission: a group starts only when the scope's unreclaimable memory
#     (anon + shmem + kernel + dirty/writeback file pages from memory.stat)
#     plus one group budget fits below memory.max minus a margin. The first
#     group is always admitted when nothing else runs, so the scheduler can
#     never starve itself.
#   * pressure relief: the budget is an admission reservation, not a kill
#     limit; a group may grow past it while the scope has room. When the
#     scope's unreclaimable memory comes within half the margin of memory.max
#     with more than one group running, the most recently started group is
#     stopped and requeued to run alone after the others, so one large test
#     never takes the run down and every group still completes. Each group's
#     process tree is sampled for proportional set size (PSS) for the report.
#
# Every group runs in its own session so that one group can be stopped
# without signalling the others. Each group writes its own log; the caller's
# command receives "--group <name>" as its final arguments.
#
# Exit status: 0 when every group passed, 3 when every group passed or was
# incomplete (status 3 from the group), 1 when any group failed or was killed,
# 2 for invalid usage, 143 when the scheduler itself was interrupted.

set -uo pipefail

LOG_DIR=""
PARALLEL=""
BUDGET_KB=""
MARGIN_KB=""
CGROUP_DIR=""
POLL_SECS=2
KEEPGOING_MAIN=""
GROUP_NAMES=()
EXCLUSIVE_SETS=()
CHILD_COMMAND=()
LOG_TAIL_LINES=${SEEN_ACCEPTANCE_LOG_TAIL_LINES:-80}

usage() {
    cat >&2 <<'EOF'
Usage: parallel_acceptance_scheduler.sh --log-dir DIR --parallel N --budget-kb KB
           --margin-kb KB --cgroup-dir DIR [--poll-secs S]
           [--exclusive g1,g2]... [--keepgoing-log PATH]
           --group NAME [--group NAME]... -- command [args...]

Starts at most N groups at once. Each group runs "command args... --group NAME"
with stdout and stderr in DIR/NAME.log.
EOF
}

fail_usage() {
    echo "stage1 parallel: $*" >&2
    usage
    exit 2
}

is_nonnegative_integer() {
    case "${1:-}" in
        ''|*[!0-9]*) return 1 ;;
        *) return 0 ;;
    esac
}

is_positive_integer() {
    is_nonnegative_integer "${1:-}" && [ "$1" -gt 0 ]
}

while [ "$#" -gt 0 ]; do
    case "$1" in
        --log-dir) [ "$#" -ge 2 ] || fail_usage "--log-dir needs a value"; LOG_DIR=$2; shift 2 ;;
        --parallel) [ "$#" -ge 2 ] || fail_usage "--parallel needs a value"; PARALLEL=$2; shift 2 ;;
        --budget-kb) [ "$#" -ge 2 ] || fail_usage "--budget-kb needs a value"; BUDGET_KB=$2; shift 2 ;;
        --margin-kb) [ "$#" -ge 2 ] || fail_usage "--margin-kb needs a value"; MARGIN_KB=$2; shift 2 ;;
        --cgroup-dir) [ "$#" -ge 2 ] || fail_usage "--cgroup-dir needs a value"; CGROUP_DIR=$2; shift 2 ;;
        --poll-secs) [ "$#" -ge 2 ] || fail_usage "--poll-secs needs a value"; POLL_SECS=$2; shift 2 ;;
        --exclusive) [ "$#" -ge 2 ] || fail_usage "--exclusive needs a value"; EXCLUSIVE_SETS+=("$2"); shift 2 ;;
        --keepgoing-log) [ "$#" -ge 2 ] || fail_usage "--keepgoing-log needs a value"; KEEPGOING_MAIN=$2; shift 2 ;;
        --group) [ "$#" -ge 2 ] || fail_usage "--group needs a value"; GROUP_NAMES+=("$2"); shift 2 ;;
        --) shift; CHILD_COMMAND=("$@"); break ;;
        -h|--help) usage; exit 0 ;;
        *) fail_usage "unknown option: $1" ;;
    esac
done

[ -n "$LOG_DIR" ] && [ -d "$LOG_DIR" ] && [ ! -L "$LOG_DIR" ] && [ -w "$LOG_DIR" ] ||
    fail_usage "--log-dir must be an existing writable directory"
is_positive_integer "$PARALLEL" || fail_usage "--parallel must be a positive integer"
is_positive_integer "$BUDGET_KB" || fail_usage "--budget-kb must be a positive integer"
is_nonnegative_integer "$MARGIN_KB" || fail_usage "--margin-kb must be a non-negative integer"
is_positive_integer "$POLL_SECS" || fail_usage "--poll-secs must be a positive integer"
is_positive_integer "$LOG_TAIL_LINES" || LOG_TAIL_LINES=80
[ "${#GROUP_NAMES[@]}" -gt 0 ] || fail_usage "at least one --group is required"
[ "${#CHILD_COMMAND[@]}" -gt 0 ] || fail_usage "missing command after --"
for group_name in "${GROUP_NAMES[@]}"; do
    case "$group_name" in
        ''|*[!a-z0-9-]*) fail_usage "unsafe group name: $group_name" ;;
    esac
done
[ -n "$CGROUP_DIR" ] && [ -r "$CGROUP_DIR/memory.current" ] &&
    [ -r "$CGROUP_DIR/memory.max" ] ||
    fail_usage "--cgroup-dir must expose readable memory.current and memory.max"

read_first_line() {
    local path=$1
    local value=""
    IFS= read -r value < "$path" 2>/dev/null || true
    printf '%s' "$value"
}

MEMORY_MAX_BYTES=$(read_first_line "$CGROUP_DIR/memory.max")
is_positive_integer "$MEMORY_MAX_BYTES" ||
    fail_usage "aggregate memory.max is not a finite positive value: $MEMORY_MAX_BYTES"
MEMORY_MAX_KB=$((MEMORY_MAX_BYTES / 1024))
ADMISSION_CEILING_KB=$((MEMORY_MAX_KB - MARGIN_KB))
[ "$ADMISSION_CEILING_KB" -ge "$BUDGET_KB" ] ||
    fail_usage "one group budget ($BUDGET_KB KiB) does not fit below memory.max minus margin ($ADMISSION_CEILING_KB KiB)"
# The kernel cap is authoritative; never schedule more budgets than it holds.
budget_slots=$((ADMISSION_CEILING_KB / BUDGET_KB))
if [ "$PARALLEL" -gt "$budget_slots" ]; then
    PARALLEL=$budget_slots
fi

TRUSTED_SETSID=""
for setsid_candidate in /usr/bin/setsid /bin/setsid; do
    if [ -f "$setsid_candidate" ] && [ -x "$setsid_candidate" ] &&
        [ ! -L "$setsid_candidate" ]; then

        TRUSTED_SETSID=$setsid_candidate
        break
    fi
done
[ -n "$TRUSTED_SETSID" ] || {
    echo "stage1 parallel: no trusted absolute setsid executable is available" >&2
    exit 2
}

# Unreclaimable memory charged to the aggregate scope, in KiB. Clean page
# cache is reclaimed by the kernel before an OOM and must not block
# admission; anonymous, shared-memory, kernel and dirty/writeback pages cannot
# be reclaimed without swap (memory.swap.max is 0).
aggregate_pressure_kb() {
    local key value
    local anon=0 shmem=0 kernel="" dirty=0 writeback=0
    local kernel_parts=0 have_stat=0

    if [ -r "$CGROUP_DIR/memory.stat" ]; then
        while read -r key value; do
            is_nonnegative_integer "$value" || continue
            have_stat=1
            case "$key" in
                anon) anon=$value ;;
                shmem) shmem=$value ;;
                kernel) kernel=$value ;;
                file_dirty) dirty=$value ;;
                file_writeback) writeback=$value ;;
                kernel_stack|pagetables|sec_pagetables|percpu|sock|slab_unreclaimable)
                    kernel_parts=$((kernel_parts + value)) ;;
            esac
        done < "$CGROUP_DIR/memory.stat"
    fi
    if [ "$have_stat" = 1 ]; then
        [ -n "$kernel" ] || kernel=$kernel_parts
        printf '%s\n' $(((anon + shmem + kernel + dirty + writeback + 1023) / 1024))
        return 0
    fi
    # Without memory.stat, fall back to the conservative total charge.
    value=$(read_first_line "$CGROUP_DIR/memory.current")
    is_nonnegative_integer "$value" || value=$MEMORY_MAX_BYTES
    printf '%s\n' $(((value + 1023) / 1024))
}

declare -A GROUP_STATE=()      # pending | running | done
declare -A GROUP_PGID=()
declare -A GROUP_LAUNCHER=()
declare -A GROUP_TOKEN=()
declare -A GROUP_START=()
declare -A GROUP_END=()
declare -A GROUP_RC=()
declare -A GROUP_REASON=()
declare -A GROUP_PEAK_KB=()
declare -A GROUP_PEAK_TASKS=()
declare -A GROUP_SOLO=()       # 1 after a pressure requeue: runs alone
declare -A GROUP_ATTEMPTS=()
declare -A GROUP_SEQ=()        # launch order; the youngest is requeued first
LAUNCH_SEQ=0

for group_name in "${GROUP_NAMES[@]}"; do
    [ -z "${GROUP_STATE[$group_name]:-}" ] ||
        fail_usage "duplicate group: $group_name"
    GROUP_STATE[$group_name]=pending
    GROUP_PEAK_KB[$group_name]=0
    GROUP_PEAK_TASKS[$group_name]=0
    for suffix in log status pid keepgoing; do
        rm -f -- "$LOG_DIR/$group_name.$suffix" "$LOG_DIR/$group_name.$suffix.tmp"
    done
done

log() {
    printf '[stage1 parallel %(%H:%M:%S)T] %s\n' -1 "$*"
}

running_groups() {
    local group_name
    for group_name in "${GROUP_NAMES[@]}"; do
        [ "${GROUP_STATE[$group_name]}" = running ] && printf '%s\n' "$group_name"
    done
}

running_count() {
    local count=0 group_name
    for group_name in "${GROUP_NAMES[@]}"; do
        [ "${GROUP_STATE[$group_name]}" = running ] && count=$((count + 1))
    done
    printf '%s\n' "$count"
}

conflicts_with_running() {
    local candidate=$1
    local set member running_member
    local members=()
    for set in "${EXCLUSIVE_SETS[@]}"; do
        case ",$set," in
            *",$candidate,"*) ;;
            *) continue ;;
        esac
        IFS=, read -r -a members <<< "$set"
        for member in "${members[@]}"; do
            [ "$member" != "$candidate" ] || continue
            for running_member in $(running_groups); do
                [ "$running_member" != "$member" ] || return 0
            done
        done
    done
    return 1
}

launch_group() {
    local group_name=$1
    local log_file="$LOG_DIR/$group_name.log"
    local status_file="$LOG_DIR/$group_name.status"
    local pid_file="$LOG_DIR/$group_name.pid"
    local token="seen-acceptance-$$-$group_name-$RANDOM$RANDOM"
    local group_env=(SEEN_ACCEPTANCE_GROUP="$group_name"
        SEEN_ACCEPTANCE_GROUP_TOKEN="$token")
    local attempt=0 leader=""

    if [ -n "$KEEPGOING_MAIN" ]; then
        group_env+=(KEEPGOING_LOG="$LOG_DIR/$group_name.keepgoing")
        : > "$LOG_DIR/$group_name.keepgoing"
    fi
    (
        trap - INT TERM HUP
        child_status=0
        env "${group_env[@]}" "$TRUSTED_SETSID" -w bash -c '
            pid_file=$1
            shift
            printf "%s\n" "$$" > "$pid_file.tmp" && mv -f -- "$pid_file.tmp" "$pid_file" || exit 126
            exec "$@"
        ' seen-acceptance-group "$pid_file" "${CHILD_COMMAND[@]}" --group "$group_name" \
            > "$log_file" 2>&1 < /dev/null || child_status=$?
        printf '%s\n' "$child_status" > "$status_file.tmp" &&
            mv -f -- "$status_file.tmp" "$status_file"
    ) 2>>"$log_file" &
    GROUP_LAUNCHER[$group_name]=$!
    GROUP_TOKEN[$group_name]=$token
    GROUP_START[$group_name]=$SECONDS
    LAUNCH_SEQ=$((LAUNCH_SEQ + 1))
    GROUP_SEQ[$group_name]=$LAUNCH_SEQ
    GROUP_STATE[$group_name]=running
    while [ "$attempt" -lt 200 ]; do
        if [ -s "$pid_file" ]; then
            leader=$(read_first_line "$pid_file")
            break
        fi
        [ ! -e "$status_file" ] || break
        sleep 0.05
        attempt=$((attempt + 1))
    done
    if is_positive_integer "$leader"; then
        GROUP_PGID[$group_name]=$leader
    else
        GROUP_PGID[$group_name]=""
    fi
    log "started $group_name (session leader ${leader:-unknown}); log $log_file"
}

# One process-table snapshot; prints "group pss_kb tasks" for each running
# group. A process belongs to a group when it is in the group's process group
# or descends from any process that does.
sample_groups() {
    local roots="" group_name
    for group_name in $(running_groups); do
        [ -n "${GROUP_PGID[$group_name]:-}" ] || continue
        roots="$roots $group_name:${GROUP_PGID[$group_name]}"
    done
    [ -n "$roots" ] || return 0
    ps -e -o pid=,ppid=,pgid=,nlwp= 2>/dev/null | awk -v roots="$roots" '
        BEGIN {
            root_count = split(roots, pairs, " ")
            for (i = 1; i <= root_count; i++) {
                split(pairs[i], kv, ":")
                group_of_pgid[kv[2]] = kv[1]
                names[i] = kv[1]
            }
        }
        {
            n += 1
            pid[n] = $1; parent[n] = $2; pgid[n] = $3; threads[n] = $4
            if ($3 in group_of_pgid) owner[$1] = group_of_pgid[$3]
        }
        END {
            changed = 1
            while (changed) {
                changed = 0
                for (i = 1; i <= n; i++) {
                    if (!(pid[i] in owner) && (parent[i] in owner)) {
                        owner[pid[i]] = owner[parent[i]]
                        changed = 1
                    }
                }
            }
            for (i = 1; i <= n; i++) {
                if (!(pid[i] in owner)) continue
                g = owner[pid[i]]
                tasks[g] += threads[i]
                kb = 0
                found = 0
                file = "/proc/" pid[i] "/smaps_rollup"
                while ((getline line < file) > 0) {
                    if (line ~ /^Pss:/) { split(line, f, " "); kb = f[2]; found = 1; break }
                }
                close(file)
                if (!found) {
                    file = "/proc/" pid[i] "/status"
                    while ((getline line < file) > 0) {
                        if (line ~ /^VmRSS:/) { split(line, f, " "); kb = f[2]; break }
                    }
                    close(file)
                }
                pss[g] += kb
            }
            for (i = 1; i <= root_count; i++) {
                g = names[i]
                printf "%s %d %d\n", g, pss[g] + 0, tasks[g] + 0
            }
        }
    '
}

group_tree_pids() {
    local leader=$1
    ps -e -o pid=,ppid=,pgid= 2>/dev/null | awk -v leader="$leader" '
        { n += 1; pid[n] = $1; parent[n] = $2; if ($3 == leader || $1 == leader) member[$1] = 1 }
        END {
            changed = 1
            while (changed) {
                changed = 0
                for (i = 1; i <= n; i++)
                    if (!(pid[i] in member) && (parent[i] in member)) { member[pid[i]] = 1; changed = 1 }
            }
            for (p in member) print p
        }
    '
}

# Processes that carry the group's token but escaped both its process group
# and its parent chain (for example a daemonized helper).
token_pids() {
    local token=$1
    local candidates pid entry
    if [ -r "$CGROUP_DIR/cgroup.procs" ]; then
        candidates=$(cat "$CGROUP_DIR/cgroup.procs" 2>/dev/null || true)
    else
        candidates=$(ps -e -o pid= 2>/dev/null || true)
    fi
    for pid in $candidates; do
        is_positive_integer "$pid" || continue
        [ "$pid" != "$$" ] || continue
        [ -r "/proc/$pid/environ" ] || continue
        while IFS= read -r -d '' entry; do
            if [ "$entry" = "SEEN_ACCEPTANCE_GROUP_TOKEN=$token" ]; then
                printf '%s\n' "$pid"
                break
            fi
        done 2>/dev/null < "/proc/$pid/environ"
    done
}

kill_group() {
    local group_name=$1
    local reason=$2
    local leader=${GROUP_PGID[$group_name]:-}
    local token=${GROUP_TOKEN[$group_name]:-}
    local attempt pids pid

    [ -n "${GROUP_REASON[$group_name]:-}" ] || GROUP_REASON[$group_name]=$reason
    log "stopping $group_name: $reason"
    for attempt in 1 2 3 4 5; do
        pids=""
        if is_positive_integer "$leader" && [ "$leader" -gt 1 ]; then
            kill -KILL -- "-$leader" 2>/dev/null || true
            pids=$(group_tree_pids "$leader")
        fi
        if [ -n "$token" ]; then
            pids="$pids $(token_pids "$token")"
        fi
        pids=$(printf '%s\n' $pids | sort -u)
        [ -n "$pids" ] || break
        for pid in $pids; do
            is_positive_integer "$pid" || continue
            [ "$pid" != "$$" ] || continue
            kill -KILL "$pid" 2>/dev/null || true
        done
        sleep 0.2
    done
}

reap_finished() {
    local group_name status_file rc
    for group_name in $(running_groups); do
        status_file="$LOG_DIR/$group_name.status"
        [ -s "$status_file" ] || continue
        rc=$(read_first_line "$status_file")
        is_nonnegative_integer "$rc" || rc=1
        wait "${GROUP_LAUNCHER[$group_name]}" 2>/dev/null || true
        # A group's own exit must not leave its daemonized helpers behind.
        if [ -n "${GROUP_TOKEN[$group_name]:-}" ] &&
            [ -n "$(token_pids "${GROUP_TOKEN[$group_name]}")" ]; then

            kill_group "$group_name" "left processes running after it exited"
            [ "$rc" -ne 0 ] || rc=125
        fi
        GROUP_RC[$group_name]=$rc
        GROUP_END[$group_name]=$SECONDS
        GROUP_STATE[$group_name]=done
        log "finished $group_name with status $rc after $(format_duration $((SECONDS - GROUP_START[$group_name])))"
    done
}

# Stop a running group and put it back in the queue to run alone. Its partial
# log and keep-going record are kept beside the new attempt's.
requeue_group() {
    local group_name=$1
    local reason=$2
    local attempt=$(( ${GROUP_ATTEMPTS[$group_name]:-1} ))
    local suffix
    kill_group "$group_name" "$reason; requeued to run alone"
    wait "${GROUP_LAUNCHER[$group_name]}" 2>/dev/null || true
    for suffix in log keepgoing; do
        [ -e "$LOG_DIR/$group_name.$suffix" ] &&
            mv -f -- "$LOG_DIR/$group_name.$suffix" \
                "$LOG_DIR/$group_name.attempt$attempt.$suffix"
    done
    rm -f -- "$LOG_DIR/$group_name.status" "$LOG_DIR/$group_name.pid"
    unset "GROUP_REASON[$group_name]"
    GROUP_ATTEMPTS[$group_name]=$((attempt + 1))
    GROUP_SOLO[$group_name]=1
    GROUP_STATE[$group_name]=pending
}

youngest_running_group() {
    local group_name youngest="" seq=-1
    for group_name in $(running_groups); do
        if [ "${GROUP_SEQ[$group_name]}" -gt "$seq" ]; then
            seq=${GROUP_SEQ[$group_name]}
            youngest=$group_name
        fi
    done
    printf '%s\n' "$youngest"
}

enforce_budgets() {
    local group_name kb tasks pressure_kb relief_kb youngest
    while read -r group_name kb tasks; do
        [ -n "$group_name" ] || continue
        [ "${GROUP_STATE[$group_name]:-}" = running ] || continue
        if [ "$kb" -gt "${GROUP_PEAK_KB[$group_name]}" ]; then
            GROUP_PEAK_KB[$group_name]=$kb
        fi
        if [ "$tasks" -gt "${GROUP_PEAK_TASKS[$group_name]}" ]; then
            GROUP_PEAK_TASKS[$group_name]=$tasks
        fi
    done < <(sample_groups)
    [ "$(running_count)" -gt 1 ] || return 0
    pressure_kb=$(aggregate_pressure_kb)
    relief_kb=$((MEMORY_MAX_KB - MARGIN_KB / 2))
    if [ "$pressure_kb" -gt "$relief_kb" ]; then
        youngest=$(youngest_running_group)
        [ -n "$youngest" ] || return 0
        requeue_group "$youngest" \
            "unreclaimable ${pressure_kb} KiB passed ${relief_kb} KiB"
    fi
}

format_duration() {
    local total=${1:-0}
    printf '%d:%02d:%02d' $((total / 3600)) $(((total % 3600) / 60)) $((total % 60))
}

INTERRUPTED=0
on_signal() {
    local group_name
    INTERRUPTED=1
    trap - INT TERM HUP
    for group_name in $(running_groups); do
        kill_group "$group_name" "scheduler interrupted"
    done
}
trap on_signal INT TERM HUP

log "aggregate memory.max $MEMORY_MAX_KB KiB; per-group budget $BUDGET_KB KiB; margin $MARGIN_KB KiB; at most $PARALLEL concurrent groups"
waiting_reason=""
while :; do
    reap_finished
    if [ "$INTERRUPTED" = 1 ]; then
        sleep 0.2
        reap_finished
        [ "$(running_count)" -gt 0 ] && continue
        break
    fi
    enforce_budgets

    pending_left=0
    for group_name in "${GROUP_NAMES[@]}"; do
        [ "${GROUP_STATE[$group_name]}" = pending ] && pending_left=$((pending_left + 1))
    done
    [ "$pending_left" -gt 0 ] || [ "$(running_count)" -gt 0 ] || break

    while [ "$pending_left" -gt 0 ] && [ "$(running_count)" -lt "$PARALLEL" ]; do
        candidate=""
        solo_running=0
        for group_name in $(running_groups); do
            [ "${GROUP_SOLO[$group_name]:-0}" != 1 ] || solo_running=1
        done
        if [ "$solo_running" = 1 ]; then
            reason="a requeued group is running alone"
            [ "$waiting_reason" = "$reason" ] || log "waiting: $reason"
            waiting_reason=$reason
            break
        fi
        for group_name in "${GROUP_NAMES[@]}"; do
            [ "${GROUP_STATE[$group_name]}" = pending ] || continue
            if conflicts_with_running "$group_name"; then
                continue
            fi
            # A requeued group starts only when nothing else runs, and only
            # after every ordinary group has had its turn.
            if [ "${GROUP_SOLO[$group_name]:-0}" = 1 ]; then
                [ "$(running_count)" -eq 0 ] || continue
                ordinary_pending=0
                for other in "${GROUP_NAMES[@]}"; do
                    [ "${GROUP_STATE[$other]}" = pending ] &&
                        [ "${GROUP_SOLO[$other]:-0}" != 1 ] && ordinary_pending=1
                done
                [ "$ordinary_pending" = 0 ] || continue
            fi
            candidate=$group_name
            break
        done
        if [ -z "$candidate" ]; then
            reason="exclusive groups are running or a requeued group waits to run alone"
            [ "$waiting_reason" = "$reason" ] || log "waiting: $reason"
            waiting_reason=$reason
            break
        fi
        if [ "$(running_count)" -gt 0 ]; then
            pressure_kb=$(aggregate_pressure_kb)
            if [ $((pressure_kb + BUDGET_KB)) -gt "$ADMISSION_CEILING_KB" ]; then
                reason="unreclaimable ${pressure_kb} KiB + budget ${BUDGET_KB} KiB exceeds ${ADMISSION_CEILING_KB} KiB"
                [ "$waiting_reason" = "$reason" ] || log "waiting before $candidate: $reason"
                waiting_reason=$reason
                break
            fi
        fi
        waiting_reason=""
        launch_group "$candidate"
        pending_left=$((pending_left - 1))
    done
    sleep "$POLL_SECS"
done

overall=0
failed_groups=()
printf '\n%-14s %-34s %9s %12s %6s  %s\n' GROUP STATUS DURATION PEAK_PSS_KB TASKS LOG
for group_name in "${GROUP_NAMES[@]}"; do
    log_file="$LOG_DIR/$group_name.log"
    case "${GROUP_STATE[$group_name]}" in
        pending)
            label="NOT STARTED"
            duration="-"
            overall=1
            ;;
        *)
            rc=${GROUP_RC[$group_name]:-1}
            duration=$(format_duration $((${GROUP_END[$group_name]:-$SECONDS} - ${GROUP_START[$group_name]:-$SECONDS})))
            if [ -n "${GROUP_REASON[$group_name]:-}" ]; then
                label="KILLED($rc)"
                overall=1
                failed_groups+=("$group_name")
            elif [ "$rc" -eq 0 ]; then
                label=PASS
            elif [ "$rc" -eq 3 ]; then
                label="INCOMPLETE(3)"
                [ "$overall" -ne 0 ] || overall=3
            else
                label="FAIL($rc)"
                overall=1
                failed_groups+=("$group_name")
            fi
            ;;
    esac
    if [ -n "$KEEPGOING_MAIN" ] && [ -f "$LOG_DIR/$group_name.keepgoing" ]; then
        label="$label kg=$(wc -l < "$LOG_DIR/$group_name.keepgoing" | tr -d ' ')"
    fi
    printf '%-14s %-34s %9s %12s %6s  %s\n' "$group_name" "$label" "$duration" \
        "${GROUP_PEAK_KB[$group_name]}" "${GROUP_PEAK_TASKS[$group_name]}" "$log_file"
    if [ -n "${GROUP_REASON[$group_name]:-}" ]; then
        printf '%-14s   reason: %s\n' "" "${GROUP_REASON[$group_name]}"
    fi
done

for group_name in "${failed_groups[@]}"; do
    printf '\n--- %s log tail (last %s lines): %s ---\n' "$group_name" \
        "$LOG_TAIL_LINES" "$LOG_DIR/$group_name.log"
    tail -n "$LOG_TAIL_LINES" -- "$LOG_DIR/$group_name.log" 2>/dev/null || true
    printf -- '--- end %s ---\n' "$group_name"
done
for group_name in "${GROUP_NAMES[@]}"; do
    [ "${GROUP_RC[$group_name]:-}" = 3 ] || continue
    printf '\n%s deferred entries:\n' "$group_name"
    grep -F 'DEFERRED envelope' -- "$LOG_DIR/$group_name.log" 2>/dev/null || true
done

if [ -n "$KEEPGOING_MAIN" ]; then
    for group_name in "${GROUP_NAMES[@]}"; do
        [ -s "$LOG_DIR/$group_name.keepgoing" ] || continue
        sed "s/^/[$group_name] /" -- "$LOG_DIR/$group_name.keepgoing" >> "$KEEPGOING_MAIN"
    done
    for group_name in "${GROUP_NAMES[@]}"; do
        if [ -n "${GROUP_REASON[$group_name]:-}" ]; then
            printf '[%s] KILLED(%s): %s\n' "$group_name" "${GROUP_RC[$group_name]:-?}" \
                "${GROUP_REASON[$group_name]}" >> "$KEEPGOING_MAIN"
        elif [ "${GROUP_STATE[$group_name]}" = done ] &&
            [ "${GROUP_RC[$group_name]}" -ne 0 ] && [ "${GROUP_RC[$group_name]}" -ne 3 ]; then
            printf '[%s] GROUP EXIT(%s): see %s\n' "$group_name" \
                "${GROUP_RC[$group_name]}" "$LOG_DIR/$group_name.log" >> "$KEEPGOING_MAIN"
        fi
        if [ "${GROUP_RC[$group_name]:-}" = 3 ]; then
            grep -F 'DEFERRED envelope' -- "$LOG_DIR/$group_name.log" 2>/dev/null |
                sed "s/^/[$group_name] /" >> "$KEEPGOING_MAIN" || true
        fi
    done
fi

if [ "$INTERRUPTED" = 1 ]; then
    exit 143
fi
exit "$overall"
