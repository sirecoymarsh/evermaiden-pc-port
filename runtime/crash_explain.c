// A fatal error, explained to the player: the crash dialog (plat_fatal_notice) says what went wrong in plain words
// and what to do about it; the technical lines (FATAL / signal, backtrace, registers) stay in the log for bug reports.
// Known causes are recognised from what the runtime knows when it stops: the fatal line, where the crash was (the
// game code, the port's runtime, the graphics driver), and the game files.
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <ctype.h>

#include "platform.h"
#include "rt.h"

static char g_line[512];   // the first fatal line (FATAL message / "signal 11 accessing 0x10")
static uint64_t g_pc;      // a crash's host pc (0: a FATAL)
int rt_romfs_files = -1;   // the game's own RomFS files (runtime/services/fs.c; -1: not read yet)
uint64_t rt_romfs_bytes;   // their sizes summed
enum { ROMFS_FILES = 13191 };  // (the Japanese v0 release; the port kit checks every file's hash when it builds)

void rt_fatal_msg(const char *fmt, ...) {
    char b[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    fprintf(stderr, "FATAL: %s", b);
    if (!g_line[0]) snprintf(g_line, sizeof g_line, "%s", b);
}

void rt_crash_fault(const char *what, uint64_t fa, uint64_t pc) {
    if (!g_line[0]) snprintf(g_line, sizeof g_line, "%s accessing %#llx", what, (unsigned long long)fa);
    if (!g_pc) g_pc = pc;
}

static bool has(const char *s) { return strstr(g_line, s) != NULL; }

const char *rt_host_fn_name(uint64_t pc, uint64_t *offset);  // runtime/dispatch.c: inside the game code?

static bool contains_nocase(const char *hay, const char *needle) {  // (no strcasestr on Windows)
    for (; *hay; hay++) {
        size_t i = 0;
        while (needle[i] && tolower((unsigned char)hay[i]) == tolower((unsigned char)needle[i])) i++;
        if (!needle[i]) return true;
    }
    return false;
}

// The graphics driver's own code (the crash was inside it, not in the port): Vulkan drivers on Windows / Linux
static bool in_gpu_driver(uint64_t pc) {
    char m[512];
    if (!pc || !plat_module_name(pc, m, sizeof m)) return false;
    static const char *const drivers[] = {"nvoglv", "nvgpucomp", "nvwgf", "libnvidia", "amdvlk", "amdxc", "atiumd",
                                          "atig6", "igvk", "igc64", "igd", "libvulkan_radeon", "libvulkan_intel",
                                          "libvulkan_nouveau", "libvulkan_lvp", "libvulkan_virtio", "libLLVM", "radeonsi"};
    for (size_t i = 0; i < sizeof drivers / sizeof *drivers; i++)
        if (contains_nocase(m, drivers[i])) return true;
    return false;
}

void rt_crash_explain(char *out, size_t n, const char *log_path) {
    static const char *const report = "아래 로그 파일을 함께 알려 주세요. 마지막으로 저장한 곳까지의 진행은 그대로 남아 있습니다.";
    char head[160], what[400];
    if (rt_romfs_files >= 0 && rt_romfs_files < ROMFS_FILES) {
        snprintf(head, sizeof head, "게임 파일이 모자랍니다");
        snprintf(what, sizeof what, "게임 파일 %d개 가운데 %d개만 있어, 없는 파일이 필요해진 곳에서 멈췄습니다. "
                 "포팅 도구로 롬에서 다시 만들어 주세요.", (int)ROMFS_FILES, rt_romfs_files);
    } else if (has("built for another version")) {
        snprintf(head, sizeof head, "게임 코드가 다른 게임 파일용으로 만들어졌습니다");
        snprintf(what, sizeof what, "포팅 도구로 지금 가진 롬에서 다시 만들어 주세요.");
    } else if (has("get_terminate") || has("uncaught C++ exception")) {  // (the game threw: recompiled code can't unwind)
        snprintf(head, sizeof head, "게임이 되살릴 수 없는 오류를 만났습니다");
        snprintf(what, sizeof what, "게임 파일이나 PC 문제가 아니라 포팅의 결함입니다. %s", report);
    } else if (in_gpu_driver(g_pc)) {
        snprintf(head, sizeof head, "그래픽 드라이버가 멈췄습니다");
        snprintf(what, sizeof what, "그래픽 드라이버(NVIDIA, AMD, Intel)를 새로 깔고 다시 해 보세요. 계속되면 아래 로그 파일을 "
                 "함께 알려 주세요.");
    } else if (has("VK_") || has("Vulkan")) {
        snprintf(head, sizeof head, "그래픽 드라이버 오류");
        snprintf(what, sizeof what, "Vulkan 1.3 을 지원하는 최신 그래픽 드라이버가 필요합니다. 계속되면 아래 로그 파일을 함께 "
                 "알려 주세요.");
    } else if (has("out of memory") || has("cannot allocate") || has("alloc failed")) {
        snprintf(head, sizeof head, "메모리가 모자랍니다");
        snprintf(what, sizeof what, "다른 프로그램을 닫고 다시 해 보세요.");
    } else if (g_pc && rt_host_fn_name(g_pc, NULL)) {
        snprintf(head, sizeof head, "게임이 멈췄습니다");
        snprintf(what, sizeof what, "게임 파일이나 PC 문제가 아니라 포팅의 결함입니다. %s", report);
    } else {
        snprintf(head, sizeof head, "오류로 게임을 멈췄습니다");
        snprintf(what, sizeof what, "%s", report);
    }
    fprintf(stderr, "[crash] %s\n", head);
    if (log_path && *log_path) snprintf(out, n, "%s\n\n%s\n\n로그 파일:\n%s", head, what, log_path);
    else snprintf(out, n, "%s\n\n%s", head, what);
}
