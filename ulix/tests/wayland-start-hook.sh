#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
set -eu

printf '\nULIX_GUEST_READY\n'
IFS= read -r desktop_command
[ "$desktop_command" = /usr/local/sbin/ulix-desktop ]
printf '\nULIX_XFCE_STARTING\n'
