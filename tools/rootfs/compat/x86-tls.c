/* SPDX-License-Identifier: GPL-2.0-or-later */

/* This test owns FS. It uses raw Linux syscalls so a libc can never observe
 * the synthetic thread pointer. The ELF must be linked below 4 GiB for int80.
 */
typedef unsigned long word;

enum {
	arch_set_fs = 0x1002,
	arch_get_fs = 0x1003,
	clone_settls = 0x80000,
	sigchld = 17,
};

struct user_desc {
	unsigned int entry;
	unsigned int base;
	unsigned int limit;
	unsigned int flags;
};

static word compat_tls[3];
static word next_compat_tls[3];
static word native_tls[3] = {1, 2, 0x76432};
static unsigned char child_stack[16384] __attribute__((aligned(16)));
static struct user_desc descriptor = { -1U, 0, 0xfff, 1 };

static long syscall4(word number, word a, word b, word c, word d)
{
	register word arg4 asm("r10") = d;
	long result;

	asm volatile("syscall" : "=a"(result)
		: "a"(number), "D"(a), "S"(b), "d"(c), "r"(arg4)
		: "rcx", "r11", "memory");
	return result;
}

static long set_thread_area(word address)
{
	long result;

	asm volatile("int $0x80" : "=a"(result) : "a"(243L), "b"(address)
		: "memory");
	return result;
}

static void load_fs(unsigned short selector)
{
	asm volatile("mov %0, %%fs" :: "r"(selector) : "memory");
}

static unsigned short fs_selector(void)
{
	unsigned short selector;

	asm volatile("mov %%fs, %0" : "=r"(selector));
	return selector;
}

static word fs_tcb_self(void)
{
	word value;

	asm volatile("mov %%fs:0x10, %0" : "=r"(value) :: "memory");
	return value;
}

static int record(const char *name, word value, word expected)
{
	char line[96];
	unsigned int pos = 0;
	const char *prefix = "UML_X86_TLS ";
	const char *verdict = value == expected ? " pass 0x" : " FAIL 0x";

	while (*prefix)
		line[pos++] = *prefix++;
	while (*name)
		line[pos++] = *name++;
	while (*verdict)
		line[pos++] = *verdict++;
	for (int bit = 60; bit >= 0; bit -= 4)
		line[pos++] = "0123456789abcdef"[(value >> bit) & 15];
	line[pos++] = '\n';
	syscall4(1, 1, (word)line, pos, 0);
	return value != expected;
}

static int check_tls(const char *selector, const char *before_area,
	const char *after_area)
{
	int failed = record(selector, fs_selector(), 0);

	failed |= record(before_area, fs_tcb_self(), native_tls[2]);
	descriptor.base = (word)next_compat_tls;
	if (record("set_thread_area", set_thread_area((word)&descriptor), 0))
		return 1;
	failed |= record(after_area, fs_tcb_self(), native_tls[2]);
	return failed;
}

static __attribute__((used, noinline)) int child(void)
{
	return check_tls("clone_fs_selector", "clone_tcb_before_area",
		"clone_tcb_after_area");
}

/* CLONE_SETTLS enters the child with a different stack. Keep the return
 * address on the parent's stack and start the child with a fresh call.
 */
extern long clone_with_tls(word flags, void *stack, word tls);

asm(".text\n"
	"clone_with_tls:\n"
	"mov %rdx, %r8\n"
	"xor %edx, %edx\n"
	"xor %r10d, %r10d\n"
	"mov $56, %eax\n"
	"syscall\n"
	"test %rax, %rax\n"
	"jz 1f\n"
	"ret\n"
	"1: call child\n"
	"mov %eax, %edi\n"
	"mov $60, %eax\n"
	"syscall\n"
	"ud2\n");

static __attribute__((used, noinline)) int run(void)
{
	long pid;
	int failed, status = 0;
	unsigned short selector;
	word base = 0;

	descriptor.base = (word)compat_tls;
	if (record("alloc_thread_area", set_thread_area((word)&descriptor), 0))
		return 1;
	selector = (descriptor.entry << 3) | 3;
	load_fs(selector);
	if (record("arch_set_fs", syscall4(158, arch_set_fs, (word)native_tls, 0, 0), 0))
		return 1;
	if (record("arch_get_fs", syscall4(158, arch_get_fs, (word)&base, 0, 0), 0))
		return 1;
	failed = record("arch_fs_base", base, (word)native_tls);
	failed |= check_tls("arch_fs_selector", "arch_tcb_before_area", "arch_tcb_after_area");

	load_fs(selector);
	pid = clone_with_tls(clone_settls | sigchld, child_stack + sizeof(child_stack),
		(word)native_tls);
	if (pid <= 0)
		return record("clone_error", pid, 1);
	if (record("wait_child", syscall4(61, pid, (word)&status, 0, 0), pid))
		return 1;
	failed |= record("child_status", status, 0);
	return failed;
}

asm(".text\n"
	".global _start\n"
	"_start:\n"
	"and $-16, %rsp\n"
	"call run\n"
	"mov %eax, %edi\n"
	"mov $60, %eax\n"
	"syscall\n"
	"ud2\n");
