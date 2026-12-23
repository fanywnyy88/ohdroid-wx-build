// SPDX-License-Identifier: GPL-2.0-or-later
#include <AbilityKit/native_child_process.h>
#include <asm/hwcap.h>
#include <hilog/log.h>
#include <stdint.h>
#include <sys/auxv.h>

extern unsigned int (*const uml_probe_entry)(unsigned int);
extern void uml_probe_casp(volatile uint64_t words[2]);

unsigned int uml_probe_helper(unsigned int value)
{
    return value + 7;
}

__attribute__((visibility("default")))
void UmlGadgetPreflightMain(NativeChildProcess_Args args)
{
    (void)args;
    const unsigned long hwcap = getauxval(AT_HWCAP);
    const unsigned long hwcap2 = getauxval(AT_HWCAP2);
    const unsigned int actual = uml_probe_entry(35);
    const int atomics = (hwcap & HWCAP_ATOMICS) != 0;
    _Alignas(16) volatile uint64_t words[2] = {11, 22};
    int casp_ok = 0;
    if (atomics) {
        uml_probe_casp(words);
        casp_ok = words[0] == 33 && words[1] == 44;
    }
    OH_LOG_Print(LOG_APP, LOG_INFO, 0, "UMLPoC",
        "gadget_preflight result=%{public}u hwcap=%{public}lx hwcap2=%{public}lx "
        "lse=%{public}d casp_ok=%{public}d", actual, hwcap, hwcap2, atomics, casp_ok);
}
