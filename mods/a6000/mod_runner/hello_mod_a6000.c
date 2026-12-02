/* SMOD v2 diagnostic mod for the a6000, hookless and address-free (same idea as
 * tools/native_camera/mlv2/hello_mod.c for the ILCE-7M3): proves SMOD v2 code loading works on
 * this body before any menu integration exists (docs/a6000/MOD_LOADER_PAGE_DESIGN.md). Every
 * call appends one line to /android/a6k/hello_a6000.log, the RAM-only tmpfs tools/a6kshell.py
 * already uses (files there are executable and lost at power-off).
 *
 *   python -m tools.research.pack_mod_v2 --elf hello_mod_a6000.elf --name "Hello A6000" \
 *       --on hello_life --off hello_life --out HelloA6000.mod
 */
#include <stdint.h>

static int hello_sc3(int n, int a, int b, int c) {
    register int r0 __asm__("r0") = a, r1 __asm__("r1") = b, r2 __asm__("r2") = c;
    register int r7 __asm__("r7") = n;
    __asm__ volatile("svc #0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r7) : "memory");
    return r0;
}

static void hello_log(const char *tag, const char *word) {
    static const char path[] = "/android/a6k/hello_a6000.log";
    char buf[64];
    uint32_t n = 0;
    while (*tag && n < 40u) buf[n++] = *tag++;
    buf[n++] = ' ';
    while (*word && n < 60u) buf[n++] = *word++;
    buf[n++] = '\n';
    int fd = hello_sc3(5, (int)path, 0x441 /* O_WRONLY | O_CREAT | O_APPEND */, 0644);
    if (fd < 0) return;
    hello_sc3(4, fd, (int)buf, (int)n);
    hello_sc3(6, fd, 0, 0);
}

__attribute__((section(".text.arri_life"), used)) void hello_life(int on) {
    hello_log("HELLO_A6000", on ? "on" : "off");
}
