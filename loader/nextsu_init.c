// SPDX-License-Identifier: GPL-2.0-only
/*
 * NextSU boot-time loader init.
 *
 * This tiny freestanding arm64 program replaces /init inside a patched
 * Android boot/init_boot ramdisk.  It loads /nextsu/nextsu.ko with
 * finit_module(), records a short status line for debugging, and then
 * executes the original init at /init.nextsu.orig preserving argv and
 * environment.  Module loading is best-effort: a missing, mismatched or
 * rejected module must never prevent the original init from running.
 *
 * It is linked with -nostdlib and uses raw Linux syscalls only, so it works
 * before Android mounts /system and regardless of SELinux policy.
 */
#include <stddef.h>
#include <stdint.h>

#ifndef NEXTSU_LOADER_INIT_PATH
#define NEXTSU_LOADER_INIT_PATH "/init"
#endif
#ifndef NEXTSU_LOADER_ORIG_PATH
#define NEXTSU_LOADER_ORIG_PATH "/init.nextsu.orig"
#endif
#ifndef NEXTSU_LOADER_FALLBACK_ORIG_PATH
#define NEXTSU_LOADER_FALLBACK_ORIG_PATH "/init.orig"
#endif
#ifndef NEXTSU_LOADER_MODULE_PATH
#define NEXTSU_LOADER_MODULE_PATH "/nextsu/nextsu.ko"
#endif
#ifndef NEXTSU_LOADER_STATUS_PATH
#define NEXTSU_LOADER_STATUS_PATH "/nextsu/loader.status"
#endif

#define AT_FDCWD (-100)
#define O_RDONLY 0
#define O_WRONLY 1
#define O_CREAT 0100
#define O_TRUNC 01000
#define O_CLOEXEC 02000000
#define EINTR 4

#if defined(__aarch64__)
#define NR_OPENAT 56
#define NR_CLOSE 57
#define NR_READ 63
#define NR_WRITE 64
#define NR_EXIT_GROUP 94
#define NR_FINIT_MODULE 273
static long raw_syscall3(long nr, long a0, long a1, long a2)
{
	register long x8 __asm__("x8") = nr;
	register long x0 __asm__("x0") = a0;
	register long x1 __asm__("x1") = a1;
	register long x2 __asm__("x2") = a2;

	__asm__ volatile("svc #0"
			 : "+r"(x0)
			 : "r"(x8), "r"(x1), "r"(x2)
			 : "memory");
	return x0;
}

static long raw_syscall4(long nr, long a0, long a1, long a2, long a3)
{
	register long x8 __asm__("x8") = nr;
	register long x0 __asm__("x0") = a0;
	register long x1 __asm__("x1") = a1;
	register long x2 __asm__("x2") = a2;
	register long x3 __asm__("x3") = a3;

	__asm__ volatile("svc #0"
			 : "+r"(x0)
			 : "r"(x8), "r"(x1), "r"(x2), "r"(x3)
			 : "memory");
	return x0;
}
#elif defined(__x86_64__)
/* Host test build only; production loader targets arm64. */
#define NR_READ 0
#define NR_WRITE 1
#define NR_CLOSE 3
#define NR_OPENAT 257
#define NR_EXECVE 59
#define NR_EXIT_GROUP 231
#define NR_FINIT_MODULE 313
#define NR_ARCH_PRCTL 158

static long raw_syscall3(long nr, long a0, long a1, long a2)
{
	register long r10 __asm__("r10") = 0;
	long ret;

	__asm__ volatile("syscall"
			 : "=a"(ret)
			 : "a"(nr), "D"(a0), "S"(a1), "d"(a2), "r"(r10)
			 : "rcx", "r11", "memory");
	return ret;
}

static long raw_syscall4(long nr, long a0, long a1, long a2, long a3)
{
	register long r10 __asm__("r10") = a3;
	long ret;

	__asm__ volatile("syscall"
			 : "=a"(ret)
			 : "a"(nr), "D"(a0), "S"(a1), "d"(a2), "r"(r10)
			 : "rcx", "r11", "memory");
	return ret;
}
#else
#error "NextSU loader supports arm64 (and x86_64 for host tests)"
#endif

#if !defined(__x86_64__)
#define NR_EXECVE 221
#endif

static long sc_openat(const char *path, int flags, int mode)
{
	return raw_syscall4(NR_OPENAT, AT_FDCWD, (long)path, flags, mode);
}

static long sc_close(long fd)
{
	return raw_syscall3(NR_CLOSE, fd, 0, 0);
}

static long sc_write(long fd, const void *buf, unsigned long len)
{
	return raw_syscall3(NR_WRITE, fd, (long)buf, (long)len);
}

static long sc_finit_module(long fd)
{
	static const char params[] = "";

	return raw_syscall3(NR_FINIT_MODULE, fd, (long)params, 0);
}

static long sc_execve(const char *path, char **argv, char **envp)
{
	return raw_syscall3(NR_EXECVE, (long)path, (long)argv, (long)envp);
}

static void __attribute__((noreturn)) sc_exit_group(int code)
{
	raw_syscall3(NR_EXIT_GROUP, code & 0xff, 0, 0);
	for (;;)
		;
}


static void copy_bytes(char *dst, const char *src, unsigned long max,
		       unsigned long *pos)
{
	unsigned long i = 0;

	while (src[i] && *pos + 1 < max) {
		dst[*pos] = src[i];
		(*pos)++;
		i++;
	}
}

static void append_cstr(char *buf, unsigned long max, unsigned long *pos,
			const char *s)
{
	copy_bytes(buf, s, max, pos);
	if (*pos < max)
		buf[*pos] = '\0';
}

static void append_long(char *buf, unsigned long max, unsigned long *pos,
			long value)
{
	char tmp[24];
	unsigned long n = 0;
	unsigned long v;

	if (value < 0) {
		if (*pos + 1 < max) {
			buf[*pos] = '-';
			(*pos)++;
		}
		v = (unsigned long)(-(value + 1)) + 1UL;
	} else {
		v = (unsigned long)value;
	}
	if (v == 0) {
		tmp[n++] = '0';
	} else {
		while (v && n < sizeof(tmp)) {
			tmp[n++] = (char)('0' + (v % 10));
			v /= 10;
		}
	}
	while (n > 0) {
		n--;
		if (*pos + 1 < max) {
			buf[*pos] = tmp[n];
			(*pos)++;
		}
	}
	if (*pos < max)
		buf[*pos] = '\0';
}

static void write_all(long fd, const char *buf, unsigned long len)
{
	unsigned long off = 0;

	while (off < len) {
		long n = sc_write(fd, buf + off, len - off);

		if (n == -EINTR)
			continue;
		if (n <= 0)
			break;
		off += (unsigned long)n;
	}
}

static void write_status(const char *text, long error)
{
	char buf[192];
	unsigned long pos = 0;
	long fd;

	append_cstr(buf, sizeof(buf), &pos, text);
	if (error != 0) {
		append_cstr(buf, sizeof(buf), &pos, " error=");
		append_long(buf, sizeof(buf), &pos, error);
	}
	append_cstr(buf, sizeof(buf), &pos, "\n");

	fd = sc_openat(NEXTSU_LOADER_STATUS_PATH,
		       O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	if (fd >= 0) {
		write_all(fd, buf, pos);
		sc_close(fd);
	}

	/* Best-effort early kernel log; /dev/kmsg may not exist yet. */
	fd = sc_openat("/dev/kmsg", O_WRONLY | O_CLOEXEC, 0);
	if (fd >= 0) {
		char line[224];
		unsigned long lpos = 0;

		append_cstr(line, sizeof(line), &lpos, "nextsu-loader: ");
		append_cstr(line, sizeof(line), &lpos, buf);
		write_all(fd, line, lpos);
		sc_close(fd);
	}
}

static void load_module(void)
{
	long fd;
	long ret;

	fd = sc_openat(NEXTSU_LOADER_MODULE_PATH, O_RDONLY | O_CLOEXEC, 0);
	if (fd < 0) {
		write_status("module_open_failed", -fd);
		return;
	}
	ret = sc_finit_module(fd);
	sc_close(fd);
	if (ret == 0) {
		write_status("module_loaded", 0);
	} else {
		/* Signature, vermagic or symbol failures land here. */
		write_status("module_rejected", -ret);
	}
}

static void __attribute__((noreturn))
run_original_init(char **argv, char **envp)
{
	long ret;

	ret = sc_execve(NEXTSU_LOADER_ORIG_PATH, argv, envp);
	if (ret < 0) {
		long second = sc_execve(NEXTSU_LOADER_FALLBACK_ORIG_PATH, argv,
					envp);

		if (second < 0)
			ret = second;
		else
			ret = 0;
	}
	if (ret < 0)
		write_status("exec_failed", -ret);
	sc_exit_group(ret < 0 ? 127 : 0);
}

void __attribute__((noreturn, used))
nextsu_loader_start(unsigned long *sp)
{
	long argc = (long)sp[0];
	char **argv = (char **)&sp[1];
	char **envp = argv + argc + 1;

	load_module();
	run_original_init(argv, envp);
}

#if defined(__aarch64__)
__asm__(
	".section .text.start,\"ax\",@progbits\n"
	".global _start\n"
	".type _start,%function\n"
	"_start:\n"
	"	mov x0, sp\n"
	"	b nextsu_loader_start\n"
	".size _start, .-_start\n"
);
#else
__asm__(
	".section .text.start,\"ax\",@progbits\n"
	".global _start\n"
	".type _start,@function\n"
	"_start:\n"
	"	mov %rsp, %rdi\n"
	"	call nextsu_loader_start\n"
	".size _start, .-_start\n"
);
#endif
