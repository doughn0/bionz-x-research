/* Standalone SMOD v2 loader for the a6000, with NO menu integration: no vtable hooks, no
 * CmnViewSettingNode rows, no im.elf injection at all. It runs as its own process and proves the
 * loading mechanics (parse header, mmap RWX, copy code, verify the hash, flush the icache, call
 * on()/off()) before docs/a6000/MOD_LOADER_PAGE_DESIGN.md's menu-integration work exists.
 *
 * Freestanding (-nostdlib, raw syscalls only): tools/a6kshell.py's UART2 channel paces pushes at
 * 1 KiB/10 ms and times out on anything much bigger than mm_install.py's own small cave payloads
 * (a few KB) -- a normal glibc-static build of this is ~620 KB (same floor as mlv2_guard.c's own
 * static build) and reliably times out the push. This file follows mods_menu.c's and
 * hello_mod.c's raw-syscall convention instead, to stay small enough for that channel.
 *
 * The SmodV2Header layout and the on_off/off_off calling convention are copied from
 * tools/native_camera/mlv2/mlv2.h and mlv2_guard.c's call_entry(): call_entry(addr, arg) is
 * ((void (*)(int))(addr | 1u))(arg) -- the | 1u sets the Thumb bit for the call.
 *
 * Usage: runner MOD_FILE
 * Refuses hook_count != 0 (this runner never patches a hook site) and SMOD_V2_FLAG_RELOC (no
 * /proc/self/maps bias to apply when there is no host process to relocate against).
 */
#include <stdint.h>

#define SYS_exit   1
#define SYS_read   3
#define SYS_write  4
#define SYS_open   5
#define SYS_close  6
#define SYS_munmap 91
#define SYS_mmap2  192
#define SYS_cacheflush 983042 /* __ARM_NR_cacheflush */

static long sc1(long n, long a) {
    register long r0 __asm__("r0") = a, r7 __asm__("r7") = n;
    __asm__ volatile("svc #0" : "+r"(r0) : "r"(r7) : "memory");
    return r0;
}
static long sc3(long n, long a, long b, long c) {
    register long r0 __asm__("r0") = a, r1 __asm__("r1") = b, r2 __asm__("r2") = c, r7 __asm__("r7") = n;
    __asm__ volatile("svc #0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r7) : "memory");
    return r0;
}
static long sc6(long n, long a, long b, long c, long d, long e, long f) {
    register long r0 __asm__("r0") = a, r1 __asm__("r1") = b, r2 __asm__("r2") = c,
                  r3 __asm__("r3") = d, r4 __asm__("r4") = e, r5 __asm__("r5") = f, r7 __asm__("r7") = n;
    __asm__ volatile("svc #0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r5), "r"(r7) : "memory");
    return r0;
}
/* ARM-specific cacheflush(begin, end, flags) syscall; distinct calling convention (r0,r1,r2). */
static long cacheflush(void *begin, void *end) {
    register long r0 __asm__("r0") = (long)begin, r1 __asm__("r1") = (long)end,
                  r2 __asm__("r2") = 0, r7 __asm__("r7") = SYS_cacheflush;
    __asm__ volatile("svc #0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r7) : "memory");
    return r0;
}

static void put(const char *s) {
    long n = 0;
    while (s[n]) n++;
    sc3(SYS_write, 1, (long)s, n);
}
static void put_hex(uint32_t v) {
    char buf[9];
    for (int i = 7; i >= 0; i--) { int d = v & 0xf; buf[i] = (char)(d < 10 ? '0' + d : 'a' + d - 10); v >>= 4; }
    buf[8] = '\n';
    sc3(SYS_write, 1, (long)buf, 9);
}

typedef struct __attribute__((packed)) {
    uint32_t magic, version, flags;
    char     name[32];
    uint32_t code_size, fnv1a_32, bss_size, on_off, off_off, hook_count;
} SmodV2Header;

#define SMOD_MAGIC          0x444f4d53u /* "SMOD" */
#define SMOD_V2_FLAG_RELOC  4u
#define MAX_MOD_FILE        8192u       /* generous for a hookless hello-world mod */

/* No libc: byte-loop copy/zero instead of memcpy/memset (nostdlib has no such symbols to link). */
static void bcopy_(uint8_t *dst, const uint8_t *src, uint32_t n) { for (uint32_t i = 0; i < n; i++) dst[i] = src[i]; }
static void bzero_(uint8_t *dst, uint32_t n) { for (uint32_t i = 0; i < n; i++) dst[i] = 0; }

static uint32_t fnv1a_32(const uint8_t *b, uint32_t n) {
    uint32_t h = 2166136261u;
    for (uint32_t i = 0; i < n; i++) h = (h ^ b[i]) * 16777619u;
    return h;
}

static void call_entry(uintptr_t addr, int arg) {
    ((void (*)(int))(addr | 1u))(arg);
}

static uint8_t filebuf[MAX_MOD_FILE];

int real_main(int argc, char **argv) {
    if (argc != 2) { put("usage: runner MOD_FILE\n"); return 2; }

    long fd = sc3(SYS_open, (long)argv[1], 0 /* O_RDONLY */, 0);
    if (fd < 0) { put("RESULT=FAIL reason=open\n"); return 1; }
    long total = 0, r;
    while (total < (long)MAX_MOD_FILE &&
           (r = sc3(SYS_read, fd, (long)(filebuf + total), MAX_MOD_FILE - total)) > 0)
        total += r;
    sc1(SYS_close, fd);
    if (total < (long)sizeof(SmodV2Header)) { put("RESULT=FAIL reason=short_header\n"); return 1; }

    SmodV2Header h;
    bcopy_((uint8_t *)&h, filebuf, sizeof h);
    if (h.magic != SMOD_MAGIC || h.version != 2) { put("RESULT=FAIL reason=bad_magic\n"); return 1; }
    if (h.hook_count) { put("RESULT=FAIL reason=has_hooks\n"); return 1; }
    if (h.flags & SMOD_V2_FLAG_RELOC) { put("RESULT=FAIL reason=needs_reloc\n"); return 1; }
    if ((long)(sizeof(SmodV2Header) + h.code_size) > total) { put("RESULT=FAIL reason=short_code\n"); return 1; }

    uint32_t sum = fnv1a_32(filebuf + sizeof(SmodV2Header), h.code_size);
    if (sum != h.fnv1a_32) { put("RESULT=FAIL reason=fnv_mismatch got="); put_hex(sum); return 1; }

    uint32_t map_size = h.code_size + h.bss_size;
    long mem = sc6(SYS_mmap2, 0, map_size, 7 /* RWX */, 0x22 /* PRIVATE|ANONYMOUS */, -1, 0);
    if ((unsigned long)mem > (unsigned long)-4096) { put("RESULT=FAIL reason=mmap\n"); return 1; }
    bcopy_((uint8_t *)mem, filebuf + sizeof(SmodV2Header), h.code_size);
    if (h.bss_size) bzero_((uint8_t *)(mem + h.code_size), h.bss_size);
    cacheflush((void *)mem, (void *)(mem + map_size));

    put("RESULT=LOADED base="); put_hex((uint32_t)mem);

    if (h.on_off) { put("RESULT=CALLING entry=on\n"); call_entry((uintptr_t)mem + h.on_off, 1); }
    if (h.off_off) { put("RESULT=CALLING entry=off\n"); call_entry((uintptr_t)mem + h.off_off, 0); }

    sc3(SYS_munmap, mem, map_size, 0);
    put("RESULT=OK\n");
    return 0;
}

/* Freestanding ARM EABI entry: at process start, [sp] = argc, [sp+4] = argv[0].. . No crt0. */
__attribute__((naked, used)) void _start(void) {
    __asm__ volatile(
        "ldr r0, [sp]\n"
        "add r1, sp, #4\n"
        "bl real_main\n"
        "mov r7, %0\n"
        "svc #0\n"
        :
        : "i"(SYS_exit)
    );
}
