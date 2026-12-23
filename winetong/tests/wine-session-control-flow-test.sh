#!/usr/bin/env bash
# Control-flow fixture for winetong/guest/wine-session. Runs the session
# script with stub wine/xwininfo/grep/mountpoint in a private mount+user
# namespace and asserts the post-READY control flow across the
# explorer-anchor shapes and a product boot with a stale probe.
#
# Usage (repo root):
#   bash winetong/tests/wine-session-control-flow-test.sh
#   WINE_SESSION=<path> runs the fixture against another revision of the
#   session script (baseline replay for regressions).
#
# Cases:
#   keepalive — boot (HOSTFS=1) with the keep-alive anchor and a diagnostic
#     script from current media: the hook must run while the
#     desktop process is still alive, and the PE32/PE32+ marker wait must be
#     skipped. Regression context: the wait used to be gated on the explorer
#     argument count, so keep-alive boots reached the hook only after the
#     session died (pad defect 2026-11-24: WINETONG_EXEC_PROBE_START in the
#     hilog only in the same second as the teardown lines, zero probe
#     markers before it).
#   probe — diagnostic probe boot (probe-enabled=1, cmdline probe flag): the
#     marker wait still applies to this anchor; the hook observes both
#     markers present.
#   noanchor — boot without a keep-alive payload: the hook runs
#     directly.
#   product — normal boot with an old probe left on the guest disk. The
#     desktop starts without executing any diagnostics.
#
# Cross-process ordering uses timestamps, not log line order: the session,
# its backgrounded desktop process and the probe hook each buffer their own
# stdout into the same file, so line order is not an event order. The hook
# and the stub anchor write monotonic timestamps to separate files, and the
# fixture compares them numerically.
#
# Isolation: the namespace hides the host's /home, /run, /tmp and
# /usr/local/libexec behind tmpfs, so the session's hardcoded paths
# (/home/winetong, /run/winetong, /usr/local/libexec/...) resolve inside the
# fixture only. Fixture logs live under /var/tmp, which the namespace does
# not shadow. Requires unprivileged user namespaces (unshare -Urmm); a root
# invocation skips the user mapping.
set -u -o pipefail

line_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)
root_dir=$line_dir/../..
session=${WINE_SESSION:-$root_dir/winetong/guest/wine-session}
work_dir=$(mktemp -d /var/tmp/winetong-session-fixture.XXXXXX)
stub_dir=$work_dir/stub-bin
mkdir -p "$stub_dir"
cleanup() { rm -rf -- "$work_dir"; }
trap cleanup EXIT INT TERM

fail() {
    printf 'FAIL %s\n' "$*" >&2
    exit 1
}

test -f "$session" || fail "session script not found: $session"
# The namespace shadows /home (the session's own hardcoded prefix parent), so
# the script under test is served from the unshadowed /var/tmp work dir.
cp -- "$session" "$work_dir/session.sh"
chmod +x "$work_dir/session.sh"
session=$work_dir/session.sh
REAL_GREP=$(command -v grep)
[ -x "$REAL_GREP" ] || fail "no real grep on PATH"
REAL_GREP=$(readlink -f -- "$REAL_GREP")
REAL_AWK=$(command -v awk)
[ -x "$REAL_AWK" ] || fail "no awk on PATH"
REAL_AWK=$(readlink -f -- "$REAL_AWK")

# Stub wine: records every invocation, serves the session's auxiliary calls,
# and plays the anchor role. The anchor mode decides when the desktop process
# exits relative to the session's post-READY steps; its exit time lands in
# FAKE_EXIT_TS_FILE for the ordering assertions.
cat > "$stub_dir/wine" <<'FAKE'
#!/bin/sh
printf '%s\n' "WINE_CALL $*" >> "${FAKE_WINE_LOG:?}"
case $1 in
    --version) printf '%s\n' 'wine-10.0 (fixture stub)' ;;
    wineboot | reg | cmd) ;;
    explorer)
        case ${FAKE_ANCHOR_MODE:-} in
            keepalive)
                [ "${UML_XIM_EDITOR_PORT:-}" = 5203 ] &&
                    [ "${XMODIFIERS:-}" = @im=uml-host ] || exit 98
                sleep 3 ;;
            none)
                # An argumentless explorer keeps the desktop alive; exit
                # quickly but only after the session's post-READY steps.
                sleep 2 ;;
            probe)
                sleep 1
                : > "$WINEPREFIX/drive_c/ProgramData/WineTong/winetong-probe-pe32plus.ok"
                : > "$WINEPREFIX/drive_c/ProgramData/WineTong/winetong-probe-pe32.ok"
                sleep 1 ;;
        esac
        date +%s.%N > "${FAKE_EXIT_TS_FILE:?}"
        printf '%s\n' "FAKE_WINE_EXIT $1" ;;
    *)
        printf '%s\n' "FAKE_WINE_UNEXPECTED $*" >> "${FAKE_WINE_LOG:?}"
        exit 97 ;;
esac
FAKE

# Stub xwininfo: fixed geometry for the size probe, and a tree that contains
# the READY marker so the wait loop exits on its first iteration.
cat > "$stub_dir/xwininfo" <<'FAKE'
#!/bin/sh
printf '%s\n' 'Width: 1280'
printf '%s\n' 'Height: 720'
if [ "${2:-}" = -tree ]; then
    printf '%s\n' 'xwininfo: Window id: 0x1 (the root window)'
    printf '%s\n' '     0x2 "shell - Wine Desktop": ()  1280x720+0+0'
fi
FAKE

# Stub grep: answers only the guest-cmdline probe query (the namespace has no
# winetong_hostfs_probe kernel cmdline); everything else goes to the real
# grep, including the stdin-read window-title match.
cat > "$stub_dir/grep" <<FAKE
#!/bin/sh
for arg in "\$@"; do
    if [ "\$arg" = 'winetong_hostfs_probe=1' ]; then
        [ "\${FAKE_CMDLINE_PROBE:-0}" = 1 ]
        exit \$?
    fi
done
exec $REAL_GREP "\$@"
FAKE

# Run the real DPI parser with a fixture command line for each boot.
cat > "$stub_dir/awk" <<FAKE
#!/bin/sh
if [ "\${2:-}" = /proc/cmdline ]; then
    printf '%s\n' "\${FAKE_KERNEL_CMDLINE:-}" | "$REAL_AWK" "\$1"
else
    exec "$REAL_AWK" "\$@"
fi
FAKE

# No Z: mount inside the fixture, whatever the host mounts.
printf '#!/bin/sh\nexit 1\n' > "$stub_dir/mountpoint"
chmod +x "$stub_dir/wine" "$stub_dir/xwininfo" "$stub_dir/grep" "$stub_dir/awk" "$stub_dir/mountpoint"

# Runs INSIDE the namespace (invoked via unshare; see export -f below).
run_case_ns() {
    name=$1
    set -u
    mkdir -p /usr/local/libexec
    mount -t tmpfs none /home
    mount -t tmpfs none /run
    mount -t tmpfs none /tmp
    mount -t tmpfs none /usr/local/libexec
    libexec=/usr/local/libexec
    mkdir -p /home/winetong/.wine /run/winetong
    # The session resumes from this marker instead of running wineboot.
    : > /home/winetong/.wine/.winetong-init-complete
    mkdir -p "$libexec/winetong-probe" "$libexec/winetong-exec-probe"
    # The hook script below embeds these paths at generation time, so they
    # must exist before it is written.
    export FAKE_WINE_LOG="$WORK_DIR/$name.wine.log"
    export FAKE_EXIT_TS_FILE="$WORK_DIR/$name.exit-ts"
    export PROBE_HOOK_TS_FILE="$WORK_DIR/$name.hook-ts"
    export PROBE_HOOK_MARKERS_FILE="$WORK_DIR/$name.hook-markers"
    export FAKE_KERNEL_CMDLINE=''
    printf '%s\n' '#!/bin/sh' 'echo WINETONG_LEGACY_PROBE_RAN' > "$libexec/winetong-exec-probe/run.sh"
    chmod +x "$libexec/winetong-exec-probe/run.sh"
    # The current diagnostic hook records its time and the PE32 markers.
    if [ "$name" != product ]; then
        cat > /run/winetong-diagnostics.sh <<HOOK
#!/bin/sh
printf '%s\n' 'WINETONG_EXEC_PROBE_START'
date +%s.%N > "$PROBE_HOOK_TS_FILE"
if [ -f /home/winetong/.wine/drive_c/ProgramData/WineTong/winetong-probe-pe32plus.ok ] &&
   [ -f /home/winetong/.wine/drive_c/ProgramData/WineTong/winetong-probe-pe32.ok ]; then
    printf '%s\n' markers-present > "$PROBE_HOOK_MARKERS_FILE"
else
    printf '%s\n' markers-missing > "$PROBE_HOOK_MARKERS_FILE"
fi
HOOK
        chmod +x /run/winetong-diagnostics.sh
    fi
    case $name in
        keepalive | product)
            printf '0\n' > "$libexec/winetong-probe/enabled"
            mkdir -p "$libexec/winetong"
            printf 'stub\n' > "$libexec/winetong/keep-alive.exe"
            printf 'export XMODIFIERS=@im=uml-host\n' > "$libexec/uml-x11-ime-start"
            export WINETONG_HOSTFS=1
            export FAKE_ANCHOR_MODE=keepalive ;;
        probe)
            printf '1\n' > "$libexec/winetong-probe/enabled"
            touch "$libexec/winetong-probe/desktop-probe-x86_64.exe" \
                "$libexec/winetong-probe/desktop-probe-i686.exe"
            export FAKE_ANCHOR_MODE=probe
            export FAKE_KERNEL_CMDLINE='console=hvc0 winetong_dpi=384'
            export FAKE_CMDLINE_PROBE=1 ;;
        noanchor)
            printf '0\n' > "$libexec/winetong-probe/enabled"
            export WINETONG_HOSTFS=1
            export FAKE_KERNEL_CMDLINE='winetong_dpi=1920 other_winetong_dpi=96'
            export FAKE_ANCHOR_MODE=none ;;
        *)
            printf 'unknown case: %s\n' "$name" >&2
            exit 2 ;;
    esac
    export DISPLAY=:99
    PATH="$STUB_DIR:$PATH"
    export PATH
    timeout 60 /bin/sh "$SESSION" > "$WORK_DIR/$name.log" 2>&1
    printf '%s\n' "$?" > "$WORK_DIR/$name.rc"
}
export -f run_case_ns
export WORK_DIR=$work_dir STUB_DIR=$stub_dir SESSION=$session

run_case() {
    local name=$1
    local ns_flags=--mount
    [ "$(id -u)" != 0 ] && ns_flags="--user --map-root-user --mount"
    # shellcheck disable=SC2086
    unshare $ns_flags /bin/bash -c "run_case_ns $name"
}

# The hook must run before the desktop process exits (numeric compare of the
# two monotonic timestamps).
assert_hook_before_exit() {
    local name=$1 hook_ts exit_ts
    hook_ts=$(cat "$work_dir/$name.hook-ts" 2>/dev/null)
    exit_ts=$(cat "$work_dir/$name.exit-ts" 2>/dev/null)
    [ -n "$hook_ts" ] || fail "$name: probe hook never ran"
    [ -n "$exit_ts" ] || fail "$name: anchor exit timestamp missing"
    awk -v a="$hook_ts" -v b="$exit_ts" 'BEGIN { exit (a < b) ? 0 : 1 }' ||
        fail "$name: hook ran at $hook_ts, not before the anchor exit at $exit_ts"
}

assert_absent() {
    local log=$1 needle=$2
    if grep -Fq "$needle" "$log" 2>/dev/null; then
        fail "$log: '$needle' must not appear"
    fi
}

assert_dpi() {
    local name=$1 dpi=$2
    grep -Fxq "WINETONG_UI_DPI=$dpi" "$work_dir/$name.log" || fail "$name: expected $dpi DPI"
    awk -v dpi="$dpi" '
        $0 ~ (" /v LogPixels /t REG_DWORD /d " dpi " /f$") { configured = 1 }
        /^WINE_CALL explorer / { exit (configured ? 0 : 1) }
    ' "$work_dir/$name.wine.log" || fail "$name: DPI must be set before Explorer"
}

echo '== case keepalive: probe hook reachable while the session lives =='
run_case keepalive
log=$work_dir/keepalive.log
rc=$(cat "$work_dir/keepalive.rc")
[ "$rc" = 0 ] || { cat "$log" >&2; fail "keepalive: session rc=$rc, expected 0"; }
grep -Fq 'WINETONG_READY' "$log" || fail "keepalive: no WINETONG_READY"
assert_dpi keepalive 192
assert_absent "$log" 'WINETONG_PE32PLUS_PE32_IO_OK'
assert_hook_before_exit keepalive
grep -Fq markers-missing "$work_dir/keepalive.hook-markers" ||
    fail "keepalive: hook saw PE32 markers that are never written on this boot"
grep -Fq 'WINE_CALL explorer /desktop=shell,1280x720,x11 C:\ProgramData\WineTong\keep-alive.exe' \
    "$work_dir/keepalive.wine.log" || {
    cat "$work_dir/keepalive.wine.log" >&2
    fail 'keepalive: explorer was not anchored on the keep-alive program'
}
echo 'pass: hook ran on a live keep-alive session, marker wait skipped'

echo '== case probe: marker wait still applies to the diagnostic anchor =='
run_case probe
log=$work_dir/probe.log
rc=$(cat "$work_dir/probe.rc")
[ "$rc" = 0 ] || { cat "$log" >&2; fail "probe: session rc=$rc, expected 0"; }
grep -Fq 'WINETONG_READY' "$log" || fail "probe: no WINETONG_READY"
assert_dpi probe 384
grep -Fq 'WINETONG_PE32PLUS_PE32_IO_OK' "$log" || fail "probe: no marker confirmation"
assert_hook_before_exit probe
grep -Fq markers-present "$work_dir/probe.hook-markers" ||
    fail "probe: hook ran before both PE32 markers existed"
grep -Fq 'WINE_CALL explorer /desktop=shell,1280x720,x11 C:\ProgramData\WineTong\probe\desktop-probe-x86_64.exe --verify' \
    "$work_dir/probe.wine.log" || {
    cat "$work_dir/probe.wine.log" >&2
    fail 'probe: explorer was not anchored on the probe target'
}
echo 'pass: markers waited for, then hook, on a probe boot'

echo '== case noanchor: hook runs without any anchor argument =='
run_case noanchor
log=$work_dir/noanchor.log
rc=$(cat "$work_dir/noanchor.rc")
[ "$rc" = 0 ] || { cat "$log" >&2; fail "noanchor: session rc=$rc, expected 0"; }
grep -Fq 'WINETONG_READY' "$log" || fail "noanchor: no WINETONG_READY"
assert_dpi noanchor 192
assert_hook_before_exit noanchor
grep -Fxq 'WINE_CALL explorer /desktop=shell,1280x720,x11' \
    "$work_dir/noanchor.wine.log" || {
    cat "$work_dir/noanchor.wine.log" >&2
    fail 'noanchor: explorer carried unexpected arguments'
}
echo 'pass: hook ran on an argumentless boot'

echo '== case product: stale probe on the guest disk =='
run_case product
log=$work_dir/product.log
rc=$(cat "$work_dir/product.rc")
[ "$rc" = 0 ] || { cat "$log" >&2; fail "product: session rc=$rc, expected 0"; }
grep -Fq 'WINETONG_READY' "$log" || fail 'product: no WINETONG_READY'
assert_dpi product 192
assert_absent "$log" 'WINETONG_LEGACY_PROBE_RAN'
assert_absent "$log" 'WINETONG_EXEC_PROBE_START'
echo 'pass: product started without a diagnostic script'

echo '== all wine-session control-flow cases passed =='
