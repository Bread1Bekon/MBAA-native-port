// Small libc gaps on Nintendo Switch (newlib/libnx). Compiled only for the Switch build.
#ifdef __SWITCH__
#include <unistd.h>
#include <errno.h>
#include <pthread.h>
#include <stddef.h>
#include <stdlib.h>
#include <stdalign.h>
#include <sys/types.h>

// newlib has no positional I/O; emulate with a lock around seek+read/write.
static pthread_mutex_t pio_lock = PTHREAD_MUTEX_INITIALIZER;
ssize_t pread(int fd, void *buf, size_t n, off_t off) {
    pthread_mutex_lock(&pio_lock);
    off_t old = lseek(fd, 0, SEEK_CUR);
    ssize_t r = -1;
    if (lseek(fd, off, SEEK_SET) >= 0) r = read(fd, buf, n);
    lseek(fd, old, SEEK_SET);
    pthread_mutex_unlock(&pio_lock);
    return r;
}
ssize_t pwrite(int fd, const void *buf, size_t n, off_t off) {
    pthread_mutex_lock(&pio_lock);
    off_t old = lseek(fd, 0, SEEK_CUR);
    ssize_t r = -1;
    if (lseek(fd, off, SEEK_SET) >= 0) r = write(fd, buf, n);
    lseek(fd, old, SEEK_SET);
    pthread_mutex_unlock(&pio_lock);
    return r;
}


// ---- controllers ----------------------------------------------------------------------------------------------
// The pads are shown to the game as its default keyboard bindings (table at 0x5b4d40 in MBAA.exe), so no in-game
// pad configuration is needed. Order: down, up, left, right, A, B, C, D, slot 8, slot 9.
#include <switch.h>
#include <stdio.h>
// Layout: sdmc:/switch/mbaacc/controls.txt, "SWITCH_BUTTON=INPUT[+INPUT...]" per line; written with the defaults
// when missing. Player 2 uses the same layout on the second controller.
#include <string.h>
#include <ctype.h>
enum { IN_DOWN, IN_UP, IN_LEFT, IN_RIGHT, IN_A, IN_B, IN_C, IN_D, IN_QA, IN_FN1, IN_N };
static const char *in_names[IN_N] = {"DOWN", "UP", "LEFT", "RIGHT", "A", "B", "C", "D", "QA", "FN1"};
static const struct { const char *name; u64 bit; } nx_btn[] = {
    {"Y", HidNpadButton_Y}, {"X", HidNpadButton_X}, {"A", HidNpadButton_A}, {"B", HidNpadButton_B},
    {"L", HidNpadButton_L}, {"R", HidNpadButton_R}, {"ZL", HidNpadButton_ZL}, {"ZR", HidNpadButton_ZR},
    {"PLUS", HidNpadButton_Plus}, {"MINUS", HidNpadButton_Minus},
    {"LSTICK", HidNpadButton_StickL}, {"RSTICK", HidNpadButton_StickR}};
#define NX_NBTN (int)(sizeof nx_btn / sizeof nx_btn[0])
static unsigned nx_map[2][NX_NBTN];   // [0] menus, [1] in a match; per Switch button: bit mask of IN_*
static const char nx_default_controls[] =
    "# Switch button = game input. Join several inputs with + for a shortcut button.\n"
    "# Switch buttons: Y X A B L R ZL ZR PLUS MINUS LSTICK RSTICK\n"
    "# Game inputs:    A B C D QA FN1   (QA and FN1 are the game's 9th and 10th keyboard bindings)\n"
    "# D-pad and sticks are always the directions. Delete this file to get the defaults back.\n"
    "Y=A\nX=B\nA=C\nB=D\nR=A+B\nZR=B+C\nL=A+D\nZL=A+B+C\nPLUS=FN1\nMINUS=QA\n";
static const char nx_default_menu[] =
    "# Lines starting with MENU. apply outside matches (the game confirms with its A and cancels with its B).\n"
    "MENU.A=A\nMENU.B=B\nMENU.X=C\nMENU.Y=D\nMENU.R=A+B\nMENU.L=QA\nMENU.PLUS=FN1\nMENU.MINUS=QA\n";
static void nx_controls_parse(char *text) {
    for (char *line = strtok(text, "\r\n"); line; line = strtok(NULL, "\r\n")) {
        char *eq = strchr(line, '=');
        if (line[0] == '#' || !eq) continue;
        *eq++ = 0;
        int m = 1;
        if (!strncasecmp(line, "MENU.", 5)) { m = 0; line += 5; }
        int b = -1;
        for (int i = 0; i < NX_NBTN; i++) if (!strcasecmp(line, nx_btn[i].name)) b = i;
        if (b < 0) { fprintf(stderr, "[hle] controls.txt: unknown button \"%s\"\n", line); continue; }
        nx_map[m][b] = 0;
        while (*eq) {
            char tok[16]; int n = 0;
            while (*eq && *eq != '+') { if (n < 15 && !isspace((unsigned char)*eq)) tok[n++] = *eq; eq++; }
            tok[n] = 0; if (*eq == '+') eq++;
            int in = -1;
            for (int i = IN_A; i < IN_N; i++) if (!strcasecmp(tok, in_names[i])) in = i;
            if (in >= 0) nx_map[m][b] |= 1u << in; else if (n) fprintf(stderr, "[hle] controls.txt: unknown input \"%s\"\n", tok);
        }
    }
}
static void nx_controls_load(void) {
    static char buf[2048];
    const char *path = "sdmc:/switch/mbaacc/controls.txt";
    FILE *f = fopen(path, "rb");
    static char def[2048];
    memset(nx_map, 0, sizeof nx_map);
    snprintf(def, sizeof def, "%s%s", nx_default_controls, nx_default_menu);
    nx_controls_parse(def);                       // built-in layout first; the file overrides button by button
    if (f) {
        size_t n = fread(buf, 1, sizeof buf - 1, f); buf[n] = 0; fclose(f);
        if (!strstr(buf, "MENU.") && (f = fopen(path, "ab"))) { fwrite(nx_default_menu, 1, sizeof nx_default_menu - 1, f); fclose(f); }
        fprintf(stderr, "[hle] controls: using %s\n", path);
        nx_controls_parse(buf);
    } else {
        if ((f = fopen(path, "wb"))) {
            fwrite(nx_default_controls, 1, sizeof nx_default_controls - 1, f);
            fwrite(nx_default_menu, 1, sizeof nx_default_menu - 1, f); fclose(f);
        }
        fprintf(stderr, "[hle] controls: defaults (written to %s)\n", path);
    }
}
void nx_pad_keys(unsigned char *dik, int in_match) {
    static PadState pad[2]; static int init;
    static const unsigned char keys[2][IN_N] = {
        {0x1f, 0x11, 0x1e, 0x20, 0x16, 0x17, 0x18, 0x24, 0x26, 0x0f},    // S W A D  U I O J  L Tab
        {0xd0, 0xc8, 0xcb, 0xcd, 0x47, 0x48, 0x49, 0x4b, 0x4d, 0x1c}};   // arrows  KP7 KP8 KP9 KP4  KP6 Enter
    if (!init) {
        init = 1;
        padConfigureInput(2, HidNpadStyleSet_NpadStandard);
        padInitialize(&pad[0], HidNpadIdType_No1, HidNpadIdType_Handheld);
        padInitialize(&pad[1], HidNpadIdType_No2);
        nx_controls_load();
    }
    for (int p = 0; p < 2; p++) {
        padUpdate(&pad[p]);
        u64 b = padGetButtons(&pad[p]);
        unsigned in = 0;
        if (b & HidNpadButton_AnyDown) in |= 1u << IN_DOWN;
        if (b & HidNpadButton_AnyUp) in |= 1u << IN_UP;
        if (b & HidNpadButton_AnyLeft) in |= 1u << IN_LEFT;
        if (b & HidNpadButton_AnyRight) in |= 1u << IN_RIGHT;
        for (int i = 0; i < NX_NBTN; i++) if (b & nx_btn[i].bit) in |= nx_map[in_match ? 1 : 0][i];
        for (int k = 0; k < IN_N; k++) if (in & (1u << k)) dik[keys[p][k]] = 0x80;
    }
}

// ---- start-up failures the user must see ---------------------------------------------------------------------
int nx_applet_type(void) { return (int)appletGetAppletType(); }
void nx_fatal_screen(const char *msg) {
    fprintf(stderr, "[FATAL] %s\n", msg); fflush(stderr); fsync(fileno(stderr));
    PadState pad;
    consoleInit(NULL);
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    padInitializeDefault(&pad);
    printf("\n MELTY BLOOD Actress Again Current Code port\n\n %s\n\n Press + to exit.\n", msg);
    while (appletMainLoop()) {
        padUpdate(&pad);
        if (padGetButtonsDown(&pad) & HidNpadButton_Plus) break;
        consoleUpdate(NULL);
    }
    consoleExit(NULL);
    exit(1);
}

// ---- threads ---------------------------------------------------------------------------------------------------
// libnx starts every thread on the process's default core. Give the thread that renders a core of its own and keep
// the game's worker threads (loader, one thread per archive read) on the other two.
void nx_thread_role(int render) {
    static int logged[2];
    Result rc = render ? svcSetThreadCoreMask(CUR_THREAD_HANDLE, 1, 1u << 1) : svcSetThreadCoreMask(CUR_THREAD_HANDLE, 2, (1u << 0) | (1u << 2));
    if (!logged[render]) { logged[render] = 1; fprintf(stderr, "[hle] switch: %s thread core assignment: %s (%x)\n", render ? "render" : "worker", R_SUCCEEDED(rc) ? "ok" : "failed", rc); }
}

// Horizon does not time-slice threads of equal priority: a loader thread that stays busy keeps another thread of the
// same priority off its core until it blocks, and the sound output then runs dry. The mixer needs well under a
// millisecond per call, so it gets a higher priority (a lower number) and may run on any of the three cores.
void nx_audio_thread(void) {
    s32 prio = -1, core = -1, prio2 = -1; u64 mask = 0;
    svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
    svcGetThreadCoreMask(&core, &mask, CUR_THREAD_HANDLE);
    Result r1 = prio > 40 ? svcSetThreadPriority(CUR_THREAD_HANDLE, 40) : 0;
    Result r2 = svcSetThreadCoreMask(CUR_THREAD_HANDLE, core >= 0 && core <= 2 ? core : 0, 7);
    svcGetThreadPriority(&prio2, CUR_THREAD_HANDLE);
    fprintf(stderr, "[hle] switch: audio thread had priority %d on core %d (mask %x); now priority %d on cores 0-2 (set priority: %x, set cores: %x)\n",
            (int)prio, (int)core, (unsigned)mask, (int)prio2, r1, r2);
}

// The movie decoder needs most of a core while a movie plays, and during the versus movie the game's loader threads
// are busy on cores 0 and 2. Above their priority (they do not time-slice), below the sound mixer, off the render core.
void nx_movie_thread(void) {
    s32 prio = -1;
    svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
    Result r1 = prio > 42 ? svcSetThreadPriority(CUR_THREAD_HANDLE, 42) : 0;
    Result r2 = svcSetThreadCoreMask(CUR_THREAD_HANDLE, 2, (1u << 0) | (1u << 2));
    fprintf(stderr, "[hle] switch: movie thread had priority %d; now 42 on cores 0 and 2 (set priority: %x, set cores: %x)\n", (int)prio, r1, r2);
}

// ---- log ------------------------------------------------------------------------------------------------------
// Started with `nxlink -s` from a PC: the log goes to that PC over the network. Otherwise: port_log.txt on the card.
#include <arpa/inet.h>
void nx_log_init(void) {
    socketInitializeDefault();
    if (__nxlink_host.s_addr != 0 && nxlinkConnectToHost(false, true) >= 0) {
        setvbuf(stderr, NULL, _IOFBF, 1 << 16);
        fprintf(stderr, "[hle] log: streaming to the nxlink host\n");
        return;
    }
    // Fully buffered: a write to the SD card costs milliseconds. nx_tick flushes about once a second.
    freopen("sdmc:/switch/mbaacc/port_log.txt", "w", stderr); setvbuf(stderr, NULL, _IOFBF, 1 << 16);
}

// ---- log durability and crash reports -------------------------------------------------------------------------
// Called from the main thread's event pump: push the log to the SD card about once a second.
void nx_tick(void) {
    static unsigned n;
    if (++n % 60 == 0) { fflush(stderr); fsync(fileno(stderr)); }
}

extern char _start[];   // first instruction of the module (crt0); __start__ is an absolute 0 and useless here
void recomp_dump_guest(void);
alignas(16) u8 __nx_exception_stack[0x8000];
u64 __nx_exception_stack_size = sizeof(__nx_exception_stack);
static int readable(u64 addr) {
    MemoryInfo mi; u32 pi;
    return R_SUCCEEDED(svcQueryMemory(&mi, &pi, addr)) && (mi.perm & Perm_R);
}
void __libnx_exception_handler(ThreadExceptionDump *ctx) {
    u64 base = (u64)_start;
    fprintf(stderr, "\n[CRASH] exception %x: pc=module+%lx lr=module+%lx fault address=%lx sp=%lx\n", ctx->error_desc,
            (unsigned long)(ctx->pc.x - base), (unsigned long)(ctx->lr.x - base), (unsigned long)ctx->far.x, (unsigned long)ctx->sp.x);
    fprintf(stderr, "[CRASH] host return addresses (module offsets):");
    u64 fp = ctx->fp.x;
    for (int i = 0; i < 40 && fp && !(fp & 7) && readable(fp) && readable(fp + 8); i++) {
        fprintf(stderr, " %lx", (unsigned long)(((u64 *)fp)[1] - base));
        u64 next = ((u64 *)fp)[0];
        if (next <= fp) break;
        fp = next;
    }
    fprintf(stderr, "\n");
    recomp_dump_guest();
    fflush(stderr); fsync(fileno(stderr));
}

#endif

// End the whole process now (see ExitProcess). The log goes out first: file to the card, or the nxlink socket.
void nx_process_end(void) {
    fflush(stderr); fsync(fileno(stderr));
    svcSleepThread(200000000ull);   // let the last log bytes leave the socket
    svcExitProcess();
}
