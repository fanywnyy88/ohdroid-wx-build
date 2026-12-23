/* SPDX-License-Identifier: GPL-2.0-only */
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <as-layout.h>
#include <kern_util.h>
#include <os.h>

#ifdef UML_OHOS_DEVICE_FIXTURE
#include <AbilityKit/native_child_process.h>
#include <hilog/log.h>
#endif

static _Alignas(UM_THREAD_SIZE) unsigned char kernel_stack[UM_THREAD_SIZE];
static _Alignas(UM_THREAD_SIZE) unsigned char task_stack[UM_THREAD_SIZE];
static jmp_buf kernel_context, task_context;
static void *protected_page;
static volatile sig_atomic_t ticks;
static volatile sig_atomic_t faults;
static int input_fd, stop_fd;
static int input_token, previous_token, events_received, task_ran;
static atomic_int stopping, entering_idle;
static int stop_run;

int uml_ohos_on_carrier(void);
int uml_ohos_join_carrier(void);
void darwin_timer_kernel_checkpoint(void);

extern unsigned long probe_load(const void *address);
extern void probe_resume(void);

asm(".text\n"
    ".p2align 2\n"
    ".global probe_load\n"
    "probe_load: ldr w0, [x0]\n"
    "ret\n"
    ".global probe_resume\n"
    "probe_resume: mov w0, #73\n"
    "ret\n");

void panic(const char *format, ...)
{
	fprintf(stderr, "unexpected panic %s\n", format);
	abort();
}

void os_warn(const char *format, ...)
{
	fprintf(stderr, "unexpected warning %s\n", format);
	abort();
}

int darwin_uml_stop_fd(void)
{
	return stop_fd;
}

int darwin_uml_stop_requested(void)
{
	return atomic_load_explicit(&stopping, memory_order_acquire);
}

void timer_handler(int signal, struct siginfo *info, struct uml_pt_regs *regs)
{
	assert(signal == SIGALRM && !info && regs && !um_get_signals());
	++ticks;
}

void darwin_timer_kernel_checkpoint(void)
{
	struct uml_pt_regs regs = { };

	darwin_timer_poll(&regs);
}

void segv_handler(int signal, struct siginfo *info, struct uml_pt_regs *regs, void *frame)
{
	stack_t stack;
	uintptr_t local = (uintptr_t)&stack;
	uintptr_t base;

	assert(signal == SIGSEGV && info && frame && !um_get_signals());
	assert(regs->faultinfo.cr2 == (unsigned long)protected_page);
	assert(UPT_IP(regs) == (unsigned long)&probe_load);
	assert(sigaltstack(NULL, &stack) == 0 && (stack.ss_flags & SS_ONSTACK));
	base = (uintptr_t)stack.ss_sp;
	assert(local >= base && local - base < stack.ss_size);
	uml_ohos_set_context_pc(frame, (void *)&probe_resume);
	++faults;
}

void relay_signal(int signal, struct siginfo *info, struct uml_pt_regs *regs, void *frame)
{
	(void)signal;
	(void)info;
	(void)regs;
	(void)frame;
	abort();
}

void sigio_handler(int signal, struct siginfo *info, struct uml_pt_regs *regs, void *frame)
{
	uint64_t value;
	int n;

	assert(signal == SIGIO && regs && !info && !frame && !um_get_signals());
	n = os_waiting_for_events_epoll();
	assert(n == 1 && os_epoll_get_data_pointer(0) == &input_token);
	assert(os_epoll_triggered(0, os_event_mask(IRQ_READ)));
	assert(read(input_fd, &value, sizeof(value)) == sizeof(value) && value == 1);
	assert(os_waiting_for_events_epoll() == 0);
	++events_received;
}

static void wait_tick(int expected)
{
	long long until = os_nsecs() + UM_NSEC_PER_SEC;

	while (ticks < expected && os_nsecs() < until)
		;
	assert(ticks == expected);
}

static void second_task(void)
{
	uintptr_t local = (uintptr_t)&local;

	assert(local >= (uintptr_t)task_stack && local - (uintptr_t)task_stack < sizeof(task_stack));
	assert(uml_ohos_on_carrier());
	task_ran = 1;
	switch_threads_dead(&task_context, &kernel_context, 1);
	abort();
}

void uml_finishsetup(void)
{
	struct uml_pt_regs regs = { };
	uintptr_t local = (uintptr_t)&regs;
	uint64_t one = 1;
	const struct timespec pause = { .tv_nsec = 50000000 };

	assert(local >= (uintptr_t)kernel_stack && local - (uintptr_t)kernel_stack < sizeof(kernel_stack));
	assert(uml_ohos_on_carrier() && os_setup_epoll() >= 0);
	timer_set_signal_handler();
	assert(os_timer_create() == 0);
	if (stop_run) {
		darwin_enable_cooperative_timers();
		atomic_store_explicit(&entering_idle, 1, memory_order_release);
		os_idle_sleep();
		abort();
	}

	unblock_signals();
	new_thread(task_stack, &task_context, second_task);
	switch_threads(&kernel_context, &task_context);
	assert(task_ran && um_get_signals());
	assert(probe_load(protected_page) == 73 && faults == 1);

	assert(os_timer_one_shot(0, 5000000) == 0);
	wait_tick(1);
	block_signals();
	assert(os_timer_one_shot(0, 5000000) == 0);
	assert(nanosleep(&pause, NULL) == 0 && ticks == 1);
	unblock_signals();
	wait_tick(2);

	block_signals();
	assert(os_timer_one_shot(0, 5000000) == 0);
	darwin_enable_cooperative_timers();
	assert(darwin_timers_cooperative());
	unblock_signals();
	assert(os_add_epoll_fd(os_event_mask(IRQ_READ), input_fd, &previous_token) == 0);
	assert(os_add_epoll_fd(os_event_mask(IRQ_READ), input_fd, &input_token) == 0);
	assert(write(input_fd, &one, sizeof(one)) == sizeof(one));
	assert(nanosleep(&pause, NULL) == 0);
	assert(ticks == 2 && events_received == 0);
	darwin_timer_poll(&regs);
	assert(ticks == 3 && events_received == 1);

	block_signals();
	assert(os_timer_set_interval(0, 5000000) == 0);
	os_idle_sleep();
	assert(ticks == 4);
	os_timer_disable(0);
	assert(os_del_epoll_fd(input_fd) == 0);
	halt_skas();
	abort();
}

static volatile sig_atomic_t host_alarm_delivered;

static void host_alarm(int signal)
{
	(void)signal;
	host_alarm_delivered = 1;
}

static void *request_stop(void *unused)
{
	const struct timespec pause = { .tv_nsec = 1000000 };
	uint64_t one = 1;

	(void)unused;
	while (!atomic_load_explicit(&entering_idle, memory_order_acquire))
		nanosleep(&pause, NULL);
	assert(raise(SIGALRM) == 0 && host_alarm_delivered);
	atomic_store_explicit(&stopping, 1, memory_order_release);
	assert(write(stop_fd, &one, sizeof(one)) == sizeof(one));
	return NULL;
}

static void check_carrier(int test_stop)
{
	struct sigaction before, after;
	struct sigaction host = { .sa_handler = host_alarm };
	pthread_t supervisor;
	long page = sysconf(_SC_PAGESIZE);

	assert(sigaction(SIGALRM, NULL, &before) == 0);
	assert(page > 0);
	protected_page = mmap(NULL, page, PROT_NONE, MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);
	assert(protected_page != MAP_FAILED);
	input_fd = os_eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
	stop_fd = os_eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
	assert(input_fd >= 0 && stop_fd >= 0);

	stop_run = test_stop;
	if (test_stop) {
		assert(sigemptyset(&host.sa_mask) == 0);
		assert(sigaction(SIGALRM, &host, NULL) == 0);
		assert(pthread_create(&supervisor, NULL, request_stop, NULL) == 0);
	}
	assert(start_idle_thread(kernel_stack, &kernel_context) == (test_stop ? 2 : 0));
	if (test_stop)
		assert(pthread_join(supervisor, NULL) == 0);
	assert(uml_ohos_join_carrier() == 0 && !uml_ohos_on_carrier());
	assert(sigaction(SIGALRM, NULL, &after) == 0);
	assert(after.sa_handler == (test_stop ? host_alarm : before.sa_handler));
	assert(sigaction(SIGALRM, &before, NULL) == 0);
	os_close_epoll_fd();
	os_close_file(input_fd);
	os_close_file(stop_fd);
	assert(munmap(protected_page, page) == 0);
}

#ifdef UML_OHOS_DEVICE_FIXTURE
__attribute__((visibility("default"))) void UmlPocCarrierMain(NativeChildProcess_Args args)
{
	int test_stop = args.entryParams && strcmp(args.entryParams, "stop") == 0;

	OH_LOG_Print(LOG_APP, LOG_INFO, 0, "UMLPoC", "carrier_check started");
	check_carrier(test_stop);
	OH_LOG_Print(LOG_APP, LOG_INFO, 0, "UMLPoC", "carrier_check passed=1");
}
#else
int main(int argc, char **argv)
{
	if (argc > 2 || (argc == 2 && strcmp(argv[1], "stop") != 0)) {
		fprintf(stderr, "usage: %s [stop]\n", argv[0]);
		return 2;
	}
	check_carrier(argc == 2);
	puts(argc == 2 ? "Verified OHOS UML AArch64 carrier stop wake and signal restoration" :
			 "Verified OHOS UML AArch64 carrier, fault recovery, timer transition and IRQ wake");
	return 0;
}
#endif
