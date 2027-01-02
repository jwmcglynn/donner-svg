#!/usr/bin/env bash
#
# Trigger script for continuous fuzzing of Donner.
#
# Designed to be called by entrypoint.sh or by a scheduler. Checks if the
# checkout has another commit than the last run and enforces a minimum
# interval between runs (default: 2 hours).
#
# Fuzzes the commit that is checked out. The caller updates the checkout: this
# script never changes it, because other work may use it.
#
# Usage:
#   ./trigger_fuzz.sh                  # Normal operation
#   ./trigger_fuzz.sh --force          # Skip rate limit and commit checks
#   ./trigger_fuzz.sh --dry-run        # Check eligibility without running
#   FUZZ_MIN_INTERVAL=3600 ./trigger_fuzz.sh  # Override interval (1 hour)
#
# Environment variables:
#   FUZZ_MIN_INTERVAL   Minimum seconds between runs (default: 7200 = 2 hours)
#   FUZZ_REPO_DIR       Checkout to fuzz, without local changes
#                       (default: script's repo root)
#   FUZZ_STATE_DIR      State directory (default: ~/.donner-fuzz)
#   FUZZ_CONFIGURATIONS Build configurations to fuzz, one after the other:
#                       "default" (default), "text-full", "geode"
#   FUZZ_WORKERS        Number of parallel fuzzers (default: 8)
#   FUZZ_FUZZER_TIME    Max time per fuzzer in seconds (default: 900 = 15 min)
#   FUZZ_PLATEAU        Plateau timeout in seconds (default: 120 = 2 min)
#   FUZZ_MAX_TOTAL      Max total run time of each configuration in seconds
#                       (default: 3600 = 1 hour)
#   FUZZ_SANDBOX        Set to "1" to run fuzzers in a sandbox (needs bwrap).
#                       Crashes are filed on GitHub only with the sandbox.
#   FUZZ_LOG_DIR        Log directory (default: $FUZZ_STATE_DIR/trigger-logs)
#   FUZZ_QUIET_MODE     When host contention is detected: "reduce" (default),
#                       "skip" (don't fuzz at all), or "ignore" (full speed)
#   FUZZ_QUIET_WORKERS  Worker count when in quiet mode (default: 2)
#   FUZZ_QUIET_MAX_TOTAL  Max total time in quiet mode (default: 1800 = 30 min)
#   FUZZ_LOAD_THRESHOLD 1-min load average threshold (default: 0 = disabled)
#   FUZZ_STEAL_THRESHOLD  CPU steal time % above which quiet mode activates
#                       (default: 10). Steal time indicates the hypervisor is
#                       giving CPU to other VMs/host processes - the best
#                       signal that other users are active on the host.

set -euo pipefail

# ---------------------------------------------------------------------------
# Configuration
# ---------------------------------------------------------------------------

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
FUZZ_REPO_DIR="${FUZZ_REPO_DIR:-$(cd "$SCRIPT_DIR/../.." && pwd)}"
FUZZ_STATE_DIR="${FUZZ_STATE_DIR:-$HOME/.donner-fuzz}"
FUZZ_MIN_INTERVAL="${FUZZ_MIN_INTERVAL:-7200}"
FUZZ_CONFIGURATIONS="${FUZZ_CONFIGURATIONS:-default}"
FUZZ_WORKERS="${FUZZ_WORKERS:-8}"
FUZZ_FUZZER_TIME="${FUZZ_FUZZER_TIME:-900}"
FUZZ_PLATEAU="${FUZZ_PLATEAU:-120}"
FUZZ_MAX_TOTAL="${FUZZ_MAX_TOTAL:-3600}"
FUZZ_LOG_DIR="${FUZZ_LOG_DIR:-$FUZZ_STATE_DIR/trigger-logs}"
FUZZ_QUIET_MODE="${FUZZ_QUIET_MODE:-reduce}"
FUZZ_QUIET_WORKERS="${FUZZ_QUIET_WORKERS:-2}"
FUZZ_QUIET_MAX_TOTAL="${FUZZ_QUIET_MAX_TOTAL:-1800}"
FUZZ_LOAD_THRESHOLD="${FUZZ_LOAD_THRESHOLD:-0}"
FUZZ_STEAL_THRESHOLD="${FUZZ_STEAL_THRESHOLD:-10}"

export FUZZ_REPO_DIR FUZZ_STATE_DIR

TIMESTAMP_FILE="$FUZZ_STATE_DIR/last_run_timestamp"
COMMIT_FILE="$FUZZ_STATE_DIR/last_run_commit"
LOCK_FILE="$FUZZ_STATE_DIR/trigger.lock"

FORCE=0
DRY_RUN=0

for arg in "$@"; do
    case "$arg" in
        --force) FORCE=1 ;;
        --dry-run) DRY_RUN=1 ;;
        --help|-h)
            # The comment at the top of this file.
            sed -n '1d; /^#/!q; s/^# \{0,1\}//p' "$0"
            exit 0
            ;;
    esac
done

# ---------------------------------------------------------------------------
# Helpers
# ---------------------------------------------------------------------------

log() {
    echo "[$(date '+%Y-%m-%d %H:%M:%S')] $*"
}

die() {
    log "ERROR: $*" >&2
    exit 1
}

# ---------------------------------------------------------------------------
# Lock (prevent concurrent runs)
# ---------------------------------------------------------------------------

acquire_lock() {
    mkdir -p "$FUZZ_STATE_DIR"
    # The kernel releases the lock when this process ends, however it ends.
    exec 9>>"$LOCK_FILE"
    # The dashboard takes the lock for a moment to see if a trigger runs, so this waits a little.
    if ! flock --timeout 0.2 9; then
        log "Another trigger is running. Exiting."
        exit 0
    fi
}

# ---------------------------------------------------------------------------
# Eligibility checks
# ---------------------------------------------------------------------------

check_rate_limit() {
    if [ "$FORCE" -eq 1 ]; then
        log "Rate limit bypassed (--force)"
        return 0
    fi

    local now last_run elapsed
    now=$(date +%s)
    last_run=$(cat "$TIMESTAMP_FILE" 2>/dev/null || echo 0)
    elapsed=$((now - last_run))

    if [ "$elapsed" -lt "$FUZZ_MIN_INTERVAL" ]; then
        local remaining=$((FUZZ_MIN_INTERVAL - elapsed))
        log "Rate limited: ${elapsed}s since last run, need ${FUZZ_MIN_INTERVAL}s (${remaining}s remaining)"
        return 1
    fi

    log "Rate limit OK: ${elapsed}s since last run (minimum: ${FUZZ_MIN_INTERVAL}s)"
    return 0
}

read_checkout() {
    # Sets CURRENT_HEAD. A crash is only useful with the commit that it belongs to.
    CURRENT_HEAD=$(git -C "$FUZZ_REPO_DIR" rev-parse HEAD) || die "No checkout at $FUZZ_REPO_DIR"
    local changes
    changes=$(git -C "$FUZZ_REPO_DIR" status --porcelain) || die "Cannot read $FUZZ_REPO_DIR"
    if [ -n "$changes" ]; then
        die "The checkout has local changes, so its commit does not name what would be fuzzed"
    fi
}

check_new_commits() {
    if [ "$FORCE" -eq 1 ]; then
        log "Commit check bypassed (--force)"
        return 0
    fi

    local last_commit
    last_commit=$(cat "$COMMIT_FILE" 2>/dev/null || echo "")

    if [ "$CURRENT_HEAD" = "$last_commit" ]; then
        log "No new commits (HEAD: ${CURRENT_HEAD:0:12})"
        return 1
    fi

    if [ -z "$last_commit" ]; then
        log "First run - no previous commit recorded"
    else
        local count
        count=$(git -C "$FUZZ_REPO_DIR" rev-list --count "$last_commit".."$CURRENT_HEAD" 2>/dev/null || echo "?")
        log "New commits: ${count} since ${last_commit:0:12} (HEAD: ${CURRENT_HEAD:0:12})"
    fi
    return 0
}

# ---------------------------------------------------------------------------
# Quiet hours (shared VM detection)
# ---------------------------------------------------------------------------

get_other_users() {
    # List unique logged-in users excluding the current user.
    # Returns one username per line, or empty if no other users.
    who | awk '{print $1}' | sort -u | grep -v "^$(whoami)$" || true
}

get_load_average() {
    # Get the 1-minute load average as an integer (rounded up).
    awk '{printf "%d\n", $1 + 0.5}' /proc/loadavg 2>/dev/null || echo 0
}

get_cpu_steal_pct() {
    # Measure CPU steal time percentage over a 1-second sample.
    # Steal time is the % of CPU cycles taken by the hypervisor for other
    # VMs or host processes. High steal = the physical host is busy.
    # Returns an integer percentage (0-100).
    #
    # /proc/stat cpu line format:
    #   cpu user nice system idle iowait irq softirq steal guest guest_nice
    local line1 line2
    line1=$(head -1 /proc/stat 2>/dev/null) || { echo 0; return; }
    sleep 1
    line2=$(head -1 /proc/stat 2>/dev/null) || { echo 0; return; }

    # Parse the two samples and compute steal delta / total delta. The times of
    # guests stand after the steal time and are already part of user and nice.
    echo "$line1
$line2" | awk '
    NR==1 {
        for (i=2; i<=9; i++) total1 += $i
        steal1 = $9  # steal is the 8th value after "cpu", field 9
    }
    NR==2 {
        for (i=2; i<=9; i++) total2 += $i
        steal2 = $9
        dt = total2 - total1
        ds = steal2 - steal1
        if (dt > 0) printf "%d\n", (ds * 100) / dt
        else print 0
    }'
}

check_quiet_hours() {
    # Checks if the host is under contention (CPU steal, other users, load).
    # Sets QUIET=1 if quiet mode should be activated.
    # Returns 0 if fuzzing should proceed (possibly with reduced resources),
    # returns 1 if fuzzing should be skipped entirely.
    QUIET=0

    if [ "$FUZZ_QUIET_MODE" = "ignore" ]; then
        log "Quiet hours: disabled (FUZZ_QUIET_MODE=ignore)"
        return 0
    fi

    # 1. CPU steal time - best signal for host contention in a VM.
    #    When the hypervisor gives CPU to other VMs, steal time rises.
    #    Set to -1 to disable this check entirely.
    if [ "$FUZZ_STEAL_THRESHOLD" -ge 0 ]; then
        local steal
        steal=$(get_cpu_steal_pct)
        if [ "$steal" -ge "$FUZZ_STEAL_THRESHOLD" ]; then
            log "Quiet hours: CPU steal time (${steal}%) >= threshold (${FUZZ_STEAL_THRESHOLD}%)"
            QUIET=1
        else
            log "Quiet hours: CPU steal time ${steal}% (threshold: ${FUZZ_STEAL_THRESHOLD}%)"
        fi
    fi

    # 2. Check for other logged-in users (useful if users SSH into the VM).
    if [ "$QUIET" -eq 0 ]; then
        local other_users
        other_users=$(get_other_users)
        if [ -n "$other_users" ]; then
            local user_list
            user_list=$(echo "$other_users" | tr '\n' ', ' | sed 's/,$//')
            log "Quiet hours: other users detected: $user_list"
            QUIET=1
        fi
    fi

    # 3. Check system load if threshold is set.
    if [ "$FUZZ_LOAD_THRESHOLD" -gt 0 ] && [ "$QUIET" -eq 0 ]; then
        local load
        load=$(get_load_average)
        if [ "$load" -ge "$FUZZ_LOAD_THRESHOLD" ]; then
            log "Quiet hours: load average ($load) >= threshold ($FUZZ_LOAD_THRESHOLD)"
            QUIET=1
        fi
    fi

    if [ "$QUIET" -eq 0 ]; then
        log "Quiet hours: host is idle, running at full capacity"
        return 0
    fi

    # Quiet mode is active - decide what to do
    case "$FUZZ_QUIET_MODE" in
        skip)
            log "Quiet hours: skipping fuzzing (FUZZ_QUIET_MODE=skip)"
            return 1
            ;;
        reduce)
            log "Quiet hours: reducing to $FUZZ_QUIET_WORKERS workers, ${FUZZ_QUIET_MAX_TOTAL}s max"
            FUZZ_WORKERS="$FUZZ_QUIET_WORKERS"
            FUZZ_MAX_TOTAL="$FUZZ_QUIET_MAX_TOTAL"
            return 0
            ;;
        *)
            log "WARNING: unknown FUZZ_QUIET_MODE=$FUZZ_QUIET_MODE, treating as 'reduce'"
            FUZZ_WORKERS="$FUZZ_QUIET_WORKERS"
            FUZZ_MAX_TOTAL="$FUZZ_QUIET_MAX_TOTAL"
            return 0
            ;;
    esac
}

# ---------------------------------------------------------------------------
# Run fuzzing
# ---------------------------------------------------------------------------

run_fuzzing() {
    # Written first, so that a run that fails at once is not repeated at once.
    date +%s > "$TIMESTAMP_FILE"

    # Set up logging
    mkdir -p "$FUZZ_LOG_DIR"
    local log_file="$FUZZ_LOG_DIR/$(date '+%Y%m%d-%H%M%S').log"

    log "Starting fuzzing run..."
    log "  Commit: ${CURRENT_HEAD:0:12}"
    log "  Workers: $FUZZ_WORKERS"
    log "  Fuzzer time: ${FUZZ_FUZZER_TIME}s"
    log "  Plateau timeout: ${FUZZ_PLATEAU}s"
    log "  Max total time: ${FUZZ_MAX_TOTAL}s"
    log "  Log file: $log_file"

    # A failed run can have found crashes too, so all steps always run. Each crash is reported while
    # its configuration is still built, and all reports share the limit of issues.
    local configuration run_dir fuzz_exit=0 report_exit=0
    local batch="$(date '+%Y%m%d-%H%M%S')-$$"
    for configuration in $FUZZ_CONFIGURATIONS; do
        run_dir="$FUZZ_STATE_DIR/runs/$(date '+%Y%m%d-%H%M%S')-$configuration"
        python3 "$SCRIPT_DIR/run_continuous_fuzz.py" \
            --configuration="$configuration" \
            --workers="$FUZZ_WORKERS" \
            --fuzzer-time="$FUZZ_FUZZER_TIME" \
            --plateau-timeout="$FUZZ_PLATEAU" \
            --max-total-time="$FUZZ_MAX_TOTAL" \
            --output-dir="$run_dir" \
            --minimize \
            9>&- 2>&1 | tee -a "$log_file" || fuzz_exit=${PIPESTATUS[0]}

        log "Processing crashes..."
        python3 "$SCRIPT_DIR/crash_reporter.py" report \
            --run-dir="$run_dir" \
            --batch="$batch" \
            9>&- 2>&1 | tee -a "$log_file" || report_exit=${PIPESTATUS[0]}
    done

    log "Run complete (fuzzing: $fuzz_exit, crash report: $report_exit)"
    log "  Log: $log_file"
    if [ "$fuzz_exit" -ne 0 ] || [ "$report_exit" -ne 0 ]; then
        return 1
    fi

    # The next run skips this commit.
    echo "$CURRENT_HEAD" > "$COMMIT_FILE"
}

# ---------------------------------------------------------------------------
# Main
# ---------------------------------------------------------------------------

main() {
    log "Donner continuous fuzzing trigger"
    log "  Repo: $FUZZ_REPO_DIR"
    log "  State: $FUZZ_STATE_DIR"

    acquire_lock
    read_checkout

    # Check eligibility
    local eligible=1

    if ! check_new_commits; then
        eligible=0
    fi

    if ! check_rate_limit; then
        eligible=0
    fi

    if [ "$eligible" -eq 0 ]; then
        log "Not eligible for fuzzing. Exiting."
        exit 0
    fi

    # Check if VM is shared - may reduce workers or skip entirely
    if ! check_quiet_hours; then
        exit 0
    fi

    if [ "$DRY_RUN" -eq 1 ]; then
        if [ "$QUIET" -eq 1 ]; then
            log "Dry run: would start fuzzing in quiet mode ($FUZZ_WORKERS workers). Exiting."
        else
            log "Dry run: would start fuzzing now. Exiting."
        fi
        exit 0
    fi

    run_fuzzing
}

main
