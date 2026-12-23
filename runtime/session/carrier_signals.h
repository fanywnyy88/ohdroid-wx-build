/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

struct sigaction;
enum { UML_OHOS_MAX_CARRIERS = 64 };
int uml_ohos_enter_carrier(unsigned int cpu);
void uml_ohos_leave_carrier(void);
unsigned int uml_ohos_carrier_cpu(void);
int uml_ohos_carrier_signal(int signal, const struct sigaction *action);

#ifdef __cplusplus
}
#endif
