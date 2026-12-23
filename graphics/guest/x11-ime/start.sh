# SPDX-License-Identifier: GPL-2.0-or-later
# Source from the guest desktop session after DISPLAY and XDG_RUNTIME_DIR exist.
uml_start_xim() {
    [ -n "${XDG_RUNTIME_DIR:-}" ] || return 1
    ime_ready="$XDG_RUNTIME_DIR/uml-x11-ime.ready"
    rm -f -- "$ime_ready"
    if [ -n "${UML_XIM_EDITOR_PORT:-}" ]; then
        /usr/local/libexec/uml-x11-ime --ready-file "$ime_ready" --editor-port "$UML_XIM_EDITOR_PORT" &
    else
        /usr/local/libexec/uml-x11-ime --ready-file "$ime_ready" &
    fi
    ime_pid=$!
    ime_attempts=0
    until [ -e "$ime_ready" ]; do
        kill -0 "$ime_pid" 2>/dev/null || return 1
        ime_attempts=$((ime_attempts + 1))
        if [ "$ime_attempts" -ge 30 ]; then
            kill "$ime_pid" 2>/dev/null || :
            return 1
        fi
        sleep 0.1
    done
    export XMODIFIERS=@im=uml-host
}
uml_start_xim
