// IMETooltip - 마우스 커서가 텍스트 입력(I-beam) 모양일 때 한글 입력 상태를 커서 옆에 "가"로 표시
//
// 설계 요점 (CPU/메모리 최소화)
//  - 커서 모양 감지는 폴링이 아닌 WinEvent 훅(OBJID_CURSOR 의 위치/모양 변경 이벤트)으로 처리.
//    마우스가 움직이지 않으면 프로그램은 완전히 대기 상태(CPU 0%).
//  - IME 상태 조회용 타이머는 커서가 I-beam 일 때만 동작하고, 포인터로 바뀌면 즉시 정지.
//  - 순수 Win32 API + GDI 만 사용, 표준 C++ 라이브러리 미사용.

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define _WIN32_WINNT 0x0A00   // Windows 10 이상 (Per-Monitor DPI API)
#define WINVER       0x0A00
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shellapi.h>
#include <commdlg.h>
#include <imm.h>
#include <ole2.h>
#include <uiautomation.h>

#ifndef IMC_GETCONVERSIONMODE
#define IMC_GETCONVERSIONMODE 0x0001
#endif
#ifndef DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2
#define DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 ((DPI_AWARENESS_CONTEXT)-4)
#endif

static const wchar_t kAppName[]   = L"IMETooltip";
static const wchar_t kSection[]   = L"Tooltip";
static const wchar_t kRunKey[]    = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
static const UINT    WM_TRAY      = WM_APP + 1;
static const UINT_PTR TIMER_POLL  = 1;

enum MenuId {
    ID_SIZE_BASE = 100,          // 100..103
    ID_OPA_BASE  = 200,          // 200..203
    ID_COLOR_KO_BG = 300, ID_COLOR_KO_FG, ID_COLOR_EN_BG, ID_COLOR_EN_FG,
    ID_SHOW_EN = 400, ID_OPEN_INI, ID_RELOAD, ID_AUTORUN, ID_EXIT,
};

static const int     kSizes[]      = { 20, 26, 34, 44 };
static const wchar_t* kSizeNames[] = { L"작게", L"보통", L"크게", L"아주 크게" };
static const int     kOpacities[]  = { 255, 230, 191, 153 };
static const wchar_t* kOpaNames[]  = { L"100%", L"90%", L"75%", L"60%" };

enum ImeState { ST_NONE = 0, ST_KO = 1, ST_EN = 2 };

struct Config {
    int      size;          // 툴팁 높이 (96 DPI 기준 px)
    int      opacity;       // 0..255
    int      offX, offY;    // 커서 기준 오프셋 (96 DPI 기준 px)
    int      corner;        // 모서리 반경
    int      poll;          // I-beam 상태에서 IME 확인 주기(ms)
    bool     showEn;        // 영문 입력일 때도 표시할지
    COLORREF koBg, koFg, enBg, enFg;
    wchar_t  font[LF_FACESIZE];
    wchar_t  koText[16], enText[16];
};

static Config     cfg;
static HWND       g_main, g_tip;
static HWINEVENTHOOK g_hook;
static HCURSOR    g_ibeam;
static HFONT      g_font;
static HICON      g_trayIcon;
static UINT       g_taskbarCreated;
static wchar_t    g_ini[MAX_PATH];
static wchar_t    g_exe[MAX_PATH];
static int        g_dpi = 96;
static int        g_w, g_h;
static int        g_tipX = INT_MIN, g_tipY = INT_MIN;
static bool       g_active;     // 현재 커서가 I-beam 인지
static bool       g_visible;
static int        g_state = ST_NONE;
static COLORREF   g_custColors[16];

static inline int Scale(int v) { return MulDiv(v, g_dpi, 96); }
static inline int Clamp(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

// ───────────────────────── 설정 (INI) ─────────────────────────

static COLORREF ReadColor(const wchar_t* key, COLORREF def) {
    wchar_t buf[32];
    GetPrivateProfileStringW(kSection, key, L"", buf, 32, g_ini);
    const wchar_t* p = buf;
    while (*p == L' ' || *p == L'#') ++p;
    if (!*p) return def;
    unsigned v = 0;
    for (; *p; ++p) {
        wchar_t c = *p; unsigned d;
        if (c >= L'0' && c <= L'9') d = c - L'0';
        else if (c >= L'a' && c <= L'f') d = c - L'a' + 10;
        else if (c >= L'A' && c <= L'F') d = c - L'A' + 10;
        else break;
        v = (v << 4) | d;
    }
    return RGB((v >> 16) & 0xFF, (v >> 8) & 0xFF, v & 0xFF);
}

static void WriteColor(const wchar_t* key, COLORREF c) {
    wchar_t buf[16];
    wsprintfW(buf, L"#%02X%02X%02X", GetRValue(c), GetGValue(c), GetBValue(c));
    WritePrivateProfileStringW(kSection, key, buf, g_ini);
}

static void WriteInt(const wchar_t* key, int v) {
    wchar_t buf[16];
    wsprintfW(buf, L"%d", v);
    WritePrivateProfileStringW(kSection, key, buf, g_ini);
}

static int ReadInt(const wchar_t* key, int def, int lo, int hi) {
    return Clamp((int)GetPrivateProfileIntW(kSection, key, def, g_ini), lo, hi);
}

static void LoadConfig() {
    cfg.size    = ReadInt(L"Size", 26, 10, 200);
    cfg.opacity = ReadInt(L"Opacity", 230, 30, 255);
    cfg.offX    = ReadInt(L"OffsetX", 12, -200, 200);
    cfg.offY    = ReadInt(L"OffsetY", 16, -200, 200);
    cfg.corner  = ReadInt(L"Corner", 6, 0, 100);
    cfg.poll    = ReadInt(L"PollIntervalMs", 120, 30, 2000);
    cfg.showEn  = ReadInt(L"ShowEnglish", 0, 0, 1) != 0;
    cfg.koBg    = ReadColor(L"HangulBackColor",  RGB(0x1E, 0x88, 0xE5));
    cfg.koFg    = ReadColor(L"HangulTextColor",  RGB(0xFF, 0xFF, 0xFF));
    cfg.enBg    = ReadColor(L"EnglishBackColor", RGB(0x61, 0x61, 0x61));
    cfg.enFg    = ReadColor(L"EnglishTextColor", RGB(0xFF, 0xFF, 0xFF));
    GetPrivateProfileStringW(kSection, L"FontName",    L"맑은 고딕", cfg.font,   LF_FACESIZE, g_ini);
    GetPrivateProfileStringW(kSection, L"HangulText",  L"가",        cfg.koText, 16, g_ini);
    GetPrivateProfileStringW(kSection, L"EnglishText", L"A",         cfg.enText, 16, g_ini);
    if (!cfg.koText[0]) lstrcpyW(cfg.koText, L"가");
    if (!cfg.enText[0]) lstrcpyW(cfg.enText, L"A");
}

static void SaveConfig() {
    WriteInt(L"Size", cfg.size);
    WriteInt(L"Opacity", cfg.opacity);
    WriteInt(L"OffsetX", cfg.offX);
    WriteInt(L"OffsetY", cfg.offY);
    WriteInt(L"Corner", cfg.corner);
    WriteInt(L"PollIntervalMs", cfg.poll);
    WriteInt(L"ShowEnglish", cfg.showEn ? 1 : 0);
    WriteColor(L"HangulBackColor",  cfg.koBg);
    WriteColor(L"HangulTextColor",  cfg.koFg);
    WriteColor(L"EnglishBackColor", cfg.enBg);
    WriteColor(L"EnglishTextColor", cfg.enFg);
    WritePrivateProfileStringW(kSection, L"FontName",    cfg.font,   g_ini);
    WritePrivateProfileStringW(kSection, L"HangulText",  cfg.koText, g_ini);
    WritePrivateProfileStringW(kSection, L"EnglishText", cfg.enText, g_ini);
}

// INI 가 없으면 UTF-16 LE(BOM) 파일로 만들어 둔다 → 한글 값(글꼴 이름 등)을 그대로 저장 가능
static void EnsureIni() {
    if (GetFileAttributesW(g_ini) != INVALID_FILE_ATTRIBUTES) return;
    HANDLE f = CreateFileW(g_ini, GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f != INVALID_HANDLE_VALUE) {
        static const BYTE bom[2] = { 0xFF, 0xFE };
        DWORD n; WriteFile(f, bom, 2, &n, nullptr);
        CloseHandle(f);
    }
    LoadConfig();   // 기본값
    SaveConfig();
}

// ───────────────────────── 자동 실행 ─────────────────────────

static bool IsAutorun() {
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_QUERY_VALUE, &k) != ERROR_SUCCESS) return false;
    bool ok = RegQueryValueExW(k, kAppName, nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS;
    RegCloseKey(k);
    return ok;
}

static void SetAutorun(bool on) {
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_SET_VALUE, &k) != ERROR_SUCCESS) return;
    if (on) {
        wchar_t cmd[MAX_PATH + 4];
        wsprintfW(cmd, L"\"%s\"", g_exe);
        RegSetValueExW(k, kAppName, 0, REG_SZ, (const BYTE*)cmd, (lstrlenW(cmd) + 1) * sizeof(wchar_t));
    } else {
        RegDeleteValueW(k, kAppName);
    }
    RegCloseKey(k);
}

// ───────────────────────── IME 상태 ─────────────────────────

// ── (1) 작업 표시줄 입력 표시기 (UI Automation) ──
// Chrome/Edge 등 TSF 기반 앱은 IMM32 변환 모드(WM_IME_CONTROL)를 갱신하지 않아
// 실제와 다른(고정된) 값이 나온다. 작업 표시줄의 "가/A" 입력 표시기는 항상
// 포그라운드 창의 실제 상태를 보여주므로, 그 이름("... 한국어 입력 모드")을 읽는다.
// UIA 는 처음 I-beam 이 나타날 때 초기화하고, I-beam 상태에서만 조회한다.
static const CLSID kCLSID_CUIAutomation = {0xff48dba4,0x60ef,0x4201,{0xaa,0x87,0x54,0x10,0x3e,0xef,0x59,0x4e}};
static const IID   kIID_IUIAutomation   = {0x30cbe57d,0xd9d0,0x452a,{0xab,0x13,0x7a,0xc5,0xac,0x48,0x25,0xee}};
static IUIAutomation*        g_uia;
static IUIAutomationElement* g_ind;
static DWORD                 g_indLastFind;
static bool                  g_indTried;

static bool Has(const wchar_t* s, const wchar_t* sub) {
    int n = lstrlenW(sub);
    for (; *s; ++s) if (CompareStringOrdinal(s, n, sub, n, TRUE) == CSTR_EQUAL) return true;
    return false;
}

static int ParseIndicator(const wchar_t* name) {
    if (Has(name, L"한국어") || Has(name, L"한글") || Has(name, L"Korean") || Has(name, L"Hangul")) return ST_KO;
    if (Has(name, L"영어") || Has(name, L"영문") || Has(name, L"English") || Has(name, L"Alphanumeric")) return ST_EN;
    return ST_NONE;
}

static void ReleaseIndicator() {
    if (g_ind) { g_ind->Release(); g_ind = nullptr; }
}

static bool FindIndicator() {
    g_indLastFind = GetTickCount();
    if (!g_uia) {
        if (g_indTried) return false;
        g_indTried = true;
        if (FAILED(CoCreateInstance(kCLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER, kIID_IUIAutomation, (void**)&g_uia)))
            return false;
    }
    HWND trayWnd = FindWindowW(L"Shell_TrayWnd", nullptr);
    if (!trayWnd) return false;
    IUIAutomationElement* tray = nullptr;
    if (FAILED(g_uia->ElementFromHandle(trayWnd, &tray)) || !tray) return false;

    VARIANT v; v.vt = VT_BSTR; v.bstrVal = SysAllocString(L"SystemTrayIcon");
    IUIAutomationCondition* cond = nullptr;
    g_uia->CreatePropertyCondition(UIA_AutomationIdPropertyId, v, &cond);
    VariantClear(&v);
    IUIAutomationElementArray* arr = nullptr;
    if (cond) tray->FindAll(TreeScope_Descendants, cond, &arr);
    if (arr) {
        int n = 0; arr->get_Length(&n);
        for (int i = 0; i < n && !g_ind; ++i) {
            IUIAutomationElement* e = nullptr;
            if (FAILED(arr->GetElement(i, &e)) || !e) continue;
            BSTR name = nullptr;
            if (SUCCEEDED(e->get_CurrentName(&name)) && name) {
                if ((Has(name, L"입력 표시기") || Has(name, L"Input Indicator")) && ParseIndicator(name) != ST_NONE) {
                    g_ind = e; e = nullptr;
                }
                SysFreeString(name);
            }
            if (e) e->Release();
        }
        arr->Release();
    }
    if (cond) cond->Release();
    tray->Release();
    SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);   // 탐색 중 늘어난 작업 집합 정리
    return g_ind != nullptr;
}

// 포그라운드 창의 한/영 상태 (알 수 없으면 ST_NONE)
static int IndicatorState() {
    if (!g_ind) {
        if (g_indLastFind && GetTickCount() - g_indLastFind < 5000) return ST_NONE;   // 재탐색은 5초에 한 번
        if (!FindIndicator()) return ST_NONE;
    }
    BSTR name = nullptr;
    if (FAILED(g_ind->get_CurrentName(&name)) || !name) {   // 탐색기 재시작 등
        ReleaseIndicator();
        return ST_NONE;
    }
    int s = ParseIndicator(name);
    SysFreeString(name);
    return s;
}

// ── (2) IMM32 조회 (포그라운드가 아닌 창 위에 있을 때, 또는 표시기를 못 찾았을 때) ──
static HWND g_lastImeWnd;

static int QueryImm(HWND target) {
    if (!target) return ST_EN;
    DWORD tid = GetWindowThreadProcessId(target, nullptr);

    // 그 스레드에 포커스 컨트롤이 있으면 그것을 기준으로 (포그라운드 앱인 경우)
    GUITHREADINFO gti = { sizeof(gti) };
    if (GetGUIThreadInfo(tid, &gti) && gti.hwndFocus) target = gti.hwndFocus;

    HKL hkl = GetKeyboardLayout(tid);
    if (hkl && PRIMARYLANGID(LOWORD((UINT_PTR)hkl)) != LANG_KOREAN) return ST_EN;

    HWND ime = ImmGetDefaultIMEWnd(target);
    if (!ime) return ST_EN;

    DWORD_PTR mode = 0;
    bool ok = SendMessageTimeoutW(ime, WM_IME_CONTROL, IMC_GETCONVERSIONMODE, 0,
                                  SMTO_ABORTIFHUNG | SMTO_NORMAL, 100, &mode) != 0;
    bool same = ime == g_lastImeWnd;
    g_lastImeWnd = ime;
    if (!ok)   // 응답 없음: 같은 창이면 이전 상태 유지, 다른 창이면 영문으로 간주
        return (same && g_state != ST_NONE) ? g_state : ST_EN;
    return (mode & IME_CMODE_NATIVE) ? ST_KO : ST_EN;
}

// 마우스 아래 창이 포그라운드 앱이면 입력 표시기 기준(가장 정확),
// 포커스 없는 다른 앱 위라면 그 창의 IMM 상태 기준(클릭하면 입력하게 될 창).
static int QueryIme(HWND hover) {
    HWND fg = GetForegroundWindow();
    DWORD fgPid = 0, hvPid = 0;
    if (fg) GetWindowThreadProcessId(fg, &fgPid);
    if (hover) GetWindowThreadProcessId(hover, &hvPid);
    if (!hover || hvPid == fgPid) {
        int s = IndicatorState();
        if (s != ST_NONE) return s;
    }
    return QueryImm(hover ? hover : fg);
}

// ───────────────────────── 툴팁 창 ─────────────────────────

static void RebuildTip() {
    if (g_font) DeleteObject(g_font);
    int h = Scale(cfg.size);
    g_font = CreateFontW(-MulDiv(h, 62, 100), 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                         OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, cfg.font);

    HDC dc = GetDC(g_tip);
    HGDIOBJ old = SelectObject(dc, g_font);
    SIZE s1 = {}, s2 = {};
    GetTextExtentPoint32W(dc, cfg.koText, lstrlenW(cfg.koText), &s1);
    GetTextExtentPoint32W(dc, cfg.enText, lstrlenW(cfg.enText), &s2);
    SelectObject(dc, old);
    ReleaseDC(g_tip, dc);

    int tw = s1.cx;
    if (cfg.showEn && s2.cx > tw) tw = s2.cx;
    g_h = h;
    g_w = tw + h / 2;
    if (g_w < h) g_w = h;

    SetWindowPos(g_tip, nullptr, 0, 0, g_w, g_h, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    int r = Scale(cfg.corner);
    SetWindowRgn(g_tip, r > 0 ? CreateRoundRectRgn(0, 0, g_w + 1, g_h + 1, r * 2, r * 2) : nullptr, TRUE);
    SetLayeredWindowAttributes(g_tip, 0, (BYTE)cfg.opacity, LWA_ALPHA);
    g_tipX = g_tipY = INT_MIN;
    InvalidateRect(g_tip, nullptr, FALSE);
}

static void SetVisible(bool v) {
    if (v == g_visible) return;
    g_visible = v;
    if (v) SetWindowPos(g_tip, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    else   ShowWindow(g_tip, SW_HIDE);
}

// 커서 오른쪽 아래에 배치 (화면 가장자리에서는 반대편으로)
static void PlaceTip(POINT pt) {
    int ox = Scale(cfg.offX), oy = Scale(cfg.offY);
    int x = pt.x + ox, y = pt.y + oy;
    MONITORINFO mi = { sizeof(mi) };
    if (GetMonitorInfoW(MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST), &mi)) {
        if (x + g_w > mi.rcMonitor.right)  x = pt.x - ox - g_w;
        if (y + g_h > mi.rcMonitor.bottom) y = pt.y - oy - g_h;
    }
    if (x == g_tipX && y == g_tipY) return;
    g_tipX = x; g_tipY = y;
    SetWindowPos(g_tip, HWND_TOPMOST, x, y, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
}

// 커서 모양 확인 → I-beam 이면 IME 상태에 따라 표시, 아니면 숨김
static void Refresh(bool queryIme) {
    CURSORINFO ci = { sizeof(ci) };
    bool ibeam = GetCursorInfo(&ci) && (ci.flags & CURSOR_SHOWING) && ci.hCursor == g_ibeam;

    if (!ibeam) {
        if (g_active) {
            g_active = false;
            KillTimer(g_main, TIMER_POLL);
            SetVisible(false);
            g_state = ST_NONE;
        }
        return;
    }

    if (!g_active) {
        g_active = true;
        SetTimer(g_main, TIMER_POLL, (UINT)cfg.poll, nullptr);
        queryIme = true;
    }
    // 마우스 아래 창이 바뀌면 타이머를 기다리지 않고 즉시 다시 확인
    static HWND s_hover;
    HWND hover = WindowFromPoint(ci.ptScreenPos);
    if (hover != s_hover) { s_hover = hover; queryIme = true; }
    if (queryIme) {
        int s = QueryIme(hover);
        if (s != g_state) {
            g_state = s;
            InvalidateRect(g_tip, nullptr, FALSE);
        }
    }

    bool show = g_state == ST_KO || (g_state == ST_EN && cfg.showEn);
    if (show) {
        PlaceTip(ci.ptScreenPos);
        SetVisible(true);
    } else {
        SetVisible(false);
    }
}

static void CALLBACK WinEventProc(HWINEVENTHOOK, DWORD, HWND, LONG idObject, LONG, DWORD, DWORD) {
    if (idObject == OBJID_CURSOR) Refresh(false);
}

static LRESULT CALLBACK TipProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        RECT rc; GetClientRect(hwnd, &rc);
        bool en = g_state == ST_EN;
        HBRUSH b = CreateSolidBrush(en ? cfg.enBg : cfg.koBg);
        FillRect(dc, &rc, b);
        DeleteObject(b);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, en ? cfg.enFg : cfg.koFg);
        HGDIOBJ old = SelectObject(dc, g_font);
        DrawTextW(dc, en ? cfg.enText : cfg.koText, -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        SelectObject(dc, old);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_ERASEBKGND:    return 1;
    case WM_NCHITTEST:     return HTTRANSPARENT;
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_DPICHANGED:
        g_dpi = HIWORD(wp);
        RebuildTip();
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// ───────────────────────── 트레이 ─────────────────────────

static HICON MakeTrayIcon() {
    int cx = GetSystemMetrics(SM_CXSMICON), cy = GetSystemMetrics(SM_CYSMICON);
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = cx;
    bi.bmiHeader.biHeight = -cy;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;

    HDC sdc = GetDC(nullptr);
    HDC dc = CreateCompatibleDC(sdc);
    void* bits = nullptr;
    HBITMAP color = CreateDIBSection(sdc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ oldBmp = SelectObject(dc, color);

    RECT rc = { 0, 0, cx, cy };
    HBRUSH b = CreateSolidBrush(cfg.koBg);
    FillRect(dc, &rc, b);
    DeleteObject(b);
    HFONT f = CreateFontW(-MulDiv(cy, 80, 100), 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                          OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, cfg.font);
    HGDIOBJ oldFont = SelectObject(dc, f);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, cfg.koFg);
    DrawTextW(dc, cfg.koText, -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    GdiFlush();
    DWORD* px = (DWORD*)bits;
    for (int i = 0; i < cx * cy; ++i) px[i] |= 0xFF000000;   // 불투명 알파

    SelectObject(dc, oldFont);
    DeleteObject(f);
    SelectObject(dc, oldBmp);

    HBITMAP mask = CreateBitmap(cx, cy, 1, 1, nullptr);
    ICONINFO ii = { TRUE, 0, 0, mask, color };
    HICON icon = CreateIconIndirect(&ii);
    DeleteObject(mask);
    DeleteObject(color);
    DeleteDC(dc);
    ReleaseDC(nullptr, sdc);
    return icon;
}

static void TrayUpdate(DWORD op) {
    if (op != NIM_DELETE) {
        HICON ic = MakeTrayIcon();
        if (g_trayIcon) DestroyIcon(g_trayIcon);
        g_trayIcon = ic;
    }
    NOTIFYICONDATAW nid = {};
    nid.cbSize = sizeof(nid);
    nid.hWnd = g_main;
    nid.uID = 1;
    nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    nid.uCallbackMessage = WM_TRAY;
    nid.hIcon = g_trayIcon;
    lstrcpynW(nid.szTip, L"IME Tooltip - 한글 입력 표시", ARRAYSIZE(nid.szTip));
    Shell_NotifyIconW(op, &nid);
}

static void TrimMemory() {
    SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);
}

static void ApplyConfig() {
    RebuildTip();
    TrayUpdate(NIM_MODIFY);
    if (g_active) SetTimer(g_main, TIMER_POLL, (UINT)cfg.poll, nullptr);
    Refresh(true);
}

static bool PickColor(COLORREF* c) {
    CHOOSECOLORW cc = { sizeof(cc) };
    cc.hwndOwner = g_main;
    cc.rgbResult = *c;
    cc.lpCustColors = g_custColors;
    cc.Flags = CC_FULLOPEN | CC_RGBINIT;
    if (!ChooseColorW(&cc)) return false;
    *c = cc.rgbResult;
    return true;
}

static void ShowTrayMenu() {
    HMENU sizeMenu = CreatePopupMenu();
    for (int i = 0; i < 4; ++i)
        AppendMenuW(sizeMenu, MF_STRING | (cfg.size == kSizes[i] ? MF_CHECKED : 0), ID_SIZE_BASE + i, kSizeNames[i]);

    HMENU colorMenu = CreatePopupMenu();
    AppendMenuW(colorMenu, MF_STRING, ID_COLOR_KO_BG, L"한글 배경색...");
    AppendMenuW(colorMenu, MF_STRING, ID_COLOR_KO_FG, L"한글 글자색...");
    AppendMenuW(colorMenu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(colorMenu, MF_STRING, ID_COLOR_EN_BG, L"영문 배경색...");
    AppendMenuW(colorMenu, MF_STRING, ID_COLOR_EN_FG, L"영문 글자색...");

    HMENU opaMenu = CreatePopupMenu();
    for (int i = 0; i < 4; ++i)
        AppendMenuW(opaMenu, MF_STRING | (cfg.opacity == kOpacities[i] ? MF_CHECKED : 0), ID_OPA_BASE + i, kOpaNames[i]);

    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_POPUP, (UINT_PTR)sizeMenu,  L"크기");
    AppendMenuW(m, MF_POPUP, (UINT_PTR)colorMenu, L"색상");
    AppendMenuW(m, MF_POPUP, (UINT_PTR)opaMenu,   L"투명도");
    AppendMenuW(m, MF_STRING | (cfg.showEn ? MF_CHECKED : 0), ID_SHOW_EN, L"영문 입력일 때도 표시");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, ID_OPEN_INI, L"설정 파일 열기");
    AppendMenuW(m, MF_STRING, ID_RELOAD,   L"설정 다시 불러오기");
    AppendMenuW(m, MF_STRING | (IsAutorun() ? MF_CHECKED : 0), ID_AUTORUN, L"Windows 시작 시 자동 실행");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, ID_EXIT, L"종료");

    POINT pt; GetCursorPos(&pt);
    SetForegroundWindow(g_main);
    UINT cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, pt.x, pt.y, 0, g_main, nullptr);
    PostMessageW(g_main, WM_NULL, 0, 0);
    DestroyMenu(m);   // 하위 메뉴도 함께 파괴됨

    bool changed = false;
    if (cmd >= ID_SIZE_BASE && cmd < ID_SIZE_BASE + 4) { cfg.size = kSizes[cmd - ID_SIZE_BASE]; changed = true; }
    else if (cmd >= ID_OPA_BASE && cmd < ID_OPA_BASE + 4) { cfg.opacity = kOpacities[cmd - ID_OPA_BASE]; changed = true; }
    else switch (cmd) {
        case ID_COLOR_KO_BG: changed = PickColor(&cfg.koBg); break;
        case ID_COLOR_KO_FG: changed = PickColor(&cfg.koFg); break;
        case ID_COLOR_EN_BG: changed = PickColor(&cfg.enBg); break;
        case ID_COLOR_EN_FG: changed = PickColor(&cfg.enFg); break;
        case ID_SHOW_EN:     cfg.showEn = !cfg.showEn; changed = true; break;
        case ID_OPEN_INI:    ShellExecuteW(nullptr, L"open", L"notepad.exe", g_ini, nullptr, SW_SHOWNORMAL); break;
        case ID_RELOAD:      LoadConfig(); ApplyConfig(); break;
        case ID_AUTORUN:     SetAutorun(!IsAutorun()); break;
        case ID_EXIT:        DestroyWindow(g_main); return;
    }
    if (changed) { SaveConfig(); ApplyConfig(); }
    TrimMemory();
}

static LRESULT CALLBACK MainProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_TIMER:
        if (wp == TIMER_POLL) Refresh(true);
        return 0;
    case WM_TRAY:
        if (LOWORD(lp) == WM_RBUTTONUP || LOWORD(lp) == WM_LBUTTONUP) ShowTrayMenu();
        return 0;
    case WM_DESTROY:
        TrayUpdate(NIM_DELETE);
        PostQuitMessage(0);
        return 0;
    }
    if (msg == g_taskbarCreated && g_taskbarCreated) {   // 탐색기 재시작
        TrayUpdate(NIM_ADD);
        ReleaseIndicator();
        g_indLastFind = 0;
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// ───────────────────────── 진입점 ─────────────────────────

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, LPWSTR, int) {
    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Local\\IMETooltip.SingleInstance");
    if (GetLastError() == ERROR_ALREADY_EXISTS) return 0;

    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    GetModuleFileNameW(nullptr, g_exe, MAX_PATH);
    lstrcpyW(g_ini, g_exe);
    int n = lstrlenW(g_ini);
    while (n > 0 && g_ini[n - 1] != L'.' && g_ini[n - 1] != L'\\') --n;
    if (n > 0 && g_ini[n - 1] == L'.') g_ini[n - 1] = 0;
    lstrcatW(g_ini, L".ini");
    EnsureIni();
    LoadConfig();

    g_ibeam = LoadCursorW(nullptr, IDC_IBEAM);
    g_taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");

    WNDCLASSW wc = {};
    wc.hInstance = inst;
    wc.lpfnWndProc = MainProc;
    wc.lpszClassName = L"IMETooltip.Main";
    RegisterClassW(&wc);
    wc.lpfnWndProc = TipProc;
    wc.lpszClassName = L"IMETooltip.Tip";
    wc.hCursor = nullptr;
    RegisterClassW(&wc);

    g_main = CreateWindowExW(WS_EX_TOOLWINDOW, L"IMETooltip.Main", kAppName, WS_POPUP,
                             0, 0, 0, 0, nullptr, nullptr, inst, nullptr);
    g_tip = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED | WS_EX_TRANSPARENT,
                            L"IMETooltip.Tip", L"", WS_POPUP, 0, 0, 10, 10, nullptr, nullptr, inst, nullptr);
    if (!g_main || !g_tip) return 1;

    g_dpi = (int)GetDpiForWindow(g_tip);
    if (g_dpi <= 0) g_dpi = 96;
    RebuildTip();
    TrayUpdate(NIM_ADD);

    // EVENT_OBJECT_LOCATIONCHANGE(0x800B) ~ EVENT_OBJECT_NAMECHANGE(0x800C):
    // OBJID_CURSOR 에 대해 커서 이동 / 커서 모양 변경 시 발생
    g_hook = SetWinEventHook(EVENT_OBJECT_LOCATIONCHANGE, EVENT_OBJECT_NAMECHANGE, nullptr, WinEventProc,
                             0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);

    Refresh(true);
    TrimMemory();

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (g_hook) UnhookWinEvent(g_hook);
    ReleaseIndicator();
    if (g_uia) g_uia->Release();
    CoUninitialize();
    if (g_font) DeleteObject(g_font);
    if (g_trayIcon) DestroyIcon(g_trayIcon);
    if (mutex) CloseHandle(mutex);
    return 0;
}
