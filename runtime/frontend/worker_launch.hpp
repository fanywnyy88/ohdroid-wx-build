// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "session/worker_launch.hpp"

// On success the caller owns console and control (if requested). Returns
// a native thread ID or a negative host errno.
int LaunchWorkerThread(const WorkerLaunchRequest &request, int &console, int &control);
