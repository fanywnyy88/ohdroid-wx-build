# SPDX-License-Identifier: GPL-2.0-or-later
if [ "$(tty 2>/dev/null)" = /dev/hvc0 ]; then
    printf '%s\n' UML_UBUNTU_SYSTEM_READY
fi
