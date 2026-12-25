// Small DLLs: winmm, shlwapi, shell32, ole32, oleaut32, imm32, sensapi, ws2_32.
// Networking is offline: WSAStartup succeeds, every socket operation fails with WSAENETDOWN.
#define _GNU_SOURCE
#include "guest.h"
#include <time.h>
#include <sys/stat.h>

// ---- winmm ------------------------------------------------------------------------------------
HLE(winmm, timeBeginPeriod, 1) { return 0; }
HLE(winmm, timeEndPeriod, 1) { return 0; }
HLE(winmm, timeGetTime, 0) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (u32)(ts.tv_sec * 1000ull + ts.tv_nsec / 1000000); }

// ---- shlwapi ----------------------------------------------------------------------------------
HLE(shlwapi, PathFileExistsA, 1) { char h[1024]; return win_path(GS(a[0]), h, sizeof h); }
HLE(shlwapi, PathIsDirectoryA, 1) {
    char h[1024]; struct stat st;
    return win_path(GS(a[0]), h, sizeof h) && !stat(h, &st) && S_ISDIR(st.st_mode) ? 0x10 : 0;
}
HLE(shlwapi, PathFindFileNameA, 1) {
    char *p = GS(a[0]), *r = p;
    for (char *q = p; *q; q++) if ((*q == '\\' || *q == '/' || *q == ':') && q[1]) r = q + 1;
    return GA(r);
}
HLE(shlwapi, PathRemoveExtensionA, 1) {
    char *p = GS(a[0]), *dot = strrchr(p, '.');
    if (dot && !strpbrk(dot, "\\/ ")) *dot = 0;
    return 0;
}
HLE(shlwapi, PathRemoveFileSpecA, 1) {
    char *p = GS(a[0]), *s = NULL;
    for (char *q = p; *q; q++) if (*q == '\\' || *q == '/') s = q;
    if (!s) { if (!*p) return 0; *p = 0; return 1; }
    if (s == p || (s == p + 2 && p[1] == ':')) s++;   // keep root "\" / "C:\"
    if (!*s) return 0;
    *s = 0; return 1;
}

// ---- shell32 ----------------------------------------------------------------------------------
HLE(shell32, ShellExecuteA, 6) {
    LOG("ShellExecuteA(%s, %s, %s) ignored", a[1] ? GS(a[1]) : "(null)", a[2] ? GS(a[2]) : "(null)", a[3] ? GS(a[3]) : "");
    return 2;   // SE_ERR_FNF (<= 32 = failure)
}

// ---- ole32 / oleaut32 -------------------------------------------------------------------------
HLE(ole32, CoInitialize, 1) { return 0; }
HLE(ole32, CoInitializeEx, 2) { return 0; }
HLE(ole32, CoUninitialize, 0) { return 0; }
HLE(ole32, CoSetProxyBlanket, 8) { return 0; }
HLE(ole32, CoTaskMemFree, 1) { if (a[0]) gfree(G(a[0])); return 0; }
HLE(ole32, CoCreateInstance, 5) {   // (rclsid, pUnkOuter, dwClsContext, riid, ppv)
    u32 dshow_create(u32 clsid, u32 iid, u32 out);   // hle_dshow.c: the filter graph and the sample grabber
    if (!a[4]) return 0x80004003;
    GU32(a[4]) = 0;
    u32 hr = dshow_create(a[0], a[3], a[4]);
    if (hr == 0x80040154) {
        const u8 *c = G(a[0]);
        LOG("CoCreateInstance(CLSID {%08x-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x}) -> REGDB_E_CLASSNOTREG",
            *(u32 *)c, *(u16 *)(c + 4), *(u16 *)(c + 6), c[8], c[9], c[10], c[11], c[12], c[13], c[14], c[15]);
    }
    return hr;
}
// BSTR: u32 byte length, then the UTF-16 text; the BSTR points at the text.
HLE_ORD(oleaut32, 2, SysAllocString, 1) {
    if (!a[0]) return 0;
    const u16 *s = G(a[0]); u32 n = 0; while (s[n]) n++;
    u8 *p = galloc(4 + n * 2 + 2); *(u32 *)p = n * 2; memcpy(p + 4, s, n * 2);
    return GA(p + 4);
}
HLE_ORD(oleaut32, 6, SysFreeString, 1) { if (a[0]) gfree((u8 *)G(a[0]) - 4); return 0; }
HLE_ORD(oleaut32, 8, VariantInit, 1) { memset(G(a[0]), 0, 16); return 0; }
HLE_ORD(oleaut32, 9, VariantClear, 1) {
    u16 *v = G(a[0]);
    if (v[0] == 8 /*VT_BSTR*/ && GU32(a[0] + 8)) gfree((u8 *)G(GU32(a[0] + 8)) - 4);
    memset(v, 0, 16);
    return 0;
}

// ---- imm32 / sensapi --------------------------------------------------------------------------
HLE(imm32, ImmAssociateContext, 2) { return 0; }   // IME is never used
HLE(sensapi, IsNetworkAlive, 1) { if (a[0]) GU32(a[0]) = 0; set_last_error(0); return 0; }

// ---- ws2_32 (by ordinal) ----------------------------------------------------------------------
#define WSAENETDOWN 10050
#define SOCK_FAIL { set_last_error(WSAENETDOWN); return 0xFFFFFFFF; }
HLE_ORD(ws2_32, 1, accept, 3) SOCK_FAIL
HLE_ORD(ws2_32, 2, bind, 3) SOCK_FAIL
HLE_ORD(ws2_32, 3, closesocket, 1) { return 0; }
HLE_ORD(ws2_32, 4, connect, 3) SOCK_FAIL
HLE_ORD(ws2_32, 9, htons, 1) { return (u16)(a[0] << 8 | (a[0] & 0xFFFF) >> 8); }
HLE_ORD(ws2_32, 15, ntohs, 1) { return (u16)(a[0] << 8 | (a[0] & 0xFFFF) >> 8); }
HLE_ORD(ws2_32, 11, inet_addr, 1) {
    unsigned b[4]; char tail;
    if (sscanf(GS(a[0]), "%u.%u.%u.%u%c", &b[0], &b[1], &b[2], &b[3], &tail) != 4 || b[0] > 255 || b[1] > 255 || b[2] > 255 || b[3] > 255)
        return 0xFFFFFFFF;   // INADDR_NONE
    return b[0] | b[1] << 8 | b[2] << 16 | b[3] << 24;
}
HLE_ORD(ws2_32, 12, inet_ntoa, 1) {
    static u32 buf; if (!buf) buf = GA(galloc(16));
    snprintf(GS(buf), 16, "%u.%u.%u.%u", a[0] & 255, a[0] >> 8 & 255, a[0] >> 16 & 255, a[0] >> 24);
    return buf;
}
HLE_ORD(ws2_32, 13, listen, 2) SOCK_FAIL
HLE_ORD(ws2_32, 16, recv, 4) SOCK_FAIL
HLE_ORD(ws2_32, 17, recvfrom, 6) SOCK_FAIL
HLE_ORD(ws2_32, 19, send, 4) SOCK_FAIL
HLE_ORD(ws2_32, 20, sendto, 6) SOCK_FAIL
HLE_ORD(ws2_32, 22, shutdown, 2) SOCK_FAIL
HLE_ORD(ws2_32, 23, socket, 3) SOCK_FAIL
HLE_ORD(ws2_32, 51, gethostbyaddr, 3) { set_last_error(WSAENETDOWN); return 0; }
HLE_ORD(ws2_32, 52, gethostbyname, 1) { set_last_error(WSAENETDOWN); return 0; }
HLE_ORD(ws2_32, 101, WSAAsyncSelect, 4) SOCK_FAIL
HLE_ORD(ws2_32, 111, WSAGetLastError, 0) { return GU32(teb() + TEB_LASTERROR); }
HLE_ORD(ws2_32, 115, WSAStartup, 2) {
    // WSADATA (32-bit): wVersion, wHighVersion, szDescription[257], szSystemStatus[129],
    // iMaxSockets, iMaxUdpDg, lpVendorInfo  = 400 bytes
    u8 *w = G(a[1]); memset(w, 0, 400);
    *(u16 *)w = a[0] & 0xFFFF; *(u16 *)(w + 2) = 0x0202;
    strcpy((char *)w + 4, "WinSock 2.0"); strcpy((char *)w + 261, "Running");
    *(u16 *)(w + 390) = 0xFFFF; *(u16 *)(w + 392) = 0xFFFF;
    return 0;
}
HLE_ORD(ws2_32, 116, WSACleanup, 0) { return 0; }
