/* What a demo of the Online Explorer may do: read its own folder while it is compiled, and draw its page after that. It is
 * somebody's COBOL from GitHub, which cobc makes C of, so what it may use is a list, and everything else fails (EPERM): no network (Studio's own
 * API is one connection away), no other programs, no file written, none of the app's or of your account read. It is a
 * layer, not a container: Studio still asks before it runs one. */
#define _DARWIN_C_SOURCE
#define _GNU_SOURCE
#include "lyn_sandbox.h"
#include "lyn_val.h"

#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

enum { MOST = 24 };
typedef struct { char *at[MOST]; int n; } Folders;

/* path as it really is called, unless it isn't there or dir is somewhere inside it: the app is around dir */
static void may_read(Folders *f, const char *path, const char *dir) {
    char *real = path && *path ? realpath(path, NULL) : NULL;
    size_t n = real ? strlen(real) : 0;
    if (!real || f->n == MOST || n < 2 || (strncmp(dir, real, n) == 0 && dir[n] == '/')) { free(real); return; }
    f->at[f->n++] = real;
}
static void forget(Folders *f) { while (f->n) free(f->at[--f->n]); }

/* The folders of a compiler: the one it is in, and what lies beside that (../lib, ../include) */
static void may_read_compiler(Folders *f, const char *cxx, const char *dir) {
    char all[8192], p[PATH_MAX], *save = NULL;
    const char *path = getenv("PATH");
    char *real = strchr(cxx, '/') ? realpath(cxx, NULL) : NULL;
    snprintf(all, sizeof(all), "%s", path && !strchr(cxx, '/') ? path : "");
    for (char *in = strtok_r(all, ":", &save); in && !real; in = strtok_r(NULL, ":", &save))
        if ((size_t)snprintf(p, sizeof(p), "%s/%s", in, cxx) < sizeof(p) && access(p, X_OK) == 0) real = realpath(p, NULL);
    for (int up = 0; real && up < 2; up++) {
        char *slash = strrchr(real, '/');
        if (!slash || slash == real) break;
        *slash = 0;
        may_read(f, real, dir);
    }
    free(real);
}

#if defined(__APPLE__)
#include <mach-o/dyld.h>
#include <sandbox.h>

/* A demo is linked with this program (its names are looked up in it), and Xcode's cc notes where its tools are */
static void may_read_too(Folders *f, const char *dir) {
    char p[PATH_MAX];
    uint32_t room = sizeof(p);
    if (_NSGetExecutablePath(p, &room) == 0) may_read(f, p, dir);
    size_t n = confstr(_CS_DARWIN_USER_TEMP_DIR, p, sizeof(p));
    if (n && n + 8 < sizeof(p)) { strcat(p, "xcrun_db"); may_read(f, p, dir); }
}

static void quoted(LynBuf *b, const char *path) {
    lynbuf_putc(b, '"');
    for (const char *p = path; *p; p++) { if (*p == '"' || *p == '\\') lynbuf_putc(b, '\\'); lynbuf_putc(b, *p); }
    lynbuf_putc(b, '"');
}

static const char *const SYSTEM[] = {"/usr", "/bin", "/sbin", "/etc", "/opt", "/dev", "/System", "/Library", "/Applications", "/var/db", "/var/select", NULL};
static const char *const LIBRARIES[] = {"/usr/lib", "/usr/share", "/System", "/dev/null", "/dev/random", "/dev/urandom", "/var/db/timezone", NULL};

bool lyn_sandbox_works(char *err, size_t cap) { (void)err; (void)cap; return true; }

static bool confine(const Folders *read, bool compiles, char *err, size_t cap) {
    char *why = NULL;
    LynBuf b;
    lynbuf_init(&b);
    lynbuf_puts(&b, compiles ? "(version 1)(allow default)(deny network*)(deny file-read-data)(allow file-read-data (literal \"/\")"
                             : "(version 1)(deny default)(allow file-read-metadata)(allow sysctl-read)(allow process-info* signal (target self))"
                               "(allow file-read* file-map-executable (literal \"/\")");
    for (int i = 0; i < read->n; i++) { lynbuf_puts(&b, " (subpath "); quoted(&b, read->at[i]); lynbuf_putc(&b, ')'); }
    lynbuf_putc(&b, ')');
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations" /* there is no other way into it from C, and macOS itself uses it */
    bool ok = sandbox_init(b.data, 0, &why) == 0;
    if (!ok) snprintf(err, cap, "%s", why ? why : "sandbox_init fails");
    if (why) sandbox_free_error(why);
#pragma clang diagnostic pop
    lynbuf_free(&b);
    return ok;
}

#elif defined(__linux__) && (defined(__x86_64__) || defined(__aarch64__))
#include <fcntl.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <stddef.h>
#include <sys/prctl.h>
#include <sys/syscall.h>

#if defined(__x86_64__)
#define HERE AUDIT_ARCH_X86_64
#else
#define HERE AUDIT_ARCH_AARCH64
#endif
#define LOW(arg) (uint32_t)(offsetof(struct seccomp_data, args) + (arg) * 8) /* (both are little-endian) */

static struct sock_filter g_rules[256];
static unsigned short g_n;
static void rule(uint16_t code, uint32_t k, uint8_t yes, uint8_t no) { g_rules[g_n++] = (struct sock_filter)BPF_JUMP(code, k, yes, no); }
static void load(uint32_t at) { rule(BPF_LD | BPF_W | BPF_ABS, at, 0, 0); }
static void answer(uint32_t what) { rule(BPF_RET | BPF_K, what, 0, 0); }
#define EQUALS (BPF_JMP | BPF_JEQ | BPF_K)
#define ALLOW SECCOMP_RET_ALLOW
#define REFUSE (SECCOMP_RET_ERRNO | EPERM)

/* Opening is for reading: flags is the argument with O_RDONLY and the rest */
static void only_reading(uint32_t nr, uint32_t flags) {
    rule(EQUALS, nr, 0, 4);
    load(LOW(flags));
    rule(BPF_JMP | BPF_JSET | BPF_K, O_WRONLY | O_RDWR | O_CREAT | O_TRUNC, 0, 1); /* (O_TMPFILE needs one of these to write) */
    answer(REFUSE);
    answer(ALLOW);
}

/* Which files are read: a filter of calls sees numbers, no names; Landlock does (Linux 5.13) */
#ifndef SYS_landlock_create_ruleset
#define SYS_landlock_create_ruleset 444
#define SYS_landlock_add_rule 445
#define SYS_landlock_restrict_self 446
#endif
enum { READ_FILE = 1 << 2, READ_DIR = 1 << 3, FIRST_VERSION = (1 << 13) - 1 };
struct handled { uint64_t access; };
struct beneath { uint64_t allowed; int32_t parent; } __attribute__((packed));

static void may_read_too(Folders *f, const char *dir) { (void)f; (void)dir; }
static const char *const SYSTEM[] = {"/usr", "/bin", "/sbin", "/lib", "/lib32", "/libx32", "/lib64", "/etc", "/opt", "/nix", "/gnu", "/dev", NULL};
static const char *const LIBRARIES[] = {"/usr", "/lib", "/lib32", "/libx32", "/lib64", "/nix", "/gnu", "/etc/ld.so.cache", "/etc/localtime", "/dev/null", "/dev/random", "/dev/urandom", NULL};

bool lyn_sandbox_works(char *err, size_t cap) {
    if (syscall(SYS_landlock_create_ruleset, NULL, 0, 1) >= 1) return true;
    snprintf(err, cap, "this Linux has no Landlock (%s)", strerror(errno));
    return false;
}

static bool only_these_files(const Folders *read, bool compiles, char *err, size_t cap) {
    struct handled all = {compiles ? READ_FILE | READ_DIR : FIRST_VERSION};
    int set = (int)syscall(SYS_landlock_create_ruleset, &all, sizeof(all), 0);
    bool ok = set >= 0;
    for (int i = 0; ok && i < read->n; i++) {
        struct stat st;
        struct beneath one = {READ_FILE, open(read->at[i], O_PATH | O_CLOEXEC)};
        if (one.parent < 0) continue;
        if (fstat(one.parent, &st) == 0 && S_ISDIR(st.st_mode)) one.allowed |= READ_DIR;
        ok = syscall(SYS_landlock_add_rule, set, 1, &one, 0) == 0;
        close(one.parent);
    }
    ok = ok && prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) == 0 && syscall(SYS_landlock_restrict_self, set, 0) == 0;
    if (!ok) snprintf(err, cap, "Landlock: %s", strerror(errno));
    if (set >= 0) close(set);
    return ok;
}

static bool confine(const Folders *read, bool compiles, char *err, size_t cap) {
    if (!only_these_files(read, compiles, err, cap)) return false;
    if (compiles) return true;
    static const int MAY[] = {
        SYS_read, SYS_write, SYS_readv, SYS_writev, SYS_pread64, SYS_lseek, SYS_close, SYS_fstat, SYS_newfstatat, SYS_statx, SYS_faccessat,
        SYS_readlinkat, SYS_getcwd, SYS_getdents64, SYS_dup, SYS_ppoll, SYS_mmap, SYS_mprotect, SYS_munmap, SYS_mremap, SYS_madvise,
        SYS_brk, SYS_rt_sigaction, SYS_rt_sigprocmask, SYS_rt_sigreturn, SYS_sigaltstack, SYS_futex, SYS_clock_gettime, SYS_clock_getres,
        SYS_clock_nanosleep, SYS_nanosleep, SYS_gettimeofday, SYS_getrandom, SYS_getpid, SYS_getppid, SYS_gettid, SYS_getuid, SYS_geteuid,
        SYS_getgid, SYS_getegid, SYS_uname, SYS_sysinfo, SYS_sched_yield, SYS_sched_getaffinity, SYS_getrusage, SYS_set_robust_list,
        SYS_set_tid_address, SYS_restart_syscall, SYS_exit, SYS_exit_group, SYS_setitimer,
#ifdef SYS_faccessat2 /* (newer than some headers) */
        SYS_faccessat2,
#endif
#ifdef SYS_rseq
        SYS_rseq,
#endif
#if defined(__x86_64__)
        SYS_stat, SYS_lstat, SYS_access, SYS_readlink, SYS_poll, SYS_time, SYS_alarm, SYS_dup2, SYS_arch_prctl,
#endif
    };
    g_n = 0;
    load(offsetof(struct seccomp_data, arch));
    rule(EQUALS, HERE, 1, 0);
    answer(REFUSE);
    load(offsetof(struct seccomp_data, nr));
    for (size_t i = 0; i < sizeof(MAY) / sizeof(*MAY); i++) { rule(EQUALS, (uint32_t)MAY[i], 0, 1); answer(ALLOW); }
    /* its own limits may be read, and nobody's set */
    rule(EQUALS, SYS_prlimit64, 0, 6);
    load(LOW(2));
    rule(EQUALS, 0, 0, 3);
    load(LOW(2) + 4);
    rule(EQUALS, 0, 0, 1);
    answer(ALLOW);
    answer(REFUSE);
    /* abort() */
    rule(EQUALS, SYS_tgkill, 0, 4);
    load(LOW(0));
    rule(EQUALS, (uint32_t)getpid(), 0, 1);
    answer(ALLOW);
    answer(REFUSE);
    rule(EQUALS, SYS_fcntl, 0, 5);
    load(LOW(1));
    rule(EQUALS, F_GETFD, 2, 0);
    rule(EQUALS, F_SETFD, 1, 0);
    rule(EQUALS, F_GETFL, 0, 1);
    answer(ALLOW);
    /* (the number was replaced by the argument: from here on it is another call or a refusal) */
    load(offsetof(struct seccomp_data, nr));
    only_reading(SYS_openat, 2);
#if defined(__x86_64__)
    only_reading(SYS_open, 1);
#endif
    answer(REFUSE);
    struct sock_fprog all = {.len = g_n, .filter = g_rules};
    if (prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &all) == 0) return true;
    snprintf(err, cap, "seccomp: %s", strerror(errno));
    return false;
}

#else
static void may_read_too(Folders *f, const char *dir) { (void)f; (void)dir; }
static const char *const SYSTEM[] = {NULL}, *const LIBRARIES[] = {NULL};
bool lyn_sandbox_works(char *err, size_t cap) { snprintf(err, cap, "there is no way to do that on this system"); return false; }
static bool confine(const Folders *read, bool compiles, char *err, size_t cap) { (void)read; (void)compiles; return lyn_sandbox_works(err, cap); }
#endif

static bool confine_to(const char *dir, const char *cxx, char *err, size_t cap) {
    char real[PATH_MAX];
    if (!realpath(dir, real)) { snprintf(err, cap, "%s: %s", dir, strerror(errno)); return false; }
    Folders f = {.n = 0};
    may_read(&f, real, "");
    for (const char *const *p = cxx ? SYSTEM : LIBRARIES; *p; p++) may_read(&f, *p, real);
    if (cxx) {
        may_read_compiler(&f, cxx, real);
        may_read_too(&f, real);
        may_read(&f, getenv("SDKROOT"), real);
        may_read(&f, getenv("DEVELOPER_DIR"), real);
    }
    bool ok = confine(&f, cxx != NULL, err, cap);
    forget(&f);
    return ok;
}

bool lyn_sandbox_compiler(const char *dir, const char *cxx, char *err, size_t cap) {
    LYN_COUNTED();
    return confine_to(dir, cxx, err, cap);
}

bool lyn_sandbox(const char *dir, char *err, size_t cap) {
    struct rlimit none = {0, 0};
    LYN_COUNTED(); /* (writes files, so before the next line) */
    if (setrlimit(RLIMIT_FSIZE, &none) != 0) { snprintf(err, cap, "setrlimit: %s", strerror(errno)); return false; }
    return confine_to(dir, NULL, err, cap);
}
