// KERNEL32: code pages / string conversion, locale-ish string functions, time zone + local time,
// environment, misc.
#define _GNU_SOURCE
#include "hle_k32.h"
#include <errno.h>
#include <time.h>
#include <wctype.h>

// ---- code pages ---------------------------------------------------------------------------------
// ACP is 1252 (the CRT's narrow APIs then behave like a western Windows install). 932 (Shift-JIS)
// is converted with iconv; UTF-8 and 1252 are done by hand.
#define CP_ACP 0
#define CP_OEMCP 1
#define CP_THREAD_ACP 3
#define CP_UTF8 65001
static const u16 cp1252_hi[32] = {
    0x20AC, 0x81, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x8D, 0x017D, 0x8F,
    0x90, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x9D, 0x017E, 0x0178};
static u32 norm_cp(u32 cp) {
    if (cp == CP_ACP || cp == CP_THREAD_ACP || cp == 2 || cp == 20127 || cp == 28591) return 1252;
    if (cp == CP_OEMCP) return 437;
    return cp;
}
// Shift-JIS (CP932) via an embedded table, so every platform converts identically (no iconv).
#include "cp932_table.h"
static u16 cp932_lookup(const unsigned short (*t)[2], int n, u16 key) {
    int lo = 0, hi = n - 1;
    while (lo <= hi) { int m = (lo + hi) / 2; if (t[m][0] == key) return t[m][1]; if (t[m][0] < key) lo = m + 1; else hi = m - 1; }
    return 0;
}
static u32 cp932_to_w(const u8 *s, u32 n, u16 *out, u32 cap) {
    u32 o = 0;
    for (u32 i = 0; i < n && o < cap; i++) {
        u8 c = s[i];
        if (c < 0x80) out[o++] = c;
        else if (c >= 0xA1 && c <= 0xDF) out[o++] = 0xFF61 + (c - 0xA1);          // half-width katakana
        else if (((c >= 0x81 && c <= 0x9F) || (c >= 0xE0 && c <= 0xFC)) && i + 1 < n) {
            u16 u = cp932_lookup(cp932_fwd, CP932_N, (u16)(c << 8 | s[i + 1]));
            out[o++] = u ? u : 0x30FB; i++;
        } else out[o++] = 0x30FB;
    }
    return o;
}
static u32 w_to_cp932(const u16 *s, u32 n, u8 *out, u32 cap, char defc, int *used) {
    u32 o = 0;
    for (u32 i = 0; i < n && o < cap; i++) {
        u16 c = s[i];
        if (c < 0x80) out[o++] = (u8)c;
        else if (c >= 0xFF61 && c <= 0xFF9F) out[o++] = (u8)(0xA1 + (c - 0xFF61));
        else {
            u16 j = cp932_lookup(cp932_rev, CP932_REV_N, c);
            if (j && o + 2 <= cap) { out[o++] = j >> 8; out[o++] = j & 0xff; }
            else if (j) break;
            else { out[o++] = defc; if (used) *used = 1; }
        }
    }
    return o;
}
// multibyte -> UTF-16 into a host buffer; returns unit count
static u32 mb_to_w(u32 cp, const u8 *s, u32 n, u16 *out, u32 cap) {
    cp = norm_cp(cp);
    u32 o = 0;
    if (cp == CP_UTF8) {
        for (u32 i = 0; i < n && o < cap;) {
            u32 c = s[i], len = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 0;
            if (!len || i + len > n) { out[o++] = 0xFFFD; i++; continue; }
            if (len > 1) { c &= 0x3F >> (len - 1); for (u32 k = 1; k < len; k++) c = c << 6 | (s[i + k] & 63); }
            i += len;
            if (c >= 0x10000 && o + 1 < cap) { c -= 0x10000; out[o++] = 0xD800 | c >> 10; out[o++] = 0xDC00 | (c & 0x3FF); }
            else out[o++] = c;
        }
        return o;
    }
    if (cp == 1252 || cp == 437) {
        for (u32 i = 0; i < n && o < cap; i++) out[o++] = (s[i] >= 0x80 && s[i] < 0xA0) ? cp1252_hi[s[i] - 0x80] : s[i];
        return o;
    }
    if (cp != 932) { static int once; if (!once) { once = 1; LOG("code page %u not supported, treating as 932", cp); } }
    return cp932_to_w(s, n, out, cap);
}
static u32 w_to_mb(u32 cp, const u16 *s, u32 n, u8 *out, u32 cap, char defc, int *used) {
    cp = norm_cp(cp);
    u32 o = 0;
    if (cp == CP_UTF8) {
        for (u32 i = 0; i < n; i++) {
            u32 c = s[i];
            if (c >= 0xD800 && c < 0xDC00 && i + 1 < n && s[i + 1] >= 0xDC00 && s[i + 1] < 0xE000) c = 0x10000 + ((c - 0xD800) << 10) + (s[++i] - 0xDC00);
            u8 b[4]; int l;
            if (c < 0x80) { b[0] = c; l = 1; }
            else if (c < 0x800) { b[0] = 0xC0 | c >> 6; b[1] = 0x80 | (c & 63); l = 2; }
            else if (c < 0x10000) { b[0] = 0xE0 | c >> 12; b[1] = 0x80 | ((c >> 6) & 63); b[2] = 0x80 | (c & 63); l = 3; }
            else { b[0] = 0xF0 | c >> 18; b[1] = 0x80 | ((c >> 12) & 63); b[2] = 0x80 | ((c >> 6) & 63); b[3] = 0x80 | (c & 63); l = 4; }
            if (o + l > cap) break;
            memcpy(out + o, b, l); o += l;
        }
        return o;
    }
    if (cp == 1252 || cp == 437) {
        for (u32 i = 0; i < n && o < cap; i++) {
            u32 c = s[i]; int k;
            if (c < 0x80 || (c >= 0xA0 && c < 0x100)) { out[o++] = c; continue; }
            for (k = 0; k < 32 && cp1252_hi[k] != c; k++) {}
            if (k < 32) out[o++] = 0x80 + k; else { out[o++] = defc; if (used) *used = 1; }
        }
        return o;
    }
    return w_to_cp932(s, n, out, cap, defc, used);
}

HLE(kernel32, GetACP, 0) { return 1252; }
HLE(kernel32, GetOEMCP, 0) { return 437; }
HLE(kernel32, IsValidCodePage, 1) {
    switch (a[0]) { case 1252: case 932: case 65001: case 437: case 20127: case 28591: return 1; }
    return 0;
}
HLE(kernel32, GetCPInfo, 2) {
    u8 *ci = G(a[1]); memset(ci, 0, 20);
    u32 cp = norm_cp(a[0]);
    if (!(cp == 1252 || cp == 437 || cp == 932 || cp == CP_UTF8)) { set_last_error(ERROR_INVALID_PARAMETER); return 0; }
    *(u32 *)ci = cp == 932 ? 2 : cp == CP_UTF8 ? 4 : 1;   // MaxCharSize
    ci[4] = cp == 932 ? 0 : '?';                           // DefaultChar (932 uses 0x30FB)
    if (cp == 932) { ci[6] = 0x81; ci[7] = 0x9F; ci[8] = 0xE0; ci[9] = 0xFC; }   // LeadByte ranges
    return 1;
}
#define MB_ERR_INVALID_CHARS 8
HLE(kernel32, MultiByteToWideChar, 6) {
    const u8 *src = G(a[2]); i32 n = a[3];
    if (n < 0) n = strlen((const char *)src) + 1;
    u16 *tmp = malloc((n + 1) * 2 + 16);
    u32 r = mb_to_w(a[0], src, n, tmp, n + 1);
    if (a[5]) {
        if (r > a[5]) { free(tmp); set_last_error(ERROR_INSUFFICIENT_BUFFER); return 0; }
        memcpy(G(a[4]), tmp, r * 2);
    }
    free(tmp);
    return r;
}
HLE(kernel32, WideCharToMultiByte, 8) {
    const u16 *src = G(a[2]); i32 n = a[3];
    if (n < 0) n = wstrlen(src) + 1;
    u8 *tmp = malloc(n * 4 + 16); int used = 0;
    char defc = a[6] ? GS(a[6])[0] : '?';
    u32 r = w_to_mb(a[0], src, n, tmp, n * 4 + 16, defc, &used);
    if (a[7]) GU32(a[7]) = used;
    if (a[5]) {
        if (r > a[5]) { free(tmp); set_last_error(ERROR_INSUFFICIENT_BUFFER); return 0; }
        memcpy(G(a[4]), tmp, r);
    }
    free(tmp);
    return r;
}

// ---- string classification / mapping (locale-neutral) ------------------------------------------
HLE(kernel32, GetStringTypeW, 4) {
    const u16 *s = G(a[1]); i32 n = a[2]; u16 *o = G(a[3]);
    if (n < 0) n = wstrlen(s) + 1;
    for (i32 i = 0; i < n; i++) {
        u32 c = s[i], t = 0;
        if (a[0] == 1) {   // CT_CTYPE1
            if (c < 0x80) {
                if (c >= 'A' && c <= 'Z') t |= 0x1 | 0x100;
                if (c >= 'a' && c <= 'z') t |= 0x2 | 0x100;
                if (c >= '0' && c <= '9') t |= 0x4;
                if ((c >= 9 && c <= 13) || c == ' ') t |= 0x8;
                if (c == ' ' || c == '\t') t |= 0x40;
                if (c < 0x20 || c == 0x7F) t |= 0x20;
                if (c > 0x20 && c < 0x7F && !(t & 0x104)) t |= 0x10;
                if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')) t |= 0x80;
            } else {
                if (iswupper(c)) t |= 0x1 | 0x100; else if (iswlower(c)) t |= 0x2 | 0x100;
                else if (c >= 0xA0) t |= (c == 0xA0 || c == 0x3000) ? 0x48 : (c < 0xC0 ? 0x10 : 0x100);
                else t |= 0x20;
            }
            if (c) t |= 0x200;   // C1_DEFINED
        } else if (a[0] == 2) t = c < 0x80 ? 0 : 1;   // CT_CTYPE2: crude bidi class
        o[i] = t;
    }
    return 1;
}
static u32 wcase(u32 c, int up) {
    if (c < 0x80) return up ? (c >= 'a' && c <= 'z' ? c - 32 : c) : (c >= 'A' && c <= 'Z' ? c + 32 : c);
    return up ? towupper(c) : towlower(c);
}
#define LCMAP_LOWERCASE 0x100
#define LCMAP_UPPERCASE 0x200
HLE(kernel32, LCMapStringW, 6) {
    const u16 *s = G(a[2]); i32 n = a[3];
    if (n < 0) n = wstrlen(s) + 1;
    if (a[1] & 0x400) {   // LCMAP_SORTKEY: bytes, big-endian code units + terminator
        u32 need = n * 2 + 1;
        if (!a[5]) return need;
        if (need > a[5]) { set_last_error(ERROR_INSUFFICIENT_BUFFER); return 0; }
        u8 *d = G(a[4]); for (i32 i = 0; i < n; i++) { u16 c = wcase(s[i], 1); d[2 * i] = c >> 8; d[2 * i + 1] = c; }
        d[n * 2] = 0; return need;
    }
    if (!a[5]) return n;
    if ((u32)n > a[5]) { set_last_error(ERROR_INSUFFICIENT_BUFFER); return 0; }
    u16 *d = G(a[4]);
    for (i32 i = 0; i < n; i++)
        d[i] = (a[1] & LCMAP_UPPERCASE) ? wcase(s[i], 1) : (a[1] & LCMAP_LOWERCASE) ? wcase(s[i], 0) : s[i];
    return n;
}
HLE(kernel32, CompareStringW, 6) {
    const u16 *s1 = G(a[2]), *s2 = G(a[4]); i32 n1 = a[3], n2 = a[5];
    if (n1 < 0) n1 = wstrlen(s1);
    if (n2 < 0) n2 = wstrlen(s2);
    for (i32 i = 0; i < n1 && i < n2; i++) {
        u32 c1 = s1[i], c2 = s2[i];
        if (a[1] & 1) { c1 = wcase(c1, 0); c2 = wcase(c2, 0); }   // NORM_IGNORECASE
        if (c1 != c2) return c1 < c2 ? 1 : 3;
    }
    return n1 == n2 ? 2 : n1 < n2 ? 1 : 3;
}

// ---- time -------------------------------------------------------------------------------------
typedef struct { u16 wYear, wMonth, wDayOfWeek, wDay, wHour, wMinute, wSecond, wMilliseconds; } SYSTEMTIME32;
static void tm_to_st(const struct tm *t, u32 ms, SYSTEMTIME32 *st) {
    st->wYear = t->tm_year + 1900; st->wMonth = t->tm_mon + 1; st->wDayOfWeek = t->tm_wday; st->wDay = t->tm_mday;
    st->wHour = t->tm_hour; st->wMinute = t->tm_min; st->wSecond = t->tm_sec; st->wMilliseconds = ms;
}
HLE(kernel32, GetLocalTime, 1) {
    struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts);
    struct tm t; localtime_r(&ts.tv_sec, &t);
    tm_to_st(&t, ts.tv_nsec / 1000000, G(a[0]));
    return 0;
}
#ifdef __SWITCH__
static i32 utc_offset_min(void) { return 0; }   // TODO(switch): query the system time zone via libnx
#else
static i32 utc_offset_min(void) { time_t now = time(NULL); struct tm t; localtime_r(&now, &t); return t.tm_gmtoff / 60; }
#endif
HLE(kernel32, GetTimeZoneInformation, 1) {
    // Report the current offset as a fixed standard bias (no DST rules): TIME_ZONE_ID_UNKNOWN.
    u8 *tz = G(a[0]); memset(tz, 0, 172);
    *(i32 *)tz = -utc_offset_min();
    const char *nm = "Local"; u16 *sn = (u16 *)(tz + 4), *dn = (u16 *)(tz + 88);
    for (int i = 0; nm[i]; i++) sn[i] = dn[i] = nm[i];
    return 0;
}
HLE(kernel32, FileTimeToLocalFileTime, 2) {
    *(u64 *)G(a[1]) = *(u64 *)G(a[0]) + (i64)utc_offset_min() * 60 * 10000000ll;
    return 1;
}
HLE(kernel32, FileTimeToSystemTime, 2) {
    u64 ft = *(u64 *)G(a[0]);
    time_t secs = (time_t)(ft / 10000000ull - 11644473600ull);
    struct tm t; gmtime_r(&secs, &t);
    tm_to_st(&t, (ft / 10000) % 1000, G(a[1]));
    return 1;
}
// Used only by the CRT's strftime-family; formats are fixed (en-US short date / 24h time).
static u32 put_wstr(const char *s, u32 dst, u32 cap) {
    u32 n = strlen(s) + 1;
    if (!cap) return n;
    if (n > cap) { set_last_error(ERROR_INSUFFICIENT_BUFFER); return 0; }
    u16 *d = G(dst); for (u32 i = 0; i < n; i++) d[i] = (u8)s[i];
    return n;
}
static void cur_or_given(u32 gst, SYSTEMTIME32 *st) {
    if (gst) { *st = *(SYSTEMTIME32 *)G(gst); return; }
    struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts); struct tm t; localtime_r(&ts.tv_sec, &t); tm_to_st(&t, 0, st);
}
HLE(kernel32, GetDateFormatW, 6) {
    SYSTEMTIME32 st; cur_or_given(a[2], &st);
    char b[64]; snprintf(b, sizeof b, "%u/%u/%04u", st.wMonth, st.wDay, st.wYear);
    return put_wstr(b, a[4], a[5]);
}
HLE(kernel32, GetTimeFormatW, 6) {
    SYSTEMTIME32 st; cur_or_given(a[2], &st);
    char b[64]; snprintf(b, sizeof b, "%02u:%02u:%02u", st.wHour, st.wMinute, st.wSecond);
    return put_wstr(b, a[4], a[5]);
}

// ---- environment: empty block, setters accepted and ignored -------------------------------------
HLE(kernel32, GetEnvironmentStringsW, 0) { return GA(galloc(4)); }
HLE(kernel32, FreeEnvironmentStringsW, 1) { gfree(G(a[0])); return 1; }
HLE(kernel32, SetEnvironmentVariableA, 2) { return 1; }
HLE(kernel32, SetEnvironmentVariableW, 2) { return 1; }

// ---- SEH --------------------------------------------------------------------------------------
HLE(kernel32, RtlUnwind, 4) {
    DIE("RtlUnwind(frame=%08x ip=%08x rec=%08x) from %08x: SEH unwinding is not supported", a[0], a[1], a[2], a[-1]);
}

void cp932_to_utf8(const char *in, char *out, size_t outsz) {
    static __thread u16 w[2048];
    u32 wn = cp932_to_w((const u8 *)in, strlen(in), w, 2048);
    size_t n = w_to_mb(CP_UTF8, w, wn, (u8 *)out, outsz - 1, '?', NULL);
    out[n] = 0;
}
