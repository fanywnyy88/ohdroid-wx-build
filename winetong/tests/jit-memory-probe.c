// SPDX-License-Identifier: GPL-2.0-or-later
// Exercise executable anonymous memory in the same AArch64 process that writes it.
#include <errno.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#ifdef WINETONG_JIT_HAP
#include <hilog/log.h>
#include <napi/native_api.h>
#define REPORT(mode, stage, error, first, second) \
    OH_LOG_Print(LOG_APP, LOG_INFO, 0, "WineTongJitProbe", \
        "mode=%{public}s stage=%{public}s errno=%{public}d values=%{public}u,%{public}u", \
        mode, stage, error, first, second)
#else
#include <stdio.h>
#define REPORT(mode, stage, error, first, second) \
    printf("mode=%s stage=%s errno=%d values=%u,%u\n", mode, stage, error, first, second)
#endif

#if !defined(__aarch64__)
#error This probe emits AArch64 instructions.
#endif

static void write_return_value(void *memory, unsigned value)
{
    // bti c; mov w0, #value; ret
    const uint32_t code[] = {0xd503245f, 0x52800000u | (value << 5), 0xd65f03c0};
    memcpy(memory, code, sizeof(code));
    __builtin___clear_cache((char *)memory, (char *)memory + sizeof(code));
}

static int check_jit_memory(int initial_protection, const char *mode)
{
    long page = sysconf(_SC_PAGESIZE);
    const int read_write = PROT_READ | PROT_WRITE;
    const int read_exec = PROT_READ | PROT_EXEC;
    const char *stage = "page-size";
    int error = page < 1 ? EINVAL : 0;
    unsigned first = 0, second = 0;

    if (error) {
        REPORT(mode, stage, error, first, second);
        return 0;
    }
    void *memory = mmap(NULL, (size_t)page, initial_protection, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (memory == MAP_FAILED) {
        REPORT(mode, "map", errno, first, second);
        return 0;
    }
    unsigned (*call)(void) = (unsigned (*)(void))memory;

    write_return_value(memory, 37);
    if (mprotect(memory, (size_t)page, read_exec)) {
        stage = "first-rx";
        error = errno;
    } else {
        first = call();
        if (mprotect(memory, (size_t)page, read_write)) {
            stage = "reopen-rw";
            error = errno;
        } else {
            write_return_value(memory, 73);
            if (mprotect(memory, (size_t)page, read_exec)) {
                stage = "second-rx";
                error = errno;
            } else {
                second = call();
                stage = first == 37 && second == 73 ? "pass" : "wrong-result";
            }
        }
    }
    munmap(memory, (size_t)page);
    REPORT(mode, stage, error, first, second);
    return first == 37 && second == 73;
}

static int run_probe(void)
{
    int wx = check_jit_memory(PROT_READ | PROT_WRITE, "rw-rx");
    int acl = check_jit_memory(PROT_READ | PROT_WRITE | PROT_EXEC, "prepare-rwx");
    return wx || acl;
}

#ifdef WINETONG_JIT_HAP
static napi_value run(napi_env env, napi_callback_info info)
{
    (void)info;
    napi_value result;
    napi_get_boolean(env, run_probe(), &result);
    return result;
}

static napi_value init(napi_env env, napi_value exports)
{
    napi_property_descriptor fn = {.utf8name = "run", .method = run, .attributes = napi_default};
    return napi_define_properties(env, exports, 1, &fn) == napi_ok ? exports : NULL;
}

static napi_module module = {.nm_version = 1, .nm_register_func = init, .nm_modname = "jit_probe"};

__attribute__((constructor)) static void register_module(void)
{
    napi_module_register(&module);
}
#else
int main(void)
{
    return run_probe() ? 0 : 1;
}
#endif
