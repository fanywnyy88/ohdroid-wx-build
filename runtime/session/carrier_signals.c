// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "carrier_signals.h"

#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdlib.h>
#include <unistd.h>

typedef void (*SignalHandler)(int, siginfo_t *, void *);

struct HostAction {
    struct sigaction action;
    atomic_bool consumed;
    struct HostAction *older;
};

struct SignalRoute {
    atomic_int carrier;
    _Atomic(SignalHandler) kernel;
    _Atomic(struct HostAction *) host;
};

static struct SignalRoute routes[NSIG];
static atomic_int carriers[UML_OHOS_MAX_CARRIERS];
static _Thread_local unsigned int current_cpu;

_Static_assert(ATOMIC_INT_LOCK_FREE == 2 && ATOMIC_POINTER_LOCK_FREE == 2,
               "signal dispatch needs lock-free atomics");

int uml_ohos_enter_carrier(unsigned int cpu)
{
    if (cpu >= UML_OHOS_MAX_CARRIERS)
        return -EINVAL;
    int expected = 0;
    if (!atomic_compare_exchange_strong(&carriers[cpu], &expected, gettid()))
        return -EBUSY;
    current_cpu = cpu;
    return 0;
}

void uml_ohos_leave_carrier(void)
{
    int tid = gettid();
    atomic_compare_exchange_strong(&carriers[current_cpu], &tid, 0);
    current_cpu = 0;
}

unsigned int uml_ohos_carrier_cpu(void)
{
    return current_cpu;
}

static bool is_carrier(const struct SignalRoute *route, int tid)
{
    if (atomic_load(&route->carrier) == tid)
        return true;
    for (unsigned int cpu = 0; cpu < UML_OHOS_MAX_CARRIERS; ++cpu)
        if (atomic_load(&carriers[cpu]) == tid)
            return true;
    return false;
}

static void dispatch(int signal, siginfo_t *info, void *context)
{
    struct SignalRoute *route = &routes[signal];
    if (is_carrier(route, gettid()) &&
        (signal == SIGALRM ? info->si_code == SI_TIMER : info->si_code > 0)) {
        SignalHandler handler = atomic_load(&route->kernel);
        if (handler) {
            handler(signal, info, context);
            return;
        }
    }

    int saved = errno;
    struct HostAction *host = atomic_load(&route->host);
    struct sigaction action = host->action;
    if ((action.sa_flags & SA_RESETHAND) && atomic_exchange(&host->consumed, true))
        action = (struct sigaction){.sa_handler = SIG_DFL};
    if (action.sa_handler == SIG_DFL) {
        sigaction(signal, &action, NULL);
        raise(signal);
    } else if (action.sa_handler != SIG_IGN) {
        if (!(action.sa_flags & SA_NODEFER)) {
            sigset_t block;
            sigemptyset(&block);
            sigaddset(&block, signal);
            pthread_sigmask(SIG_BLOCK, &block, NULL);
        }
        errno = saved;
        if (action.sa_flags & SA_SIGINFO)
            action.sa_sigaction(signal, info, context);
        else
            action.sa_handler(signal);
        return;
    }
    errno = saved;
}

static bool same_action(const struct sigaction *first, const struct sigaction *second)
{
    if (first->sa_flags != second->sa_flags || first->sa_handler != second->sa_handler)
        return false;
    for (int signal = 1; signal < NSIG; ++signal)
        if (sigismember(&first->sa_mask, signal) != sigismember(&second->sa_mask, signal))
            return false;
    return true;
}

int uml_ohos_carrier_signal(int signal, const struct sigaction *action)
{
    if (signal <= 0 || signal >= NSIG)
        return -EINVAL;
    struct SignalRoute *route = &routes[signal];
    struct sigaction current = {0};
    if (sigaction(signal, NULL, &current) < 0)
        return -errno;

    struct HostAction *host = atomic_load(&route->host);
    bool routed = (current.sa_flags & SA_SIGINFO) && current.sa_sigaction == dispatch;
    if (!action) {
        atomic_store(&route->carrier, 0);
        atomic_store(&route->kernel, NULL);
        if (!routed)
            return 0;
        current = host->action;
        if (atomic_load(&host->consumed))
            current = (struct sigaction){.sa_handler = SIG_DFL};
        return sigaction(signal, &current, NULL) < 0 ? -errno : 0;
    }
    if (routed || atomic_load(&route->carrier) || !(action->sa_flags & SA_SIGINFO))
        return -EBUSY;

    // A host thread may already have entered the dispatcher when the carrier
    // restores sigaction. Keep the snapshots immutable for those deliveries.
    if (!host || atomic_load(&host->consumed) || !same_action(&host->action, &current)) {
        struct HostAction *snapshot = malloc(sizeof(*snapshot));
        if (!snapshot)
            return -ENOMEM;
        snapshot->action = current;
        atomic_init(&snapshot->consumed, false);
        snapshot->older = host;
        atomic_store(&route->host, snapshot);
    }
    struct sigaction combined = *action;
    combined.sa_sigaction = dispatch;
    combined.sa_flags |= current.sa_flags & (SA_NODEFER | SA_RESTART);
    for (int other = 1; other < NSIG; ++other)
        if (sigismember(&current.sa_mask, other) == 1)
            sigaddset(&combined.sa_mask, other);
    atomic_store(&route->kernel, action->sa_sigaction);
    atomic_store(&route->carrier, gettid());
    if (sigaction(signal, &combined, NULL) == 0)
        return 0;
    int error = errno;
    atomic_store(&route->carrier, 0);
    atomic_store(&route->kernel, NULL);
    return -error;
}
