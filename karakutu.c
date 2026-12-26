/* KaraKutu - ani kapanmalar icin olcum kaydedici (Windows 10/11 x64)
 *
 * Her saniye bir satir yazar ve satiri diske bosaltir (FlushFileBuffers).
 * Surucu yuklemez, aga baglanmaz.
 *
 * Kaynaklar:
 *   GPU          -> nvml.dll (NVIDIA surucusuyle gelir)
 *   CPU sicaklik, voltaj -> ASUS BIOS arayuzu (WMI), HWiNFO64 ya da MSI Afterburner
 *   Yuk, RAM     -> Windows
 *
 * Tek exe, uc gorev:
 *   --servis : Windows hizmeti; acilista baslar, olcup yazar (ProgramData\\KaraKutu)
 *   --tepsi  : oturum acilinca tepside bekleyen arayuz
 *   (bos)    : arayuzu acar; hizmet kurulu degilse kurmayi onerir
 *
 * Derleme: derle.bat
 */
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define _WIN32_WINNT 0x0A00
#define COBJMACROS
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <pdh.h>
#include <winevt.h>
#include <winsvc.h>
#include <sddl.h>
#include <aclapi.h>
#include <shobjidl.h>
#include <gdiplus.h>
#include <wbemcli.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <math.h>

#define APP        L"KaraKutu"
#define RUNKEY     L"Software\\Microsoft\\Windows\\CurrentVersion\\Run"
#define SVC        L"KaraKutu"
#define WM_TRAY    (WM_APP + 1)
#define WM_SHOWUI  (WM_APP + 2)
#define KEEP_DAYS  7
#define TAIL_ROWS  120

/* ------------------------------------------------------------------ genel */

static WCHAR g_dir[MAX_PATH], g_log[MAX_PATH], g_pending[MAX_PATH];
static HANDLE g_file = INVALID_HANDLE_VALUE;
static CRITICAL_SECTION g_cs;
static volatile LONG g_stop = 0;

/* Hizmet 0. oturumda calistigi icin on plandaki pencereyi goremez; adi arayuz bildirir. */
/* MSI Afterburner'in paylasimli bellegi de oturuma ozeldir; onu da arayuz okuyup iletir. */
typedef struct { ULONGLONG tick; char name[128]; ULONGLONG ab_tick; float ab_temp, ab_power; } FgShare;
static FgShare *g_fg;

static long long boot_time_s(void) {
    FILETIME ft; ULARGE_INTEGER u;
    GetSystemTimeAsFileTime(&ft);
    u.LowPart = ft.dwLowDateTime; u.HighPart = ft.dwHighDateTime;
    return (long long)(u.QuadPart / 10000000ULL) - (long long)(GetTickCount64() / 1000);
}

/* Yaz ve diske indir. Uygulamanin var olma sebebi bu fonksiyon. */
static BOOL put(const char *s) {
    BOOL ok = FALSE;
    EnterCriticalSection(&g_cs);
    if (g_file != INVALID_HANDLE_VALUE) {
        DWORD n, len = (DWORD)strlen(s);
        ok = WriteFile(g_file, s, len, &n, NULL) && n == len && FlushFileBuffers(g_file);
    }
    LeaveCriticalSection(&g_cs);
    return ok;
}

static void mark(const char *tag) {
    SYSTEMTIME t; char b[128];
    GetLocalTime(&t);
    snprintf(b, sizeof b, "#%s;%04d-%02d-%02d %02d:%02d:%02d\r\n", tag,
             t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    put(b);
}

static void close_log(const char *tag) {
    mark(tag);
    EnterCriticalSection(&g_cs);
    if (g_file != INVALID_HANDLE_VALUE) CloseHandle(g_file);
    g_file = INVALID_HANDLE_VALUE;
    LeaveCriticalSection(&g_cs);
}

static void u8(const WCHAR *w, char *o, int n) {
    if (!WideCharToMultiByte(CP_UTF8, 0, w, -1, o, n, NULL, NULL)) o[0] = 0;
    for (char *p = o; *p; p++) if (*p == ';' || *p == '\r' || *p == '\n') *p = '_';
}

/* ------------------------------------------------------------------- NVML */

typedef struct { unsigned gpu, mem; } NvUtil;
typedef struct { unsigned long long total, free_, used; } NvMem;
typedef struct {
    double temp, power, limit, util, clk, memclk, fan, vram;
    unsigned long long throttle; BOOL has_throttle;
    ULONGLONG tick;
} Gpu;

static Gpu g_gpu;
static char g_gpu_name[96] = "";

static DWORD WINAPI gpu_thread(void *arg) {
    (void)arg;
    /* Yalnizca System32'den yukle; calisma klasorune birakilmis bir DLL kullanilmaz. */
    HMODULE m = LoadLibraryExW(L"nvml.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!m) return 0;
#define F(ret, name, args) ret (*name) args = (ret (*) args)(void *)GetProcAddress(m, #name)
    F(int, nvmlInit_v2, (void));
    F(int, nvmlShutdown, (void));
    F(int, nvmlDeviceGetHandleByIndex_v2, (unsigned, void **));
    F(int, nvmlDeviceGetName, (void *, char *, unsigned));
    F(int, nvmlDeviceGetTemperature, (void *, int, unsigned *));
    F(int, nvmlDeviceGetPowerUsage, (void *, unsigned *));
    F(int, nvmlDeviceGetEnforcedPowerLimit, (void *, unsigned *));
    F(int, nvmlDeviceGetUtilizationRates, (void *, NvUtil *));
    F(int, nvmlDeviceGetClockInfo, (void *, int, unsigned *));
    F(int, nvmlDeviceGetFanSpeed, (void *, unsigned *));
    F(int, nvmlDeviceGetMemoryInfo, (void *, NvMem *));
    F(int, nvmlDeviceGetCurrentClocksThrottleReasons, (void *, unsigned long long *));
#undef F
    if (!nvmlInit_v2 || !nvmlShutdown || !nvmlDeviceGetHandleByIndex_v2 || !nvmlDeviceGetTemperature) return 0;

    void *dev = NULL; BOOL up = FALSE;
    while (!g_stop) {
        if (!up) {
            if (nvmlInit_v2() == 0) {
                if (nvmlDeviceGetHandleByIndex_v2(0, &dev) == 0) {
                    up = TRUE;
                    if (nvmlDeviceGetName) nvmlDeviceGetName(dev, g_gpu_name, sizeof g_gpu_name);
                } else nvmlShutdown();
            }
            if (!up) { Sleep(5000); continue; }
        }
        Gpu g; unsigned v; NvUtil ut; NvMem mm; unsigned long long th;
        g.temp = g.power = g.limit = g.util = g.clk = g.memclk = g.fan = g.vram = NAN;
        g.throttle = 0; g.has_throttle = FALSE;
        if (nvmlDeviceGetTemperature(dev, 0, &v) != 0) {   /* surucu sifirlandi / uykudan donus */
            nvmlShutdown(); up = FALSE; Sleep(1000); continue;
        }
        g.temp = v;
        if (nvmlDeviceGetPowerUsage && !nvmlDeviceGetPowerUsage(dev, &v)) g.power = v / 1000.0;
        if (nvmlDeviceGetEnforcedPowerLimit && !nvmlDeviceGetEnforcedPowerLimit(dev, &v)) g.limit = v / 1000.0;
        if (nvmlDeviceGetUtilizationRates && !nvmlDeviceGetUtilizationRates(dev, &ut)) g.util = ut.gpu;
        if (nvmlDeviceGetClockInfo && !nvmlDeviceGetClockInfo(dev, 0, &v)) g.clk = v;
        if (nvmlDeviceGetClockInfo && !nvmlDeviceGetClockInfo(dev, 2, &v)) g.memclk = v;
        if (nvmlDeviceGetFanSpeed && !nvmlDeviceGetFanSpeed(dev, &v)) g.fan = v;
        if (nvmlDeviceGetMemoryInfo && !nvmlDeviceGetMemoryInfo(dev, &mm)) g.vram = mm.used / 1048576.0;
        if (nvmlDeviceGetCurrentClocksThrottleReasons && !nvmlDeviceGetCurrentClocksThrottleReasons(dev, &th)) {
            g.throttle = th; g.has_throttle = TRUE;
        }
        g.tick = GetTickCount64();
        EnterCriticalSection(&g_cs); g_gpu = g; LeaveCriticalSection(&g_cs);
        Sleep(1000);
    }
    if (up) nvmlShutdown();
    return 0;
}

/* ----------------------------------------------------------------- HWiNFO */

#pragma pack(push, 1)
typedef struct {
    DWORD sig, ver, rev; long long poll;
    DWORD sen_off, sen_size, sen_n, rd_off, rd_size, rd_n;
} HwHead;
typedef struct {
    DWORD type, sensor, id;
    char orig[128], user[128], unit[16];
    double val, min, max, avg;
} HwRead;
#pragma pack(pop)

enum { H_CPUT, H_CPUW, H_VCORE, H_V12, H_V5, H_V33, H_VRM, H_RAMT, H_GHOT, H_GMEM, H_G12V, H_WHEA, H_N };
static const char *H_COL[H_N] = {
    "cpu_sicaklik_C", "cpu_guc_W", "cpu_vcore_V", "anakart_12V", "anakart_5V", "anakart_3V3",
    "vrm_sicaklik_C", "ram_sicaklik_C", "gpu_hotspot_C", "gpu_bellek_C", "gpu_12V_giris", "whea_hata"
};
/* type: 1 sicaklik, 2 voltaj, 5 guc, 8 diger. Oncelik sirasi soldan saga. */
static const struct { int type; const char *names[6]; } H_MAP[H_N] = {
    {1, {"CPU (Tctl/Tdie)", "CPU (Tctl)", "CPU Die (average)", "CPU Package", "CPU", NULL}},
    {5, {"CPU Package Power", "CPU PPT", NULL}},
    {2, {"CPU Core Voltage (SVI3 TFN)", "CPU Core Voltage (SVI2 TFN)", "Vcore", "CPU Core Voltage", NULL}},
    {2, {"+12V", "12V", NULL}},
    {2, {"+5V", "5V", NULL}},
    {2, {"+3.3V", "3VCC", "3.3V", NULL}},
    {1, {"VRM MOS", "VRM", "CPU VDDCR_VDD VRM (SVI3 TFN)", "MOS", NULL}},
    {1, {"SPD Hub Temperature", "DIMM Temperature", NULL}},
    {1, {"GPU Hot Spot Temperature", NULL}},
    {1, {"GPU Memory Junction Temperature", NULL}},
    {2, {"GPU 16-pin HVPWR Voltage", "GPU 8-pin #1 Input Voltage", "GPU PCIe +12V Input Voltage", NULL}},
    {8, {"Total Errors", NULL}},
};

/* 0: HWiNFO yok, 1: taze, 2: veri var ama guncellenmiyor */
static int hwinfo_read(double out[H_N], BOOL dump) {
    int state = 0;
    for (int i = 0; i < H_N; i++) out[i] = NAN;
    HANDLE map = OpenFileMappingW(FILE_MAP_READ, FALSE, L"Global\\HWiNFO_SENS_SM2");
    if (!map) return 0;
    const BYTE *p = MapViewOfFile(map, FILE_MAP_READ, 0, 0, 0);
    if (!p) { CloseHandle(map); return 0; }
    HANDLE mtx = OpenMutexW(SYNCHRONIZE, FALSE, L"Global\\HWiNFO_SM2_MUTEX");
    DWORD w = mtx ? WaitForSingleObject(mtx, 200) : WAIT_TIMEOUT;

    MEMORY_BASIC_INFORMATION mbi;
    SIZE_T size = VirtualQuery(p, &mbi, sizeof mbi) ? mbi.RegionSize : 0;
    HwHead h; memset(&h, 0, sizeof h);
    if (size >= sizeof h) memcpy(&h, p, sizeof h);
    if (h.sig == 0x53695748 /* "HWiS" */ && h.rd_size >= sizeof(HwRead) && h.rd_n < 20000 &&
        (unsigned long long)h.rd_off + (unsigned long long)h.rd_size * h.rd_n <= size) {
        FILETIME ft; ULARGE_INTEGER u; GetSystemTimeAsFileTime(&ft);
        u.LowPart = ft.dwLowDateTime; u.HighPart = ft.dwHighDateTime;
        long long now = (long long)(u.QuadPart / 10000000ULL) - 11644473600LL;
        state = llabs(now - h.poll) <= 15 ? 1 : 2;
        int best[H_N]; for (int i = 0; i < H_N; i++) best[i] = 99;
        FILE *d = NULL;
        if (dump) {
            WCHAR f[MAX_PATH]; swprintf(f, MAX_PATH, L"%ls\\sensorler.txt", g_dir);
            d = _wfopen(f, L"wb");
            if (d) fprintf(d, "HWiNFO'nun verdigi butun sensorler (tur;ad;deger;birim)\r\n");
        }
        for (DWORD i = 0; i < h.rd_n; i++) {
            HwRead r; memcpy(&r, p + h.rd_off + (SIZE_T)i * h.rd_size, sizeof r);
            r.orig[127] = 0; r.unit[15] = 0;
            if (d) fprintf(d, "%lu;%s;%.3f;%s\r\n", (unsigned long)r.type, r.orig, r.val, r.unit);
            if (state != 1) continue;
            for (int k = 0; k < H_N; k++) {
                if ((int)r.type != H_MAP[k].type) continue;
                for (int j = 0; H_MAP[k].names[j]; j++) {
                    if (strcmp(r.orig, H_MAP[k].names[j])) continue;
                    if (j < best[k]) { best[k] = j; out[k] = r.val; }
                    /* birden fazla RAM modulu: en sicagi */
                    else if (j == best[k] && k == H_RAMT && r.val > out[k]) out[k] = r.val;
                    break;
                }
            }
        }
        if (d) fclose(d);
    }
    if (mtx) {
        if (w == WAIT_OBJECT_0 || w == WAIT_ABANDONED) ReleaseMutex(mtx);
        CloseHandle(mtx);
    }
    UnmapViewOfFile(p); CloseHandle(map);
    return state;
}

/* ----------------------------------------------- ASUS anakart (surucusuz) */
/* BIOS'un root\\wmi:ASUSManagement arayuzunden Super I/O yongasi okunur. Yalnizca iki OKUMA
 * metodu cagrilir: fun19 (RSIO, yonga kimligi) ve fun21 (RHWM, sensor yazmaci).
 * Yazmac adresleri: Linux drivers/hwmon/nct6775. Voltaj bolucileri: LibreHardwareMonitor,
 * PRIME B650-PLUS (NCT6799D). */
typedef struct { double temp, vcore, v5, v33, v12; ULONGLONG tick; } Bios;
static Bios g_bios;

typedef struct { IWbemServices *svc; IWbemClassObject *cls; BSTR path; } Asus;

static int asus_read(Asus *a, const WCHAR *method, const WCHAR *n1, BYTE v1, const WCHAR *n2, BYTE v2, HRESULT *err) {
    IWbemClassObject *sig = NULL, *in = NULL, *out = NULL; int res = -1; BSTR m = SysAllocString(method);
    HRESULT hr = IWbemClassObject_GetMethod(a->cls, method, 0, &sig, NULL);
    if (SUCCEEDED(hr) && !sig) hr = E_FAIL;
    if (SUCCEEDED(hr)) hr = IWbemClassObject_SpawnInstance(sig, 0, &in);
    if (SUCCEEDED(hr)) {
        VARIANT v; VariantInit(&v); v.vt = VT_UI1;
        v.bVal = v1; hr = IWbemClassObject_Put(in, n1, 0, &v, 0);
        v.bVal = v2; if (SUCCEEDED(hr)) hr = IWbemClassObject_Put(in, n2, 0, &v, 0);
    }
    if (SUCCEEDED(hr)) hr = IWbemServices_ExecMethod(a->svc, a->path, m, 0, NULL, in, &out, NULL);
    if (SUCCEEDED(hr) && out) {
        VARIANT v; VariantInit(&v); hr = IWbemClassObject_Get(out, L"Data", 0, &v, NULL, NULL);
        if (SUCCEEDED(hr) && SUCCEEDED(VariantChangeType(&v, &v, 0, VT_I4))) res = v.lVal & 0xFF;
        VariantClear(&v);
    }
    if (out) IWbemClassObject_Release(out);
    if (in) IWbemClassObject_Release(in);
    if (sig) IWbemClassObject_Release(sig);
    SysFreeString(m); if (err) *err = hr; return res;
}
static int hwm(Asus *a, int reg) { return asus_read(a, L"asio_hw_fun21", L"Bank", (BYTE)(reg >> 8), L"Index", (BYTE)reg, NULL); }

/* which: ayni siniftan kacinci ornek (yeni kartlarda birden fazla olabiliyor) */
static BOOL asus_open(Asus *a, int which, HRESULT *hr) {
    IWbemLocator *loc = NULL; IEnumWbemClassObject *en = NULL; IWbemClassObject *ob = NULL; ULONG n = 0;
    BSTR ns = SysAllocString(L"ROOT\\WMI"), cn = SysAllocString(L"ASUSManagement");
    *hr = CoCreateInstance(&CLSID_WbemLocator, NULL, CLSCTX_INPROC_SERVER, &IID_IWbemLocator, (void **)&loc);
    if (SUCCEEDED(*hr)) *hr = IWbemLocator_ConnectServer(loc, ns, NULL, NULL, NULL, WBEM_FLAG_CONNECT_USE_MAX_WAIT, NULL, NULL, &a->svc);
    if (SUCCEEDED(*hr)) *hr = CoSetProxyBlanket((IUnknown *)a->svc, RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, NULL, RPC_C_AUTHN_LEVEL_CALL, RPC_C_IMP_LEVEL_IMPERSONATE, NULL, EOAC_NONE);
    if (SUCCEEDED(*hr)) *hr = IWbemServices_GetObject(a->svc, cn, 0, NULL, &a->cls, NULL);
    if (SUCCEEDED(*hr)) *hr = IWbemServices_CreateInstanceEnum(a->svc, cn, WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY, NULL, &en);
    if (SUCCEEDED(*hr)) {
        CoSetProxyBlanket((IUnknown *)en, RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, NULL, RPC_C_AUTHN_LEVEL_CALL, RPC_C_IMP_LEVEL_IMPERSONATE, NULL, EOAC_NONE);
        for (int i = 0; i <= which; i++) {
            if (ob) { IWbemClassObject_Release(ob); ob = NULL; }
            *hr = IEnumWbemClassObject_Next(en, 10000, 1, &ob, &n);
            if (*hr != S_OK || !n) break;
        }
        if (*hr == S_OK && n) {
            VARIANT v; VariantInit(&v); *hr = IWbemClassObject_Get(ob, L"__RELPATH", 0, &v, NULL, NULL);
            if (SUCCEEDED(*hr) && v.vt == VT_BSTR) a->path = SysAllocString(v.bstrVal);
            VariantClear(&v); IWbemClassObject_Release(ob);
        } else if (SUCCEEDED(*hr)) *hr = WBEM_E_NOT_FOUND;
        IEnumWbemClassObject_Release(en);
    }
    if (loc) IWbemLocator_Release(loc);
    SysFreeString(ns); SysFreeString(cn);
    if (a->path) return TRUE;
    if (a->cls) IWbemClassObject_Release(a->cls);
    if (a->svc) IWbemServices_Release(a->svc);
    memset(a, 0, sizeof *a); return FALSE;
}

static void asus_close(Asus *a) {
    if (a->path) SysFreeString(a->path);
    if (a->cls) IWbemClassObject_Release(a->cls);
    if (a->svc) IWbemServices_Release(a->svc);
    memset(a, 0, sizeof *a);
}

static double within(double v, double lo, double hi) { return v >= lo && v <= hi ? v : NAN; }
static void bios_decode(int ti, int tf, int c, int v5, int v33, int v12, Bios *b) {
    b->temp = ti < 0 || tf < 0 ? NAN : within(ti + (tf >> 5) * 0.125, 5, 120);
    b->vcore = c < 0 ? NAN : within(c * 0.008, 0.2, 1.8);
    b->v5 = v5 < 0 ? NAN : within(v5 * 0.008 * 5, 4, 6);
    b->v33 = v33 < 0 ? NAN : within(v33 * 0.008 * 2, 2.6, 4);
    b->v12 = v12 < 0 ? NAN : within(v12 * 0.008 * 12, 9, 15);
}

static void diag(const char *fmt, ...) {
    WCHAR p[MAX_PATH]; swprintf(p, MAX_PATH, L"%ls\\anakart.txt", g_dir);
    FILE *f = _wfopen(p, L"ab"); if (!f) return;
    va_list a; va_start(a, fmt); vfprintf(f, fmt, a); va_end(a); fputs("\r\n", f); fclose(f);
}

static DWORD WINAPI bios_thread(void *arg) {
    (void)arg;
    WCHAR p[MAX_PATH]; swprintf(p, MAX_PATH, L"%ls\\anakart.txt", g_dir); DeleteFileW(p);
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    CoInitializeSecurity(NULL, -1, NULL, NULL, RPC_C_AUTHN_LEVEL_DEFAULT, RPC_C_IMP_LEVEL_IMPERSONATE, NULL, EOAC_NONE, NULL);
    /* Diger izleme programlariyla ayni anda yongaya girmemek icin yaygin ortak kilit */
    HANDLE lk = OpenMutexW(SYNCHRONIZE | MUTEX_MODIFY_STATE, FALSE, L"Global\\Access_ISABUS.HTP.Method");
    if (!lk) lk = CreateMutexW(NULL, FALSE, L"Global\\Access_ISABUS.HTP.Method");
    Asus a; memset(&a, 0, sizeof a); HRESULT hr = 0; int which = -1, tries = 0, dumps = 0, bad = 0;
    while (!g_stop && which < 0) {   /* dogru ornegi bul */
        int seen = 0;
        for (int k = 0; k < 8 && which < 0 && !g_stop; k++) {
            if (!asus_open(&a, k, &hr)) { diag("Ornek %d yok: 0x%08lX", k, (unsigned long)hr); break; }
            seen++;
            char nm[300]; u8(a.path, nm, sizeof nm); diag("Ornek %d: %s", k, nm);
            DWORD w = lk ? WaitForSingleObject(lk, 2000) : WAIT_OBJECT_0;
            if (w != WAIT_OBJECT_0 && w != WAIT_ABANDONED) { diag("  kilit alinamadi"); asus_close(&a); continue; }
            static const BYTE ld[] = {0x00, 0x0B}; int id = 0;
            for (int q = 0; q < 2; q++) {
                int h = asus_read(&a, L"asio_hw_fun19", L"Index", 0x20, L"LDN", ld[q], &hr), l = asus_read(&a, L"asio_hw_fun19", L"Index", 0x21, L"LDN", ld[q], &hr);
                diag("  kimlik LDN %02X: %d/%d (hr 0x%08lX)", ld[q], h, l, (unsigned long)hr);
                if (h > 0 && l >= 0 && !id) id = h << 8 | l;
            }
            int v[8]; static const int rg[8] = {0x409, 0x40A, 0x480, 0x481, 0x483, 0x484, 0x490, 0x04F};
            for (int q = 0; q < 8; q++) v[q] = hwm(&a, rg[q]);
            if (lk) ReleaseMutex(lk);
            Bios b; bios_decode(v[0], v[1], v[2], v[3], v[4], v[5], &b);
            diag("  ham: 409=%d 40A=%d 480=%d 481=%d 483=%d 484=%d 490=%d 4F=%d -> %.1fC %.3fV %.2fV %.2fV %.2fV",
                 v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], b.temp, b.vcore, b.v5, b.v33, b.v12);
            int m = id & 0xFFF8; BOOL chip = m == 0xD420 || m == 0xD450 || m == 0xD428 || m == 0xD800; /* NCT6796/6797/6798/6799 */
            /* Kimlik okunamiyorsa ancak uc besleme hatti birden dogru cikarsa kabul et. */
            BOOL rails = b.v33 > 3.1 && b.v33 < 3.55 && b.v5 > 4.7 && b.v5 < 5.35 && b.v12 > 11.2 && b.v12 < 12.8;
            if (chip || (!id && rails)) { which = k; diag("  secildi (%s)", chip ? "yonga taniniyor" : "voltajlar tutarli"); }
            else { diag("  uygun degil"); asus_close(&a); }
        }
        if (which >= 0) break;
        if (seen || ++tries >= 10) { diag("Anakart sensoru bulunamadi."); break; }
        for (int i = 0; i < 30 && !g_stop; i++) Sleep(1000);
    }
    while (!g_stop && which >= 0) {
        if (!a.path && !asus_open(&a, which, &hr)) { for (int i = 0; i < 30 && !g_stop; i++) Sleep(1000); continue; }
        DWORD w = lk ? WaitForSingleObject(lk, 500) : WAIT_OBJECT_0;
        if (w != WAIT_OBJECT_0 && w != WAIT_ABANDONED) { Sleep(500); continue; }
        int ti = hwm(&a, 0x409), tf = hwm(&a, 0x40A), c = hwm(&a, 0x480), v5 = hwm(&a, 0x481), v33 = hwm(&a, 0x483), v12 = hwm(&a, 0x484);
        if (lk) ReleaseMutex(lk);
        Bios b; bios_decode(ti, tf, c, v5, v33, v12, &b); b.tick = GetTickCount64();
        if (dumps < 5) { dumps++; diag("ham: T=%d/%d vcore=%d 5V=%d 3V3=%d 12V=%d -> %.1fC %.3fV %.2fV %.2fV %.2fV", ti, tf, c, v5, v33, v12, b.temp, b.vcore, b.v5, b.v33, b.v12); }
        EnterCriticalSection(&g_cs); g_bios = b; LeaveCriticalSection(&g_cs);
        if (ti < 0 && ++bad >= 10) {   /* baglanti koptu: bastan ac */
            bad = 0; diag("Okuma kesildi, yeniden baglaniliyor.");
            asus_close(&a);
            for (int i = 0; i < 30 && !g_stop; i++) Sleep(1000);
        } else if (ti >= 0) bad = 0;
        Sleep(1000);
    }
    return 0;
}

/* --------------------------------------------------------------- surecler */
/* Hicbir surece handle acmaz: anti-cheat'leri rahatsiz etmemek icin tek liste cagrisi. */

typedef struct { USHORT Length, Max; WCHAR *Buffer; } UStr;
typedef struct {
    ULONG Next, Threads; LONGLONG WsPriv; ULONG Hard, High; ULONGLONG Cycle;
    LONGLONG Create, User, Kernel; UStr Name; LONG Prio; HANDLE Pid;
} ProcInfo;
typedef LONG (WINAPI *NtQSI)(int, void *, ULONG, ULONG *);
typedef struct { DWORD pid; LONGLONG t; } PT;

static void procs(char *top, int topn, double *top_pct, double interval, int cpus) {
    static NtQSI q; static BYTE *buf; static ULONG cap = 1 << 20;
    static PT *prev; static int nprev;
    top[0] = 0; *top_pct = NAN;
    if (!q) q = (NtQSI)(void *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQuerySystemInformation");
    if (!q) return;
    if (!buf) buf = malloc(cap);
    ULONG need = 0; LONG st = -1;
    for (int i = 0; i < 4 && buf; i++) {
        st = q(5, buf, cap, &need);
        if (st != (LONG)0xC0000004) break;
        free(buf); cap = (need > cap ? need : cap) + (1 << 18); buf = malloc(cap);
    }
    if (!buf || st < 0) return;
    int n = 0; for (BYTE *p = buf;;) { n++; ULONG x = ((ProcInfo *)p)->Next; if (!x) break; p += x; }
    PT *cur = malloc(sizeof(PT) * n); if (!cur) return;
    LONGLONG best = 0; WCHAR name[260]; int k = 0;
    for (BYTE *p = buf;;) {
        ProcInfo *i = (ProcInfo *)p; DWORD pid = (DWORD)(ULONG_PTR)i->Pid;
        LONGLONG t = i->User + i->Kernel; cur[k].pid = pid; cur[k].t = t; k++;
        if (pid && i->Name.Buffer) {
            int L = i->Name.Length / 2; if (L > 259) L = 259;
            LONGLONG d = 0;
            for (int j = 0; j < nprev; j++) if (prev[j].pid == pid) { d = t - prev[j].t; break; }
            if (d > best) { best = d; memcpy(name, i->Name.Buffer, L * 2); name[L] = 0; u8(name, top, topn); }
        }
        if (!i->Next) break;
        p += i->Next;
    }
    if (best > 0 && interval > 0) *top_pct = best / 1e7 / interval / cpus * 100.0;
    free(prev); prev = cur; nprev = n;
}

/* ----------------------------------------------------------------- kayit */

static void add(char *b, size_t n, const char *fmt, double v) {
    size_t l = strlen(b); char t[48] = "";
    if (!isnan(v)) snprintf(t, sizeof t, fmt, v);
    for (char *p = t; *p; p++) if (*p == '.') *p = ',';   /* Turkce Excel */
    snprintf(b + l, n - l, ";%s", t);
}

static BOOL open_log(void) {
    SYSTEMTIME t; GetLocalTime(&t);
    swprintf(g_log, MAX_PATH, L"%ls\\kayit-%04d%02d%02d-%02d%02d%02d.csv", g_dir,
             t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    HANDLE f = CreateFileW(g_log, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_NEW,
                           FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, NULL);
    if (f == INVALID_HANDLE_VALUE) return FALSE;
    g_file = f;
    char b[1024];
    snprintf(b, sizeof b, "\xEF\xBB\xBF#BOOT;%lld\r\nzaman;acik_sn;cpu_yuk_pct;cpu_MHz;ram_pct;"
             "gpu_sicaklik_C;gpu_guc_W;gpu_limit_W;gpu_yuk_pct;gpu_MHz;gpu_bellek_MHz;gpu_fan_pct;"
             "gpu_vram_MB;gpu_kisitlama;gpu_veri_yasi_sn;hwinfo", boot_time_s());
    for (int i = 0; i < H_N; i++) { strcat(b, ";"); strcat(b, H_COL[i]); }
    strcat(b, ";on_plan;en_cok_cpu;en_cok_cpu_pct;afterburner\r\n");
    return put(b);
}

static DWORD WINAPI log_thread(void *arg) {
    (void)arg;
    SYSTEM_INFO si; GetSystemInfo(&si);
    int cpus = (int)GetActiveProcessorCount(ALL_PROCESSOR_GROUPS); if (cpus < 1) cpus = si.dwNumberOfProcessors;
    DWORD mhz = 0, sz = sizeof mhz;
    RegGetValueW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", L"~MHz",
                 RRF_RT_REG_DWORD, NULL, &mhz, &sz);
    PDH_HQUERY q = NULL; PDH_HCOUNTER c = NULL;
    if (PdhOpenQueryW(NULL, 0, &q) == 0 &&
        PdhAddEnglishCounterW(q, L"\\Processor Information(_Total)\\% Processor Performance", 0, &c) == 0)
        PdhCollectQueryData(q);
    else c = NULL;

    FILETIME a0, b0, c0; GetSystemTimes(&a0, &b0, &c0);
    ULONGLONG next = GetTickCount64(), last = next;
    BOOL dumped = FALSE;
    while (!g_stop) {
        next += 1000;
        ULONGLONG now = GetTickCount64();
        if (now < next) Sleep((DWORD)(next - now)); else if (now - next > 3000) next = now;
        if (g_stop) break;
        now = GetTickCount64();
        double dt = (now - last) / 1000.0; last = now;

        FILETIME a, b1, c1; double load = NAN;
        if (GetSystemTimes(&a, &b1, &c1)) {
#define D(x, y) ((double)((((ULONGLONG)x.dwHighDateTime << 32) | x.dwLowDateTime) - (((ULONGLONG)y.dwHighDateTime << 32) | y.dwLowDateTime)))
            double idle = D(a, a0), tot = D(b1, b0) + D(c1, c0);
#undef D
            if (tot > 0) load = 100.0 * (1.0 - idle / tot);
            a0 = a; b0 = b1; c0 = c1;
        }
        double freq = NAN; PDH_FMT_COUNTERVALUE pv;
        if (c && PdhCollectQueryData(q) == 0 && PdhGetFormattedCounterValue(c, PDH_FMT_DOUBLE | PDH_FMT_NOCAP100, NULL, &pv) == 0 && mhz)
            freq = pv.doubleValue / 100.0 * mhz;
        MEMORYSTATUSEX ms; ms.dwLength = sizeof ms;
        double ram = GlobalMemoryStatusEx(&ms) ? (double)ms.dwMemoryLoad : NAN;

        Gpu g; EnterCriticalSection(&g_cs); g = g_gpu; LeaveCriticalSection(&g_cs);
        double age = g.tick ? (now > g.tick ? (now - g.tick) / 1000.0 : 0) : NAN;
        if (!g.tick || age > 5) { /* eski degeri canliymis gibi yazma */
            g.temp = g.power = g.limit = g.util = g.clk = g.memclk = g.fan = g.vram = NAN; g.has_throttle = FALSE;
        }
        double h[H_N]; int hs = hwinfo_read(h, FALSE);
        if (hs == 1 && !dumped) { double x[H_N]; hwinfo_read(x, TRUE); dumped = TRUE; }

        Bios bs; EnterCriticalSection(&g_cs); bs = g_bios; LeaveCriticalSection(&g_cs);
        if (bs.tick && now < bs.tick + 6000) {   /* anakart once, HWiNFO yedek */
            if (!isnan(bs.temp)) h[H_CPUT] = bs.temp;
            if (!isnan(bs.vcore)) h[H_VCORE] = bs.vcore;
            if (!isnan(bs.v12)) h[H_V12] = bs.v12;
            if (!isnan(bs.v5)) h[H_V5] = bs.v5;
            if (!isnan(bs.v33)) h[H_V33] = bs.v33;
        }
        BOOL ab = FALSE;
        if (g_fg && now - g_fg->ab_tick < 6000) {   /* son yedek: MSI Afterburner */
            double at = within(g_fg->ab_temp, 5, 120), ap = within(g_fg->ab_power, 0.1, 500);
            ab = !isnan(at) || !isnan(ap);
            if (isnan(h[H_CPUT])) h[H_CPUT] = at;
            if (isnan(h[H_CPUW])) h[H_CPUW] = ap;
        }
        char top[128], fg[128]; double tp;
        procs(top, sizeof top, &tp, dt, cpus);
        fg[0] = 0;
        if (g_fg && now - g_fg->tick < 10000) {
            memcpy(fg, g_fg->name, sizeof fg); fg[sizeof fg - 1] = 0;
            for (char *p = fg; *p; p++) if (*p == ';' || (unsigned char)*p < 32) *p = '_';
        }

        SYSTEMTIME t; GetLocalTime(&t);
        char r[2048];
        snprintf(r, sizeof r, "%04d-%02d-%02d %02d:%02d:%02d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
        add(r, sizeof r, "%.0f", now / 1000.0);
        add(r, sizeof r, "%.1f", load); add(r, sizeof r, "%.0f", freq); add(r, sizeof r, "%.0f", ram);
        add(r, sizeof r, "%.0f", g.temp); add(r, sizeof r, "%.1f", g.power); add(r, sizeof r, "%.0f", g.limit);
        add(r, sizeof r, "%.0f", g.util); add(r, sizeof r, "%.0f", g.clk); add(r, sizeof r, "%.0f", g.memclk);
        add(r, sizeof r, "%.0f", g.fan); add(r, sizeof r, "%.0f", g.vram);
        size_t l = strlen(r);
        if (g.has_throttle) snprintf(r + l, sizeof r - l, ";0x%llX", g.throttle); else strcat(r, ";");
        add(r, sizeof r, "%.1f", age);
        strcat(r, hs == 1 ? ";var" : hs == 2 ? ";donuk" : ";yok");
        for (int i = 0; i < H_N; i++) add(r, sizeof r, i == H_WHEA ? "%.0f" : (H_MAP[i].type == 2 ? "%.3f" : "%.1f"), h[i]);
        l = strlen(r); snprintf(r + l, sizeof r - l, ";%s;%s", fg, top);
        add(r, sizeof r, "%.1f", tp); strcat(r, ab ? ";var\r\n" : ";yok\r\n");
        put(r);
    }
    if (q) PdhCloseQuery(q);
    return 0;
}

/* ----------------------------------------------------------------- rapor */

#define MAXC 40
typedef struct { char *data; char **rows; int n; char *head; long long boot; char last_mark[40]; BOOL mark_after; } Log;

static BOOL load_log(const WCHAR *path, Log *L) {
    memset(L, 0, sizeof *L);
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return FALSE;
    LARGE_INTEGER s; DWORD got = 0;
    if (!GetFileSizeEx(f, &s) || s.QuadPart > 0x20000000 || !(L->data = malloc((size_t)s.QuadPart + 1))) { CloseHandle(f); return FALSE; }
    ReadFile(f, L->data, (DWORD)s.QuadPart, &got, NULL); CloseHandle(f);
    /* Guc kesilince dosya sonunda NUL ya da yarim satir kalabilir: son tam satira kadar al. */
    size_t end = strnlen(L->data, got);
    while (end && L->data[end - 1] != '\n') end--;
    L->data[end] = 0;
    int cap = 1024; L->rows = malloc(cap * sizeof(char *));
    for (char *p = L->data, *e; *p; p = e) {
        e = strchr(p, '\n'); *e++ = 0;
        size_t k = strlen(p); if (k && p[k - 1] == '\r') p[k - 1] = 0;
        if (!strncmp(p, "\xEF\xBB\xBF", 3)) p += 3;
        if (*p == '#') {
            if (!strncmp(p, "#BOOT;", 6)) L->boot = atoll(p + 6);
            else { snprintf(L->last_mark, sizeof L->last_mark, "%s", p + 1); char *c = strchr(L->last_mark, ';'); if (c) *c = 0; L->mark_after = TRUE; }
        } else if (!strncmp(p, "zaman;", 6)) L->head = p;
        else if (*p) {
            if (L->n == cap) { cap *= 2; L->rows = realloc(L->rows, cap * sizeof(char *)); }
            L->rows[L->n++] = p; L->mark_after = FALSE;
        }
    }
    return L->head != NULL;
}
static void free_log(Log *L) { free(L->rows); free(L->data); }

static int col_index(const char *head, const char *name) {
    int i = 0; size_t n = strlen(name);
    for (const char *p = head; p; i++) {
        const char *e = strchr(p, ';'); size_t l = e ? (size_t)(e - p) : strlen(p);
        if (l == n && !strncmp(p, name, n)) return i;
        p = e ? e + 1 : NULL;
    }
    return -1;
}
static void col_str(const char *row, int idx, char *o, size_t n) {
    o[0] = 0; const char *p = row;
    while (idx-- > 0 && p) { p = strchr(p, ';'); if (p) p++; }
    if (!p) return;
    size_t l = strcspn(p, ";"); if (l >= n) l = n - 1;
    memcpy(o, p, l); o[l] = 0;
}
static double col_num(const char *row, int idx) {
    char t[64]; if (idx < 0) return NAN;
    col_str(row, idx, t, sizeof t); if (!*t) return NAN;
    char *c = strchr(t, ','); if (c) *c = '.';
    return strtod(t, NULL);
}

/* En yeni Kernel-Power 41 kaydi (son 24 saat). -1: kayit yok/okunamadi */
static long long last_bugcheck(char *when, size_t n) {
    long long code = -1; when[0] = 0;
    EVT_HANDLE q = EvtQuery(NULL, L"System",
        L"*[System[Provider[@Name='Microsoft-Windows-Kernel-Power'] and EventID=41 and TimeCreated[timediff(@SystemTime) <= 86400000]]]",
        EvtQueryChannelPath | EvtQueryReverseDirection);
    if (!q) return -1;
    EVT_HANDLE e = NULL; DWORD got = 0;
    if (EvtNext(q, 1, &e, 3000, 0, &got) && got) {
        DWORD used = 0, props = 0; EvtRender(NULL, e, EvtRenderEventXml, 0, NULL, &used, &props);
        WCHAR *x = calloc(1, used + 2);
        if (x && EvtRender(NULL, e, EvtRenderEventXml, used, x, &used, &props)) {
            WCHAR *p = wcsstr(x, L"BugcheckCode"); if (p && (p = wcschr(p, L'>'))) code = _wtoi64(p + 1);
            p = wcsstr(x, L"SystemTime="); if (p) { WCHAR w[24]; wcsncpy(w, p + 12, 19); w[19] = 0; u8(w, when, (int)n); }
        }
        free(x); EvtClose(e);
    }
    EvtClose(q);
    return code;
}

/* out bossa dir icinde yeni ad uretir; doluysa ayni dosyayi yeniler */
static BOOL write_report(const WCHAR *log, const WCHAR *dir, BOOL crashed, BOOL asleep, WCHAR *out) {
    Log L; if (!load_log(log, &L)) return FALSE;
    if (!L.n) { free_log(&L); return FALSE; }
    SYSTEMTIME t; GetLocalTime(&t);
    if (!*out) swprintf(out, MAX_PATH, L"%ls\\rapor-%04d%02d%02d-%02d%02d%02d.txt", dir, t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    FILE *f = _wfopen(out, L"wb"); if (!f) { free_log(&L); return FALSE; }
    char s[256]; const char *lastrow = L.rows[L.n - 1];
    fprintf(f, "\xEF\xBB\xBFKARAKUTU RAPORU\r\n===============\r\n\r\n");
    fprintf(f, "Durum        : %s\r\n", !crashed ? "Oturum sürüyor, anlık rapor" :
            asleep ? "ANİ KAPANMA (uyku/hazırda bekletme sırasında)" : "ANİ KAPANMA (bilgisayar açıkken)");
    col_str(L.rows[0], 0, s, sizeof s); fprintf(f, "Kayıt başı   : %s\r\n", s);
    col_str(lastrow, 0, s, sizeof s);   fprintf(f, "Son ölçüm    : %s   (kapanma büyük ihtimalle bundan hemen sonra)\r\n", s);
    WCHAR *base = wcsrchr(log, L'\\'); u8(base ? base + 1 : log, s, sizeof s); fprintf(f, "Ham kayıt    : %s\r\n", s);
    if (crashed) {
        char when[32]; long long bc = last_bugcheck(when, sizeof when);
        if (bc < 0) fprintf(f, "Windows 41   : son 24 saatte kayıt yok ya da okunamadı\r\n");
        else if (bc == 0) fprintf(f, "Windows 41   : BugcheckCode 0 (mavi ekran kaydı yok), %s UTC\r\n", when);
        else fprintf(f, "Windows 41   : MAVİ EKRAN, kod 0x%llX, %s UTC\r\n", bc, when);
    }
    static const char *C[] = {"cpu_sicaklik_C","cpu_guc_W","cpu_yuk_pct","cpu_MHz","cpu_vcore_V","vrm_sicaklik_C","ram_sicaklik_C","ram_pct",
        "gpu_sicaklik_C","gpu_hotspot_C","gpu_bellek_C","gpu_guc_W","gpu_yuk_pct","gpu_MHz","gpu_12V_giris","anakart_12V","anakart_5V","anakart_3V3","whea_hata"};
    int from = L.n > 60 ? L.n - 60 : 0;
    fprintf(f, "\r\n%-18s %10s %10s %10s %10s %10s\r\n", "Olcum", "Son", "60sn min", "60sn maks", "Tum min", "Tum maks");
    for (size_t k = 0; k < sizeof C / sizeof *C; k++) {
        int i = col_index(L.head, C[k]); double lo = NAN, hi = NAN, alo = NAN, ahi = NAN;
        for (int r = 0; r < L.n; r++) {
            double v = col_num(L.rows[r], i); if (isnan(v)) continue;
            if (!(alo <= v)) alo = v;
            if (!(ahi >= v)) ahi = v;
            if (r >= from) { if (!(lo <= v)) lo = v; if (!(hi >= v)) hi = v; }
        }
        double v[5] = {col_num(lastrow, i), lo, hi, alo, ahi};
        fprintf(f, "%-18s", C[k]);
        for (int j = 0; j < 5; j++) { if (isnan(v[j])) fprintf(f, " %10s", "-"); else fprintf(f, " %10.2f", v[j]); }
        fprintf(f, "\r\n");
    }
    col_str(lastrow, col_index(L.head, "on_plan"), s, sizeof s); fprintf(f, "\r\nÖn plandaki uygulama : %s\r\n", s);
    col_str(lastrow, col_index(L.head, "en_cok_cpu"), s, sizeof s); fprintf(f, "En çok CPU kullanan  : %s\r\n", s);
    if (isnan(col_num(lastrow, col_index(L.head, "cpu_sicaklik_C"))))
        fprintf(f, "\r\nUYARI: Son anda CPU sıcaklığı yok. MSI Afterburner kapalıydı ya da oturum açık değildi.\r\n");
    fprintf(f, "\r\nNot: Ölçümler saniyede bir. Milisaniyelik voltaj çökmesi burada görünmez;\r\n"
               "\"12V normaldi\" güç kaynağını aklamaz.\r\n");
    int st = L.n > TAIL_ROWS ? L.n - TAIL_ROWS : 0;
    fprintf(f, "\r\nSON %d ÖLÇÜM\r\n%s\r\n", L.n - st, L.head);
    for (int r = st; r < L.n; r++) fprintf(f, "%s\r\n", L.rows[r]);
    fclose(f); free_log(&L);
    return TRUE;
}

/* En yeni kaydi bulur; 7 gunden eski kendi kayitlarini siler (raporlara dokunmaz). */
static BOOL newest_log(WCHAR *out, BOOL clean) {
    WCHAR pat[MAX_PATH], best[MAX_PATH] = L""; WIN32_FIND_DATAW d;
    swprintf(pat, MAX_PATH, L"%ls\\kayit-*.csv", g_dir);
    HANDLE h = FindFirstFileW(pat, &d); if (h == INVALID_HANDLE_VALUE) return FALSE;
    FILETIME ft; GetSystemTimeAsFileTime(&ft);
    ULONGLONG now = ((ULONGLONG)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    do {
        if (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        if (wcscmp(d.cFileName, best) > 0) wcscpy(best, d.cFileName);
    } while (FindNextFileW(h, &d));
    FindClose(h);
    if (clean && (h = FindFirstFileW(pat, &d)) != INVALID_HANDLE_VALUE) {
        do {
            ULONGLONG w = ((ULONGLONG)d.ftLastWriteTime.dwHighDateTime << 32) | d.ftLastWriteTime.dwLowDateTime;
            if (wcscmp(d.cFileName, best) && now > w && now - w > KEEP_DAYS * 864000000000ULL) {
                WCHAR p[MAX_PATH]; swprintf(p, MAX_PATH, L"%ls\\%ls", g_dir, d.cFileName); DeleteFileW(p);
            }
        } while (FindNextFileW(h, &d));
        FindClose(h);
    }
    if (!*best) return FALSE;
    swprintf(out, MAX_PATH, L"%ls\\%ls", g_dir, best);
    return TRUE;
}

static WCHAR g_prev[MAX_PATH]; static BOOL g_prev_asleep;
static void check_previous(void) {
    WCHAR p[MAX_PATH]; Log L;
    if (!newest_log(p, TRUE) || !load_log(p, &L)) return;
    BOOL clean = L.mark_after && !strcmp(L.last_mark, "TEMIZ");
    BOOL asleep = L.mark_after && !strcmp(L.last_mark, "UYKU");
    /* Ayni acilistaysak bilgisayar degil, yalnizca program kapanmistir. */
    BOOL same = llabs(L.boot - boot_time_s()) < 120;
    int n = L.n; free_log(&L);
    if (n && !clean && !same) {
        wcscpy(g_prev, p); g_prev_asleep = asleep;
        write_report(p, g_dir, TRUE, asleep, g_pending);
    }
}

/* --------------------------------------------------------------- hizmet */

static SERVICE_STATUS_HANDLE g_ssh;
static HANDLE g_svc_stop;

static void svc_state(DWORD st, DWORD err) {
    SERVICE_STATUS s; memset(&s, 0, sizeof s);
    s.dwServiceType = SERVICE_WIN32_OWN_PROCESS; s.dwCurrentState = st; s.dwWin32ExitCode = err;
    if (st == SERVICE_RUNNING) s.dwControlsAccepted = SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN | SERVICE_ACCEPT_POWEREVENT;
    else if (st != SERVICE_STOPPED) s.dwWaitHint = 10000;
    SetServiceStatus(g_ssh, &s);
}

static DWORD WINAPI svc_ctl(DWORD c, DWORD ev, void *data, void *ctx) {
    (void)data; (void)ctx;
    switch (c) {
    case SERVICE_CONTROL_STOP: case SERVICE_CONTROL_SHUTDOWN:
        svc_state(SERVICE_STOP_PENDING, 0);
        InterlockedExchange(&g_stop, 1); close_log("TEMIZ"); SetEvent(g_svc_stop); return NO_ERROR;
    case SERVICE_CONTROL_POWEREVENT:
        if (ev == PBT_APMSUSPEND) mark("UYKU");
        if (ev == PBT_APMRESUMEAUTOMATIC) mark("UYANDI");
        return NO_ERROR;
    case SERVICE_CONTROL_INTERROGATE: return NO_ERROR;
    }
    return ERROR_CALL_NOT_IMPLEMENTED;
}

static BOOL data_dir(WCHAR *o) {
    PWSTR p = NULL; if (FAILED(SHGetKnownFolderPath(&FOLDERID_ProgramData, 0, NULL, &p))) return FALSE;
    swprintf(o, MAX_PATH, L"%ls\\KaraKutu", p); CoTaskMemFree(p); return TRUE;
}

static void WINAPI svc_main(DWORD n, LPWSTR *v) {
    (void)n; (void)v;
    g_ssh = RegisterServiceCtrlHandlerExW(SVC, svc_ctl, NULL); if (!g_ssh) return;
    InitializeCriticalSection(&g_cs);
    g_svc_stop = CreateEventW(NULL, TRUE, FALSE, NULL);
    svc_state(SERVICE_START_PENDING, 0);
    if (!data_dir(g_dir)) { svc_state(SERVICE_STOPPED, ERROR_PATH_NOT_FOUND); return; }

    PSECURITY_DESCRIPTOR sd = NULL;
    if (ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:(A;;GA;;;SY)(A;;GRGW;;;IU)", SDDL_REVISION_1, &sd, NULL)) {
        SECURITY_ATTRIBUTES sa = {sizeof sa, sd, FALSE};
        HANDLE m = CreateFileMappingW(INVALID_HANDLE_VALUE, &sa, PAGE_READWRITE, 0, sizeof(FgShare), L"Global\\KaraKutu_OnPlan");
        if (m) g_fg = MapViewOfFile(m, FILE_MAP_READ, 0, 0, sizeof(FgShare));
        LocalFree(sd);
    }
    check_previous();
    if (!open_log()) { svc_state(SERVICE_STOPPED, ERROR_CANNOT_MAKE); return; }
    HANDLE t[2] = {CreateThread(NULL, 0, log_thread, NULL, 0, NULL), CreateThread(NULL, 0, gpu_thread, NULL, 0, NULL)};
    CreateThread(NULL, 0, bios_thread, NULL, 0, NULL);
    svc_state(SERVICE_RUNNING, 0);
    /* Windows'un 41 kaydi acilista bizden sonra yazilabilir: bir dakika sonra raporu yenile. */
    if (*g_prev && WaitForSingleObject(g_svc_stop, 60000) == WAIT_TIMEOUT)
        write_report(g_prev, g_dir, TRUE, g_prev_asleep, g_pending);
    WaitForSingleObject(g_svc_stop, INFINITE);
    WaitForMultipleObjects(2, t, TRUE, 3000);
    svc_state(SERVICE_STOPPED, 0);
}

/* --------------------------------------------------------------- kurulum */

static DWORD svc_query(void) {   /* 0: kurulu degil */
    DWORD st = 0; SC_HANDLE m = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT), s;
    if (!m) return 0;
    if ((s = OpenServiceW(m, SVC, SERVICE_QUERY_STATUS))) {
        SERVICE_STATUS q; if (QueryServiceStatus(s, &q)) st = q.dwCurrentState;
        CloseServiceHandle(s);
    }
    CloseServiceHandle(m); return st;
}

static void svc_halt(SC_HANDLE s) {
    SERVICE_STATUS q; ControlService(s, SERVICE_CONTROL_STOP, &q);
    for (int i = 0; i < 60 && QueryServiceStatus(s, &q) && q.dwCurrentState != SERVICE_STOPPED; i++) Sleep(250);
}

static void close_windows(void) {
    static const WCHAR *c[] = {L"KaraKutuWnd", L"KaraKutuUI"};
    for (int i = 0; i < 2; i++) {
        HWND w = FindWindowW(c[i], NULL);
        if (w) { PostMessageW(w, i ? WM_APP + 9 : WM_CLOSE, 0, 0); for (int k = 0; k < 20 && IsWindow(w); k++) Sleep(200); }
    }
}

static BOOL known(REFKNOWNFOLDERID id, const WCHAR *tail, WCHAR *o) {
    PWSTR p = NULL; if (FAILED(SHGetKnownFolderPath(id, 0, NULL, &p))) return FALSE;
    swprintf(o, MAX_PATH, L"%ls\\%ls", p, tail); CoTaskMemFree(p); return TRUE;
}

static void reg_sz(HKEY k, const WCHAR *n, const WCHAR *v) { RegSetValueExW(k, n, 0, REG_SZ, (const BYTE *)v, (DWORD)((wcslen(v) + 1) * 2)); }
#define UNKEY L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\KaraKutu"

static int fail(const WCHAR *what) {
    WCHAR b[400]; swprintf(b, 400, L"Kurulum tamamlanamadı: %ls (hata %lu)", what, GetLastError());
    MessageBoxW(NULL, b, APP, MB_ICONERROR); return 1;
}

static int install(void) {
    WCHAR self[MAX_PATH], dir[MAX_PATH], exe[MAX_PATH], data[MAX_PATH], cmd[MAX_PATH + 24], lnk[MAX_PATH];
    GetModuleFileNameW(NULL, self, MAX_PATH);
    if (!known(&FOLDERID_ProgramFiles, L"KaraKutu", dir) || !data_dir(data)) return fail(L"klasörler");
    swprintf(exe, MAX_PATH, L"%ls\\KaraKutu.exe", dir);

    SC_HANDLE m = OpenSCManagerW(NULL, NULL, SC_MANAGER_ALL_ACCESS), s;
    if (!m) return fail(L"yönetici izni gerekiyor");
    close_windows();
    if ((s = OpenServiceW(m, SVC, SERVICE_ALL_ACCESS))) svc_halt(s);

    CreateDirectoryW(dir, NULL);
    if (_wcsicmp(self, exe)) {
        BOOL ok = FALSE; for (int i = 0; i < 20 && !(ok = CopyFileW(self, exe, FALSE)); i++) Sleep(300);
        if (!ok) return fail(L"program kopyalanamadı");
    }
    /* Kayit klasorune yalnizca hizmet ve yoneticiler yazar; kullanicilar okur. */
    CreateDirectoryW(data, NULL);
    PSECURITY_DESCRIPTOR sd = NULL; PACL acl = NULL; BOOL has, def;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;FRFX;;;BU)", SDDL_REVISION_1, &sd, NULL) ||
        !GetSecurityDescriptorDacl(sd, &has, &acl, &def) ||
        SetNamedSecurityInfoW(data, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION, NULL, NULL, acl, NULL))
        return fail(L"kayıt klasörü izinleri");
    LocalFree(sd);

    swprintf(cmd, MAX_PATH + 24, L"\"%ls\" --servis", exe);
    if (s) ChangeServiceConfigW(s, SERVICE_WIN32_OWN_PROCESS, SERVICE_AUTO_START, SERVICE_ERROR_NORMAL, cmd, NULL, NULL, NULL, NULL, NULL, L"KaraKutu Ölçüm Kaydı");
    else s = CreateServiceW(m, SVC, L"KaraKutu Ölçüm Kaydı", SERVICE_ALL_ACCESS, SERVICE_WIN32_OWN_PROCESS, SERVICE_AUTO_START,
                            SERVICE_ERROR_NORMAL, cmd, NULL, NULL, NULL, NULL, NULL);
    if (!s) return fail(L"hizmet oluşturulamadı");
    SERVICE_DESCRIPTIONW d = {L"Sıcaklık, güç ve yük değerlerini saniyede bir diske yazar; ani kapanmadan sonra rapor çıkarır."};
    ChangeServiceConfig2W(s, SERVICE_CONFIG_DESCRIPTION, &d);
    SC_ACTION a[3] = {{SC_ACTION_RESTART, 5000}, {SC_ACTION_RESTART, 15000}, {SC_ACTION_RESTART, 60000}};
    SERVICE_FAILURE_ACTIONSW fa; memset(&fa, 0, sizeof fa); fa.dwResetPeriod = 86400; fa.cActions = 3; fa.lpsaActions = a;
    ChangeServiceConfig2W(s, SERVICE_CONFIG_FAILURE_ACTIONS, &fa);
    /* Hizmetin kullanmadigi butun ayricaliklari birak. */
    SERVICE_REQUIRED_PRIVILEGES_INFOW rp = {L"SeChangeNotifyPrivilege\0SeCreateGlobalPrivilege\0SeImpersonatePrivilege\0"};
    ChangeServiceConfig2W(s, SERVICE_CONFIG_REQUIRED_PRIVILEGES_INFO, &rp);
    if (!StartServiceW(s, 0, NULL) && GetLastError() != ERROR_SERVICE_ALREADY_RUNNING) return fail(L"hizmet başlatılamadı");
    CloseServiceHandle(s); CloseServiceHandle(m);

    HKEY k;
    if (!RegOpenKeyExW(HKEY_CURRENT_USER, RUNKEY, 0, KEY_SET_VALUE, &k)) { RegDeleteValueW(k, APP); RegCloseKey(k); } /* ilk surum */
    if (!RegCreateKeyExW(HKEY_LOCAL_MACHINE, RUNKEY, 0, NULL, 0, KEY_SET_VALUE, NULL, &k, NULL)) {
        swprintf(cmd, MAX_PATH + 24, L"\"%ls\" --tepsi", exe); reg_sz(k, APP, cmd); RegCloseKey(k);
    }
    if (!RegCreateKeyExW(HKEY_LOCAL_MACHINE, UNKEY, 0, NULL, 0, KEY_SET_VALUE, NULL, &k, NULL)) {
        DWORD one = 1; swprintf(cmd, MAX_PATH + 24, L"\"%ls\" --kaldir", exe);
        reg_sz(k, L"DisplayName", APP); reg_sz(k, L"DisplayVersion", L"2.3"); reg_sz(k, L"DisplayIcon", exe);
        reg_sz(k, L"UninstallString", cmd); reg_sz(k, L"InstallLocation", dir);
        RegSetValueExW(k, L"NoModify", 0, REG_DWORD, (BYTE *)&one, 4); RegSetValueExW(k, L"NoRepair", 0, REG_DWORD, (BYTE *)&one, 4);
        RegCloseKey(k);
    }
    IShellLinkW *sl; IPersistFile *pf;
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (known(&FOLDERID_CommonPrograms, L"KaraKutu.lnk", lnk) &&
        SUCCEEDED(CoCreateInstance(&CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER, &IID_IShellLinkW, (void **)&sl))) {
        IShellLinkW_SetPath(sl, exe); IShellLinkW_SetDescription(sl, L"Anlık sıcaklık, güç ve yük grafikleri");
        if (SUCCEEDED(IShellLinkW_QueryInterface(sl, &IID_IPersistFile, (void **)&pf))) { IPersistFile_Save(pf, lnk, TRUE); IPersistFile_Release(pf); }
        IShellLinkW_Release(sl);
    }
    return 0;
}

static int uninstall(void) {
    WCHAR p[MAX_PATH]; HKEY k;
    SC_HANDLE m = OpenSCManagerW(NULL, NULL, SC_MANAGER_ALL_ACCESS), s; if (!m) return fail(L"yönetici izni gerekiyor");
    close_windows();
    if ((s = OpenServiceW(m, SVC, SERVICE_ALL_ACCESS))) { svc_halt(s); DeleteService(s); CloseServiceHandle(s); }
    CloseServiceHandle(m);
    if (!RegOpenKeyExW(HKEY_LOCAL_MACHINE, RUNKEY, 0, KEY_SET_VALUE, &k)) { RegDeleteValueW(k, APP); RegCloseKey(k); }
    RegDeleteKeyW(HKEY_LOCAL_MACHINE, UNKEY);
    if (known(&FOLDERID_CommonPrograms, L"KaraKutu.lnk", p)) DeleteFileW(p);
    if (known(&FOLDERID_ProgramFiles, L"KaraKutu\\KaraKutu.exe", p) && !DeleteFileW(p)) MoveFileExW(p, NULL, MOVEFILE_DELAY_UNTIL_REBOOT);
    MessageBoxW(NULL, L"KaraKutu kaldırıldı. Eski kayıtlar C:\\ProgramData\\KaraKutu klasöründe duruyor; istersen silebilirsin.", APP, MB_ICONINFORMATION);
    return 0;
}

/* Kendini yonetici olarak calistirir ve bitmesini bekler. */
static BOOL elevate(const WCHAR *arg) {
    WCHAR e[MAX_PATH]; GetModuleFileNameW(NULL, e, MAX_PATH);
    SHELLEXECUTEINFOW x; memset(&x, 0, sizeof x); x.cbSize = sizeof x; x.fMask = SEE_MASK_NOCLOSEPROCESS;
    x.lpVerb = L"runas"; x.lpFile = e; x.lpParameters = arg; x.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&x) || !x.hProcess) return FALSE;
    DWORD c = 1; WaitForSingleObject(x.hProcess, INFINITE); GetExitCodeProcess(x.hProcess, &c); CloseHandle(x.hProcess);
    return c == 0;
}

/* ---------------------------------------------------------------- arayuz */

#define HIST 10900           /* 3 saat + pay */
#define NM   11
typedef struct { double t; float v[NM]; } Pt;
static Pt *g_pt; static int g_np;
static HWND g_ui; static UINT g_tbc;
static WCHAR g_cur[MAX_PATH]; static LONGLONG g_off; static char g_head[1400];
static char g_last[2048];
static DWORD g_svc; static int g_range = 1, g_hot = -1; static POINT g_mouse = {-1, -1};
static WCHAR g_crash[MAX_PATH]; static BOOL g_dirty;
static int g_hw_bad;

static const struct { const WCHAR *title, *unit; const char *col; int group; double lo, hi; int dec; double ref; const WCHAR *refname; BOOL hw; } M[NM] = {
    {L"İşlemci sıcaklığı", L"°C", "cpu_sicaklik_C", 0, 20, 100, 0, 0, NULL, TRUE},
    {L"İşlemci frekansı", L"MHz", "cpu_MHz", 0, 0, 6000, 0, 0, NULL, FALSE},
    {L"İşlemci yükü", L"%", "cpu_yuk_pct", 0, 0, 100, 0, 0, NULL, FALSE},
    {L"Ekran kartı sıcaklığı", L"°C", "gpu_sicaklik_C", 1, 20, 100, 0, 0, NULL, FALSE},
    {L"Ekran kartı gücü", L"W", "gpu_guc_W", 1, 0, 0, 0, 0, NULL, FALSE},
    {L"Ekran kartı yükü", L"%", "gpu_yuk_pct", 1, 0, 100, 0, 0, NULL, FALSE},
    {L"12V hattı", L"V", "anakart_12V", 2, 11, 13, 2, 11.4, L"alt sınır 11,4", TRUE},
    {L"RAM kullanımı", L"%", "ram_pct", 2, 0, 100, 0, 0, NULL, FALSE},
    {L"İşlemci voltajı", L"V", "cpu_vcore_V", 2, 0, 2, 2, 0, NULL, TRUE},
    {L"Ekran kartı frekansı", L"MHz", "gpu_MHz", 1, 0, 3000, 0, 0, NULL, FALSE},   /* 12V okunamiyorsa */
    {L"İşlemci gücü", L"W", "cpu_guc_W", 0, 0, 0, 0, 0, NULL, TRUE},               /* voltaj okunamiyorsa */
};
static const DWORD SERIES[3] = {0xFF338CED, 0xFFE76624, 0xFF00A888};
#define C_BG    0xFF111111
#define C_CARD  0xFF191919
#define C_GRID  0xFF2A2A2A
#define C_TX    0xFFEFEFEF
#define C_TX2   0xFF9C9C9C
#define C_GOOD  0xFF0AAC23
#define C_WARN  0xFFFBB315
#define C_CRIT  0xFFDC3C3D
static const int RANGE_S[3] = {300, 1800, 10800};
static const WCHAR *RANGE_T[3] = {L"5 dk", L"30 dk", L"3 saat"};

static double st2s(const SYSTEMTIME *s) {
    FILETIME f; if (!SystemTimeToFileTime(s, &f)) return 0;
    return (double)(((ULONGLONG)f.dwHighDateTime << 32 | f.dwLowDateTime) / 10000000ULL);
}
static double parse_time(const char *r) {
    int y, mo, d, h, mi, s; if (sscanf(r, "%d-%d-%d %d:%d:%d", &y, &mo, &d, &h, &mi, &s) != 6) return 0;
    SYSTEMTIME t = {(WORD)y, (WORD)mo, 0, (WORD)d, (WORD)h, (WORD)mi, (WORD)s, 0}; return st2s(&t);
}
static double now_s(void) { SYSTEMTIME t; GetLocalTime(&t); return st2s(&t); }

static void eat_row(const char *r) {
    static int ix[NM]; static char head_of[1400];
    if (strcmp(head_of, g_head)) { strcpy(head_of, g_head); for (int i = 0; i < NM; i++) ix[i] = col_index(g_head, M[i].col); }
    Pt p; p.t = parse_time(r); if (!p.t) return;
    for (int i = 0; i < NM; i++) p.v[i] = (float)col_num(r, ix[i]);
    if (g_np == HIST) { memmove(g_pt, g_pt + 600, (HIST - 600) * sizeof(Pt)); g_np -= 600; }
    g_pt[g_np++] = p; snprintf(g_last, sizeof g_last, "%s", r); g_dirty = TRUE;
}

static void poll_log(void) {
    static int tick; WCHAR n[MAX_PATH];
    if (tick++ % 5 == 0 && newest_log(n, FALSE) && wcscmp(n, g_cur)) { wcscpy(g_cur, n); g_off = 0; g_head[0] = 0; }
    if (!*g_cur) return;
    HANDLE f = CreateFileW(g_cur, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return;
    LARGE_INTEGER sz, o; DWORD got; GetFileSizeEx(f, &sz);
    BOOL skip = FALSE;
    if (!*g_head) {
        char b[2048]; if (!ReadFile(f, b, sizeof b - 1, &got, NULL)) got = 0; 
        b[got] = 0;
        char *h = strstr(b, "zaman;"), *e = h ? strchr(h, '\n') : NULL;
        if (!e) { CloseHandle(f); return; }
        size_t l = e - h; if (l && h[l - 1] == '\r') l--;
        if (l >= sizeof g_head) l = sizeof g_head - 1;
        memcpy(g_head, h, l); g_head[l] = 0; g_off = e + 1 - b;
        if (sz.QuadPart - g_off > 4000000) { g_off = sz.QuadPart - 4000000; skip = TRUE; }
    }
    LONGLONG left = sz.QuadPart - g_off; if (left > 4000000) left = 4000000;
    if (left > 0) {
        char *b = malloc((size_t)left + 1); o.QuadPart = g_off;
        if (b && SetFilePointerEx(f, o, NULL, FILE_BEGIN) && ReadFile(f, b, (DWORD)left, &got, NULL)) {
            size_t end = got; while (end && b[end - 1] != '\n') end--;
            g_off += end; b[end] = 0; char *p = b;
            if (skip && (p = strchr(b, '\n'))) p++;
            for (char *e; p && *p; p = e) {
                e = strchr(p, '\n'); if (!e) break;
                *e++ = 0; size_t l = strlen(p); if (l && p[l - 1] == '\r') p[l - 1] = 0;
                if (*p >= '0' && *p <= '9') eat_row(p);
            }
        }
        free(b);
    }
    CloseHandle(f);
}

static void last_field(const char *name, WCHAR *o, int n) {
    char t[160] = ""; if (*g_last) col_str(g_last, col_index(g_head, name), t, sizeof t);
    MultiByteToWideChar(CP_UTF8, 0, t, -1, o, n);
}

/* ---- MSI Afterburner paylasimli bellegi (MAHMSharedMemory) ---- */
#pragma pack(push, 4)
typedef struct { DWORD sig, ver, head, n, size; LONG time; } AbHead;
typedef struct { char name[260], unit[260], lname[260], lunit[260], fmt[260]; float data, lo, hi; DWORD flags, gpu, id; } AbEnt;
#pragma pack(pop)
static void ab_read(float *temp, float *power) {
    *temp = *power = NAN;
    HANDLE m = OpenFileMappingW(FILE_MAP_READ, FALSE, L"MAHMSharedMemory"); if (!m) return;
    const BYTE *p = MapViewOfFile(m, FILE_MAP_READ, 0, 0, 0); MEMORY_BASIC_INFORMATION mb; AbHead h; float core = NAN;
    if (p && VirtualQuery(p, &mb, sizeof mb) && mb.RegionSize >= sizeof h) {
        memcpy(&h, p, sizeof h);
        LONG now; FILETIME ft; GetSystemTimeAsFileTime(&ft);
        now = (LONG)(((((ULONGLONG)ft.dwHighDateTime << 32) | ft.dwLowDateTime) / 10000000ULL) - 11644473600ULL);
        if (h.sig == 0x4D41484D && h.size >= sizeof(AbEnt) && h.n < 2000 && labs(now - h.time) < 15 &&
            (ULONGLONG)h.head + (ULONGLONG)h.size * h.n <= mb.RegionSize)
            for (DWORD i = 0; i < h.n; i++) {
                AbEnt e; memcpy(&e, p + h.head + (SIZE_T)i * h.size, sizeof e); e.name[259] = 0;
                if (!(e.data > -1000 && e.data < 100000)) continue;   /* FLT_MAX: veri yok */
                int c, k = 0;
                if (!strcmp(e.name, "CPU temperature")) *temp = e.data;
                else if (!strcmp(e.name, "CPU power")) *power = e.data;
                else if (sscanf(e.name, "CPU%d temperature%n", &c, &k) == 1 && k && !(core >= e.data)) core = e.data;
            }
    }
    if (isnan(*temp)) *temp = core;
    if (p) UnmapViewOfFile(p);
    CloseHandle(m);
}

/* on plandaki uygulamanin adi: surece handle acmadan */
static void fg_push(void) {
    static FgShare *sh; static DWORD lastpid; static char name[128];
    if (!sh) { HANDLE m = OpenFileMappingW(FILE_MAP_WRITE, FALSE, L"Global\\KaraKutu_OnPlan");
        if (!m) return;
        sh = MapViewOfFile(m, FILE_MAP_WRITE, 0, 0, sizeof *sh); CloseHandle(m); if (!sh) return; }
    if (g_svc != SERVICE_RUNNING) { UnmapViewOfFile(sh); sh = NULL; return; }
    DWORD pid = 0; GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    if (pid != lastpid) {
        lastpid = pid; name[0] = 0;
        NtQSI q = (NtQSI)(void *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQuerySystemInformation");
        ULONG cap = 4 << 20, need; BYTE *b = malloc(cap);
        if (b && q && pid && q(5, b, cap, &need) >= 0) for (BYTE *p = b;;) {
            ProcInfo *i = (ProcInfo *)p;
            if ((DWORD)(ULONG_PTR)i->Pid == pid && i->Name.Buffer) {
                WCHAR w[128]; int L = i->Name.Length / 2; if (L > 100) L = 100;
                memcpy(w, i->Name.Buffer, L * 2); w[L] = 0; u8(w, name, sizeof name); break;
            }
            if (!i->Next) break;
            p += i->Next;
        }
        free(b);
    }
    memcpy(sh->name, name, sizeof name); sh->tick = GetTickCount64();
    float t, w; ab_read(&t, &w); sh->ab_temp = t; sh->ab_power = w; if (!isnan(t) || !isnan(w)) sh->ab_tick = GetTickCount64();
}

/* cizim yardimcilari */
static GpGraphics *G; static float S = 1; static GpFontFamily *FF;
static void fill(float x, float y, float w, float h, float r, DWORD c) {
    GpBrush *b; GdipCreateSolidFill(c, (GpSolidFill **)&b);
    if (r <= 0) GdipFillRectangle(G, b, x, y, w, h);
    else { GpPath *p; float d = 2 * r; GdipCreatePath(FillModeAlternate, &p);
        GdipAddPathArc(p, x, y, d, d, 180, 90); GdipAddPathArc(p, x + w - d, y, d, d, 270, 90);
        GdipAddPathArc(p, x + w - d, y + h - d, d, d, 0, 90); GdipAddPathArc(p, x, y + h - d, d, d, 90, 90);
        GdipClosePathFigure(p); GdipFillPath(G, b, p); GdipDeletePath(p); }
    GdipDeleteBrush(b);
}
static void line(float x0, float y0, float x1, float y1, float w, DWORD c, BOOL dash) {
    GpPen *p; GdipCreatePen1(c, w, UnitPixel, &p);
    if (dash) { REAL a[2] = {4, 2.7f}; GdipSetPenDashArray(p, a, 2); }
    GdipDrawLine(G, p, x0, y0, x1, y1); GdipDeletePen(p);
}
/* al: 0 sol, 1 orta, 2 sag. Genisligi dondurur; maxw>0 ise sigmayan metin ... ile kisalir */
static float text(const WCHAR *s, float x, float y, float px, DWORD c, int al, BOOL bold, float maxw) {
    GpFont *f; GpBrush *b; GpStringFormat *sf; RectF in = {0, 0, 4000, 200}, out;
    GdipCreateFont(FF, px * S, bold ? FontStyleBold : FontStyleRegular, UnitPixel, &f);
    GdipStringFormatGetGenericTypographic(&sf); GpStringFormat *q; GdipCloneStringFormat(sf, &q);
    GdipSetStringFormatFlags(q, StringFormatFlagsNoWrap | StringFormatFlagsMeasureTrailingSpaces);
    GdipSetStringFormatTrimming(q, StringTrimmingEllipsisCharacter);
    GdipMeasureString(G, s, -1, f, &in, q, &out, NULL, NULL);
    float w = out.Width; if (maxw > 0 && w > maxw) w = maxw;
    if (c) { RectF r = {al == 2 ? x - w : al == 1 ? x - w / 2 : x, y, w + 1, out.Height + 2};
        GdipCreateSolidFill(c, (GpSolidFill **)&b); GdipDrawString(G, s, -1, f, &r, q, b); GdipDeleteBrush(b); }
    GdipDeleteStringFormat(q); GdipDeleteFont(f); return w;
}
static void num(WCHAR *o, double v, int dec) {
    swprintf(o, 32, L"%.*f", dec, v); for (WCHAR *p = o; *p; p++) if (*p == L'.') *p = L',';
}
static void hms(WCHAR *o, double t, BOOL sec) {
    int s = (int)fmod(t, 86400); if (sec) swprintf(o, 16, L"%02d:%02d:%02d", s / 3600, s / 60 % 60, s % 60); else swprintf(o, 16, L"%02d:%02d", s / 3600, s / 60 % 60);
}

typedef struct { RECT r; int id; } Hit; static Hit g_hit[12]; static int g_nh;
static void hit(float x, float y, float w, float h, int id) { if (g_nh < 12) { Hit k = {{(LONG)x, (LONG)y, (LONG)(x + w), (LONG)(y + h)}, id}; g_hit[g_nh++] = k; } }
static float button(const WCHAR *t, float x, float y, int id, BOOL on) {   /* x: sag kenar */
    float w = text(t, 0, 0, 13, 0, 0, FALSE, 0) + 24 * S, h = 30 * S;
    fill(x - w, y, w, h, 6 * S, on ? 0xFF3A3A3A : g_hot == id ? 0xFF2C2C2C : 0xFF202020);
    text(t, x - w / 2, y + 6.5f * S, 13, on ? C_TX : 0xFFC8C8C8, 1, FALSE, 0); hit(x - w, y, w, h, id); return w;
}

static void card(int k, float x, float y, float w, float h, double t1, double span, double hover) {
    DWORD col = SERIES[M[k].group]; WCHAR b[64], c[96];
    fill(x, y, w, h, 8 * S, C_CARD);
    float pad = 14 * S;
    fill(x + pad, y + 19 * S, 8 * S, 8 * S, 4 * S, col);
    text(M[k].title, x + pad + 15 * S, y + 13 * S, 13, C_TX2, 0, FALSE, w - 3 * pad);

    int a = g_np; while (a > 0 && g_pt[a - 1].t >= t1 - span) a--;
    double lo = NAN, hi = NAN, cur = NAN, ht = 0; double hv = NAN, bestd = span / 100 + 2;
    for (int i = a; i < g_np; i++) {
        double v = g_pt[i].v[k];
        if (hover > 0 && fabs(g_pt[i].t - hover) < bestd) { bestd = fabs(g_pt[i].t - hover); hv = v; ht = g_pt[i].t; }
        if (isnan(v)) continue;
        if (!(lo <= v)) lo = v;
        if (!(hi >= v)) hi = v;
    }
    if (g_np && t1 - g_pt[g_np - 1].t < 5) cur = g_pt[g_np - 1].v[k];
    double big = ht > 0 ? hv : cur;
    if (isnan(big)) wcscpy(b, L"–"); else num(b, big, M[k].dec);
    float bw = text(b, x + pad, y + 32 * S, 30, C_TX, 0, TRUE, 0);
    if (!isnan(big)) text(M[k].unit, x + pad + bw + 5 * S, y + 47 * S, 14, C_TX2, 0, FALSE, 0);
    if (ht > 0) { hms(c, ht, TRUE); text(c, x + w - pad, y + 47 * S, 12, C_TX, 2, FALSE, 0); }
    else if (!isnan(lo)) {
        WCHAR p[32], q[32]; num(p, lo, M[k].dec); num(q, hi, M[k].dec);
        swprintf(c, 96, L"en az %ls · en çok %ls", p, q); text(c, x + w - pad, y + 47 * S, 12, C_TX2, 2, FALSE, 0);
    }

    float px = x + pad, py = y + 78 * S, pw = w - 2 * pad - 34 * S, ph = h - 78 * S - 28 * S; if (ph < 20 * S) return;
    double y0 = M[k].lo, y1 = M[k].hi;
    if (y1 <= y0) { double st[] = {50, 100, 150, 200, 300, 400, 600, 800, 1200}; y1 = 1200; for (int i = 0; i < 9; i++) if (isnan(hi) || hi <= st[i]) { y1 = st[i]; break; } }
    if (!isnan(lo)) { while (lo < y0) y0 -= (M[k].hi > 50 ? 20 : 1); while (hi > y1) y1 += (M[k].hi > 50 ? 20 : 1); }
#define Y(v) (py + ph - (float)(((v) - y0) / (y1 - y0)) * ph)
#define X(t) (px + (float)(((t) - (t1 - span)) / span) * pw)
    for (int i = 0; i <= 2; i++) {
        double v = y0 + (y1 - y0) * i / 2; float yy = floorf(Y(v)) + .5f;
        line(px, yy, px + pw, yy, 1, C_GRID, FALSE); num(b, v, 0);
        text(b, x + w - pad, yy - 8 * S, 11, C_TX2, 2, FALSE, 0);
    }
    for (int i = 0; i < 3; i++) { hms(b, t1 - span + span * i / 2, FALSE); text(b, px + pw * i / 2, py + ph + 7 * S, 11, C_TX2, i, FALSE, 0); }

    if (isnan(lo)) {
        text(M[k].hw ? L"Veri yok" : L"Veri yok", px + pw / 2, py + ph / 2 - 9 * S, 13, C_TX2, 1, FALSE, 0);
    } else {
        /* Her piksel sutununda en dusuk ve en yuksek deger: kisa sicramalar kaybolmaz. */
        PointF *P = malloc(sizeof(PointF) * (2 * (g_np - a) + 4)); int n = 0, i = a;
        GpPen *pen; GdipCreatePen1(col, 2 * S, UnitPixel, &pen); GdipSetPenLineJoin(pen, LineJoinRound); GdipSetPenLineCap197819(pen, LineCapRound, LineCapRound, DashCapRound);
        GpBrush *wash; GdipCreateSolidFill((col & 0xFFFFFF) | 0x1A000000, (GpSolidFill **)&wash);
        double pt = 0; float ex = 0, ey = 0; double step = span / pw;
        while (P && i <= g_np) {
            BOOL end = i == g_np || isnan(g_pt[i].v[k]) || (n && g_pt[i].t - pt > 5);
            if (end) {
                if (n > 1) { P[n].X = P[n - 1].X; P[n].Y = py + ph; P[n + 1].X = P[0].X; P[n + 1].Y = py + ph;
                    GdipFillPolygon(G, wash, P, n + 2, FillModeAlternate); GdipDrawLines(G, pen, P, n); }
                n = 0; if (i == g_np) break;
                if (isnan(g_pt[i].v[k])) { i++; continue; }
            }
            double T = floor(g_pt[i].t / step), mn = g_pt[i].v[k], mx = mn; int imn = i, imx = i; double tt = g_pt[i].t;
            for (i++; i < g_np && !isnan(g_pt[i].v[k]) && g_pt[i].t - g_pt[i - 1].t <= 5 && floor(g_pt[i].t / step) == T; i++) {
                if (g_pt[i].v[k] < mn) { mn = g_pt[i].v[k]; imn = i; }
                if (g_pt[i].v[k] > mx) { mx = g_pt[i].v[k]; imx = i; }
            }
            pt = g_pt[i - 1].t; float xx = X(tt); if (xx < px) xx = px;
            if (mn == mx) { P[n].X = xx; P[n++].Y = Y(mn); }
            else { P[n].X = xx; P[n++].Y = imn < imx ? Y(mn) : Y(mx); P[n].X = xx; P[n++].Y = imn < imx ? Y(mx) : Y(mn); }
            ex = P[n - 1].X; ey = P[n - 1].Y;
        }
        free(P); GdipDeletePen(pen); GdipDeleteBrush(wash);
        if (M[k].refname) { float r = Y(M[k].ref); line(px, r, px + pw, r, 1.5f * S, C_TX2, TRUE); text(M[k].refname, px + 2 * S, r + 3 * S, 11, C_TX2, 0, FALSE, 0); }
        if (ht > 0) {
            float hx = X(ht); line(hx, py, hx, py + ph, 1, 0xFF6A6A6A, FALSE);
            if (!isnan(hv)) { fill(hx - 6 * S, Y(hv) - 6 * S, 12 * S, 12 * S, 6 * S, C_CARD); fill(hx - 4 * S, Y(hv) - 4 * S, 8 * S, 8 * S, 4 * S, col); }
        } else if (!isnan(cur)) { fill(ex - 6 * S, ey - 6 * S, 12 * S, 12 * S, 6 * S, C_CARD); fill(ex - 4 * S, ey - 4 * S, 8 * S, 8 * S, 4 * S, col); }
    }
#undef X
#undef Y
}

static float g_gx, g_gy, g_cw, g_ch;   /* izgara: fare konumundan zamani bulmak icin */
static void paint(HDC dc, int W, int H) {
    GdipCreateFromHDC(dc, &G); GdipSetSmoothingMode(G, SmoothingModeAntiAlias); GdipSetTextRenderingHint(G, TextRenderingHintClearTypeGridFit);
    fill(0, 0, (float)W, (float)H, 0, C_BG); g_nh = 0;
    float m = 18 * S, y = 14 * S; WCHAR b[256], a[160], c[32];
    double now = now_s(); BOOL live = g_np && now - g_pt[g_np - 1].t < 5;

    float x = W - m;
    x -= button(L"Kayıt klasörü", x, y + 4 * S, 5, FALSE) + 8 * S;
    x -= button(L"Rapor çıkar", x, y + 4 * S, 4, FALSE) + 22 * S;
    for (int i = 2; i >= 0; i--) x -= button(RANGE_T[i], x, y + 4 * S, 1 + i, g_range == i) + 4 * S;

    text(APP, m, y - 2 * S, 20, C_TX, 0, TRUE, 0);
    DWORD sc = live ? C_GOOD : C_CRIT;
    if (live) {
        int up = (int)(GetTickCount64() / 60000); hms(c, g_pt[g_np - 1].t, TRUE);
        swprintf(b, 256, L"Kayıt sürüyor · son ölçüm %ls · bilgisayar %d sa %d dk açık", c, up / 60, up % 60);
    } else wcscpy(b, g_svc == 0 ? L"Hizmet kurulu değil, kayıt yapılmıyor" : g_svc == SERVICE_RUNNING ? L"Hizmet çalışıyor, ölçüm bekleniyor" : L"Hizmet durmuş, kayıt yapılmıyor");
    fill(m, y + 30 * S, 8 * S, 8 * S, 4 * S, sc); text(b, m + 14 * S, y + 25 * S, 13, C_TX2, 0, FALSE, x - m - 20 * S);
    y += 56 * S;

    if (live && g_hw_bad >= 60) {
        fill(m, y, W - 2 * m, 34 * S, 6 * S, 0xFF2B2413); text(L"!", m + 16 * S, y + 7 * S, 15, C_WARN, 1, TRUE, 0);
        text(L"İşlemci sıcaklığı yok, diğer ölçümler sürüyor. MSI Afterburner açık mı, ayarlarında \"CPU temperature\" seçili mi?",
             m + 30 * S, y + 8 * S, 13, C_TX, 0, FALSE, W - 2 * m - 44 * S);
        y += 42 * S;
    }
    if (*g_crash) {
        const WCHAR *f = wcsrchr(g_crash, L'\\'); int Y_, M_, D_, h_, n_;
        fill(m, y, W - 2 * m, 34 * S, 6 * S, g_hot == 6 ? 0xFF3A2020 : 0xFF2C1A1A); text(L"×", m + 16 * S, y + 6 * S, 16, C_CRIT, 1, TRUE, 0);
        if (f && swscanf(f, L"\\rapor-%4d%2d%2d-%2d%2d", &Y_, &M_, &D_, &h_, &n_) == 5) swprintf(b, 256, L"Son ani kapanma raporu: %02d.%02d.%d %02d:%02d", D_, M_, Y_, h_, n_); else wcscpy(b, L"Son ani kapanma raporu");
        text(b, m + 30 * S, y + 8 * S, 13, C_TX, 0, FALSE, 0); text(L"Aç", W - m - 14 * S, y + 8 * S, 13, C_TX, 2, TRUE, 0);
        hit(m, y, W - 2 * m, 34 * S, 6); y += 42 * S;
    }
    float gap = 10 * S, foot = 32 * S; g_gx = m; g_gy = y;
    g_cw = (W - 2 * m - 2 * gap) / 3; g_ch = (H - y - foot - 2 * gap) / 3;
    double span = RANGE_S[g_range], hover = 0;
    if (g_mouse.y >= g_gy && g_mouse.y < H - foot) {
        float rx = fmodf(g_mouse.x - g_gx, g_cw + gap) - 14 * S, pw = g_cw - 62 * S;
        if (g_mouse.x >= g_gx && rx >= 0 && rx <= pw) hover = now - span + span * rx / pw;
    }
    BOOL v12 = FALSE, vc = FALSE;
    for (int i = 0; i < g_np && !(v12 && vc); i++) { if (!isnan(g_pt[i].v[6])) v12 = TRUE; if (!isnan(g_pt[i].v[8])) vc = TRUE; }
    for (int k = 0; k < 9; k++) card(k == 6 && !v12 ? 9 : k == 8 && !vc ? 10 : k, m + (k % 3) * (g_cw + gap), y + (k / 3) * (g_ch + gap), g_cw, g_ch, now, span, hover);

    last_field("on_plan", a, 160); swprintf(b, 256, L"Öndeki uygulama: %ls", *a && live ? a : L"–");
    float fw = text(b, m, H - 25 * S, 12, C_TX2, 0, FALSE, W * .4f);
    last_field("en_cok_cpu", a, 120); last_field("en_cok_cpu_pct", c, 32);
    if (*a && live) { swprintf(b, 256, L"En çok işlemci kullanan: %ls (%%%ls)", a, c); text(b, m + fw + 28 * S, H - 25 * S, 12, C_TX2, 0, FALSE, W * .5f); }
    GdipDeleteGraphics(G);
}

static void tray(DWORD op, const WCHAR *msg) {
    NOTIFYICONDATAW n; memset(&n, 0, sizeof n); n.cbSize = sizeof n; n.hWnd = g_ui; n.uID = 1;
    n.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP; n.uCallbackMessage = WM_TRAY;
    n.hIcon = LoadIconW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(1));
    double c = NAN, g = NAN; if (g_np && now_s() - g_pt[g_np - 1].t < 5) { c = g_pt[g_np - 1].v[0]; g = g_pt[g_np - 1].v[3]; }
    WCHAR p[32] = L"–", q[32] = L"–"; if (!isnan(c)) num(p, c, 0); 
    if (!isnan(g)) num(q, g, 0);
    swprintf(n.szTip, 128, L"KaraKutu\nİşlemci %ls °C · Ekran kartı %ls °C", p, q);
    if (msg) { n.uFlags |= NIF_INFO; wcsncpy(n.szInfo, msg, 255); wcscpy(n.szInfoTitle, APP); n.dwInfoFlags = NIIF_WARNING; }
    Shell_NotifyIconW(op, &n);
}
static void show(const WCHAR *p) { ShellExecuteW(NULL, L"open", p, NULL, NULL, SW_SHOWNORMAL); }
static void ui_show(void) { ShowWindow(g_ui, IsIconic(g_ui) ? SW_RESTORE : SW_SHOW); SetForegroundWindow(g_ui); InvalidateRect(g_ui, NULL, FALSE); }

static void find_crash(BOOL first) {
    WCHAR pat[MAX_PATH], best[MAX_PATH] = L"", seen[64] = L""; WIN32_FIND_DATAW d; DWORD sz = sizeof seen;
    swprintf(pat, MAX_PATH, L"%ls\\rapor-*.txt", g_dir);
    HANDLE h = FindFirstFileW(pat, &d); if (h == INVALID_HANDLE_VALUE) return;
    do if (wcscmp(d.cFileName, best) > 0) wcscpy(best, d.cFileName); while (FindNextFileW(h, &d));
    FindClose(h); swprintf(g_crash, MAX_PATH, L"%ls\\%ls", g_dir, best); (void)first;
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\KaraKutu", L"SonRapor", RRF_RT_REG_SZ, NULL, seen, &sz);
    if (wcscmp(seen, best)) {
        RegSetKeyValueW(HKEY_CURRENT_USER, L"Software\\KaraKutu", L"SonRapor", REG_SZ, best, (DWORD)((wcslen(best) + 1) * 2));
        tray(NIM_MODIFY, L"Bilgisayar ani kapanmış. Son dakikaların raporu hazır; açmak için simgeye tıkla."); g_dirty = TRUE;
    }
}

static void action(int id) {
    WCHAR d[MAX_PATH], out[MAX_PATH] = L"";
    if (id >= 1 && id <= 3) { g_range = id - 1; InvalidateRect(g_ui, NULL, FALSE); }
    if (id == 4) {
        if (*g_cur && known(&FOLDERID_Documents, L"KaraKutu", d) && (CreateDirectoryW(d, NULL) || GetLastError() == ERROR_ALREADY_EXISTS) &&
            write_report(g_cur, d, FALSE, FALSE, out)) show(out);
        else MessageBoxW(g_ui, L"Rapor çıkarılamadı. Henüz ölçüm yok ya da Belgeler klasörüne yazılamıyor.", APP, MB_ICONWARNING);
    }
    if (id == 5) show(g_dir);
    if (id == 6) show(g_crash);
}

static LRESULT CALLBACK uiproc(HWND w, UINT m, WPARAM a, LPARAM b) {
    static int tick;
    if (g_tbc && m == g_tbc) { tray(NIM_ADD, NULL); return 0; }
    switch (m) {
    case WM_TIMER: {
        if (tick % 5 == 0) { g_svc = svc_query(); find_crash(tick == 0); tray(NIM_MODIFY, NULL); }
        tick++; g_dirty = FALSE; poll_log(); fg_push();
        if (g_np && now_s() - g_pt[g_np - 1].t < 5) g_hw_bad = isnan(g_pt[g_np - 1].v[0]) ? g_hw_bad + 1 : 0;
        if (IsWindowVisible(w) && !IsIconic(w)) InvalidateRect(w, NULL, FALSE);
        return 0; }
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps; HDC dc = BeginPaint(w, &ps), md = CreateCompatibleDC(dc); RECT r; GetClientRect(w, &r);
        HBITMAP bm = CreateCompatibleBitmap(dc, r.right, r.bottom), old = SelectObject(md, bm);
        if (r.right > 0 && r.bottom > 0) { paint(md, r.right, r.bottom); BitBlt(dc, 0, 0, r.right, r.bottom, md, 0, 0, SRCCOPY); }
        SelectObject(md, old); DeleteObject(bm); DeleteDC(md); EndPaint(w, &ps); return 0; }
    case WM_MOUSEMOVE: {
        g_mouse.x = (short)LOWORD(b); g_mouse.y = (short)HIWORD(b); g_hot = -1;
        for (int i = 0; i < g_nh; i++) if (PtInRect(&g_hit[i].r, g_mouse)) g_hot = g_hit[i].id;
        SetCursor(LoadCursorW(NULL, (LPCWSTR)(g_hot > 0 ? IDC_HAND : IDC_ARROW)));
        TRACKMOUSEEVENT t = {sizeof t, TME_LEAVE, w, 0}; TrackMouseEvent(&t); InvalidateRect(w, NULL, FALSE); return 0; }
    case WM_MOUSELEAVE: g_mouse.x = g_mouse.y = -1; g_hot = -1; InvalidateRect(w, NULL, FALSE); return 0;
    case WM_LBUTTONDOWN: { POINT p = {(short)LOWORD(b), (short)HIWORD(b)};
        for (int i = 0; i < g_nh; i++) if (PtInRect(&g_hit[i].r, p)) { action(g_hit[i].id); break; }
        return 0; }
    case WM_KEYDOWN: if (a >= '1' && a <= '3') action((int)a - '0'); 
        if (a == 'R') action(4);
        if (a == VK_ESCAPE) ShowWindow(w, SW_HIDE);
        return 0;
    case WM_GETMINMAXINFO: ((MINMAXINFO *)b)->ptMinTrackSize.x = (LONG)(900 * S); ((MINMAXINFO *)b)->ptMinTrackSize.y = (LONG)(640 * S); return 0;
    case WM_DPICHANGED: { S = LOWORD(a) / 96.0f; RECT *r = (RECT *)b;
        SetWindowPos(w, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE); return 0; }
    case WM_SHOWUI: ui_show(); return 0;
    case WM_TRAY:
        if (LOWORD(b) == WM_LBUTTONUP || LOWORD(b) == NIN_BALLOONUSERCLICK) ui_show();
        if (LOWORD(b) == WM_RBUTTONUP) {
            HMENU h = CreatePopupMenu(); POINT p; GetCursorPos(&p);
            AppendMenuW(h, 0, 1, L"Grafikleri aç"); AppendMenuW(h, 0, 4, L"Rapor çıkar"); AppendMenuW(h, 0, 5, L"Kayıt klasörü");
            AppendMenuW(h, MF_SEPARATOR, 0, NULL); AppendMenuW(h, 0, 9, L"Arayüzü kapat (kayıt sürer)");
            SetForegroundWindow(w); int c = TrackPopupMenu(h, TPM_RETURNCMD | TPM_NONOTIFY, p.x, p.y, 0, w, NULL); DestroyMenu(h);
            if (c == 1) ui_show(); else if (c == 9) DestroyWindow(w); else if (c) action(c);
        }
        return 0;
    case WM_CLOSE: ShowWindow(w, SW_HIDE); return 0;       /* tepside kalir */
    case WM_APP + 9: DestroyWindow(w); return 0;           /* guncelleme / kaldirma */
    case WM_DESTROY: tray(NIM_DELETE, NULL); PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(w, m, a, b);
}

static int ui(HINSTANCE hi, BOOL hidden) {
    CreateMutexW(NULL, TRUE, L"Local\\KaraKutu_ui");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND w = FindWindowW(L"KaraKutuUI", NULL);
        if (w && !hidden) { DWORD p; GetWindowThreadProcessId(w, &p); AllowSetForegroundWindow(p); PostMessageW(w, WM_SHOWUI, 0, 0); }
        return 0;
    }
    if (!data_dir(g_dir) || !(g_pt = malloc(sizeof(Pt) * HIST))) return 1;
    ULONG_PTR tok; GdiplusStartupInput si = {1, NULL, FALSE, FALSE}; if (GdiplusStartup(&tok, &si, NULL)) return 1;
    if (GdipCreateFontFamilyFromName(L"Segoe UI", NULL, &FF)) GdipGetGenericFontFamilySansSerif(&FF);
    HDC dc = GetDC(NULL); S = GetDeviceCaps(dc, LOGPIXELSX) / 96.0f; ReleaseDC(NULL, dc);
    WNDCLASSW wc; memset(&wc, 0, sizeof wc); wc.lpfnWndProc = uiproc; wc.hInstance = hi; wc.lpszClassName = L"KaraKutuUI";
    wc.hIcon = LoadIconW(hi, MAKEINTRESOURCEW(1)); wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    RegisterClassW(&wc); g_tbc = RegisterWindowMessageW(L"TaskbarCreated");
    int W = (int)(1200 * S), H = (int)(820 * S); RECT wa; SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    if (W > wa.right - wa.left) W = wa.right - wa.left;
    if (H > wa.bottom - wa.top) H = wa.bottom - wa.top;
    g_ui = CreateWindowExW(0, L"KaraKutuUI", APP, WS_OVERLAPPEDWINDOW, wa.left + (wa.right - wa.left - W) / 2, wa.top + (wa.bottom - wa.top - H) / 2, W, H, NULL, NULL, hi, NULL);
    if (!g_ui) return 1;
    HMODULE dw = LoadLibraryExW(L"dwmapi.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32); BOOL dark = TRUE;
    HRESULT (WINAPI *attr)(HWND, DWORD, const void *, DWORD) = dw ? (void *)GetProcAddress(dw, "DwmSetWindowAttribute") : NULL;
    if (attr) attr(g_ui, 20, &dark, sizeof dark);
    tray(NIM_ADD, NULL); uiproc(g_ui, WM_TIMER, 0, 0); SetTimer(g_ui, 1, 1000, NULL);
    if (!hidden) ui_show();
    MSG m; while (GetMessageW(&m, NULL, 0, 0) > 0) { TranslateMessage(&m); DispatchMessageW(&m); }
    GdiplusShutdown(tok); return 0;
}

int WINAPI wWinMain(HINSTANCE hi, HINSTANCE hp, LPWSTR cmd, int sc) {
    (void)hp; (void)sc;
    if (wcsstr(cmd, L"--servis")) {
        SERVICE_TABLE_ENTRYW t[] = {{SVC, svc_main}, {NULL, NULL}}; return StartServiceCtrlDispatcherW(t) ? 0 : 1;
    }
    if (wcsstr(cmd, L"--kur")) return install();
    if (wcsstr(cmd, L"--kaldir-yonetici")) return uninstall();
    if (wcsstr(cmd, L"--kaldir")) return elevate(L"--kaldir-yonetici") ? 0 : 1;
    if (wcsstr(cmd, L"--tepsi")) return ui(hi, TRUE);

    WCHAR self[MAX_PATH], exe[MAX_PATH]; GetModuleFileNameW(NULL, self, MAX_PATH);
    if (known(&FOLDERID_ProgramFiles, L"KaraKutu\\KaraKutu.exe", exe) && _wcsicmp(self, exe)) {   /* indirilen kopya: kur/guncelle */
        if (MessageBoxW(NULL, L"KaraKutu bu bilgisayara kurulsun mu?\n\n• Windows hizmeti olarak her açılışta kendiliğinden kayda başlar.\n"
            L"• Grafik ekranı tepsi simgesinden ve Başlat menüsünden açılır.\n\nWindows yönetici izni isteyecek.", APP, MB_OKCANCEL | MB_ICONQUESTION) != IDOK) return 0;
        if (!elevate(L"--kur")) return 1;
        show(exe); return 0;
    }
    return ui(hi, FALSE);
}
