// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "session/worker_launch.hpp"

void ReportWorkerResult(int report_fd, bool verify, int error, const uml_ohos_shell_result &result);
int RunWorkerKernel(uml_ohos_shell_args &session, uml_ohos_shell_result &result);
