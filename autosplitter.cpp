// Garfield 2 (PC) autosplitter: watches the game's live logfile.txt and presses
// the split key when a split point happens. Reads nothing from game memory.
//
// Split points (all taken from lines the game itself writes to logfile.txt):
//   start   "+ PlayLevel Intro P_GARFLD NONE NEWGAME"      (New Game pressed)
//   mission "Mission Success", split on the "SetStartMission NULL" line the game writes right after it
//   boss    "Mission Success" while the Catacomb level is loaded
//           (fallback: the FINAL cutscene being loaded, if no success was seen)
//
// Started with no arguments it opens a small window. Command-line modes still work:
//   --test           press the split key once after 3 seconds
//   --replay <log>   run a saved log through the split logic, press nothing
//   --trace          print log lines and button presses with times, press nothing

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commctrl.h>
#include <tlhelp32.h>
#include <stdio.h>
#include <stdarg.h>
#include <string>
#include <vector>
#include <atomic>
#include <mmsystem.h>
#include <algorithm>

#pragma comment(linker, "/manifestdependency:\"type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

// Key codes are stored as scancodes; extended keys (right Ctrl, arrows, numpad Enter...) as 0xE0xx.
static std::string g_iniPath;
// 0 = not set yet: a fresh copy with no autosplitter.ini starts with no keys bound.
static std::atomic<UINT> g_scan{0};
static std::atomic<UINT> g_resetScan{0};
static std::atomic<bool> g_resetOnMenu{true};
static std::atomic<bool> g_combineHall{true}; // tutorials 1-3 of the Hall are one split
static bool  g_dry = false;      // --replay: print splits, press nothing
static bool  g_trace = false;    // --trace: print log lines and button presses with times, press nothing
static std::atomic<bool> g_stop{false};   // set by the window's Stop button
static HWND  g_hwnd = NULL;      // main window; NULL in command-line modes
static void tlog(const char *fmt, ...);

#define WM_APP_LOG     (WM_APP + 1)   // lParam: std::string* to append to the log box
#define WM_APP_KEYSET  (WM_APP + 2)   // wParam: 1 split / 2 reset, lParam: scancode
#define WM_APP_UNHOOK  (WM_APP + 3)
#define WM_APP_STOPPED (WM_APP + 4)

// --trace: report presses of keyboard keys and gamepad buttons, to line them up with log lines.
static void traceInput() {
    static bool down[256];
    for (int vk = 8; vk < 256; vk++) {
        bool d = (GetAsyncKeyState(vk) & 0x8000) != 0;
        if (d && !down[vk]) tlog("INPUT  key 0x%02X", vk);
        down[vk] = d;
    }
    static DWORD lastButtons[2];
    for (UINT j = 0; j < 2; j++) {
        JOYINFOEX ji = { sizeof ji, JOY_RETURNBUTTONS };
        if (joyGetPosEx(JOYSTICKID1 + j, &ji) != JOYERR_NOERROR) continue;
        DWORD pressed = ji.dwButtons & ~lastButtons[j];
        for (int b = 0; b < 32; b++) if (pressed & (1u << b)) tlog("INPUT  pad%u button %d", j + 1, b + 1);
        lastButtons[j] = ji.dwButtons;
    }
}
static bool traceNoise(const std::string &l) {
    static const char *n[] = { "Free :", "Lrg :", "PrintFreeMem", "(*) Mem:", "b/s", "[Minimized]", "[FreeMem]" };
    for (auto x : n) if (l.find(x) != std::string::npos) return true;
    return false;
}

// ---------------------------------------------------------------- helpers
static std::string upper(std::string s) {
    for (auto &c : s) c = (char)toupper((unsigned char)c);
    return s;
}
static std::string trim(const std::string &s) {
    size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}
static std::vector<std::string> tokens(const std::string &s) {
    std::vector<std::string> out; std::string cur;
    for (char c : s) {
        if (c == ' ' || c == '\t') { if (!cur.empty()) out.push_back(cur), cur.clear(); }
        else cur += c;
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}
static void tlog(const char *fmt, ...) {
    SYSTEMTIME t; GetLocalTime(&t);
    char msg[2048];
    int n = snprintf(msg, sizeof msg, "[%02d:%02d:%02d] ", t.wHour, t.wMinute, t.wSecond);
    va_list ap; va_start(ap, fmt); vsnprintf(msg + n, sizeof msg - n, fmt, ap); va_end(ap);
    if (g_hwnd) PostMessageA(g_hwnd, WM_APP_LOG, 0, (LPARAM)new std::string(msg));
    else printf("%s\n", msg);
}

static UINT vkOfScan(UINT scan) { return MapVirtualKeyA(scan, MAPVK_VSC_TO_VK_EX); }
static std::wstring keyName(UINT scan) {
    if (!scan) return L" Not set";
    wchar_t buf[64] = L"";
    LONG lp = (LONG)((scan & 0xFF) << 16) | ((scan & 0xE000) == 0xE000 ? (1 << 24) : 0);
    if (!GetKeyNameTextW(lp, buf, 64) || !buf[0]) swprintf(buf, 64, L"scancode %u", scan);
    CharUpperW(buf);
    return std::wstring(L" ") + buf;
}

static void pressKey(UINT scan, const char *what, const char *why) {
    if (g_trace) { tlog(">>> (would %s now: %s)", what, why); return; }
    if (g_dry) { tlog(">>> %s  (%s)  [replay, no key sent]", what, why); return; }
    if (!scan) { tlog(">>> %s  (%s)  [no %s key set: nothing pressed]", what, why, what); return; }
    INPUT in[2] = {};
    in[0].type = INPUT_KEYBOARD;
    in[0].ki.wVk = (WORD)vkOfScan(scan);
    in[0].ki.wScan = (WORD)(scan & 0xFF);
    if ((scan & 0xE000) == 0xE000) in[0].ki.dwFlags = KEYEVENTF_EXTENDEDKEY;
    in[1] = in[0]; in[1].ki.dwFlags |= KEYEVENTF_KEYUP;
    SendInput(1, &in[0], sizeof(INPUT));
    Sleep(40);
    SendInput(1, &in[1], sizeof(INPUT));
    tlog(">>> %s  (%s)", what, why);
}
static void pressSplit(const char *why) { pressKey(g_scan, "SPLIT", why); }
static void pressReset(const char *why) { pressKey(g_resetScan, "RESET", why); }

// ---------------------------------------------------------------- settings
static const char *SEC = "Autosplitter";
static void loadSettings() {
    const char *ini = g_iniPath.c_str();
    g_scan        = GetPrivateProfileIntA(SEC, "SplitKeyScanCode", 0, ini);
    g_resetScan   = GetPrivateProfileIntA(SEC, "ResetKeyScanCode", 0, ini);
    g_resetOnMenu = GetPrivateProfileIntA(SEC, "ResetOnMenu", 1, ini) != 0;
    g_combineHall = GetPrivateProfileIntA(SEC, "CombineHallMissions", 1, ini) != 0;
}
static void saveSetting(const char *key, UINT value) {
    char v[16]; snprintf(v, sizeof v, "%u", value);
    WritePrivateProfileStringA(SEC, key, v, g_iniPath.c_str());
}

// ---------------------------------------------------------------- game process
static DWORD findGame(std::string &folder) {
    DWORD pid = 0;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32 pe = { sizeof pe };
    for (BOOL ok = Process32First(snap, &pe); ok; ok = Process32Next(snap, &pe)) {
        if (_stricmp(pe.szExeFile, "overlay.exe") != 0) continue;
        HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID);
        if (!h) continue;
        char path[MAX_PATH]; DWORD n = MAX_PATH;
        if (QueryFullProcessImageNameA(h, 0, path, &n)) {
            std::string p = path;
            folder = p.substr(0, p.find_last_of("\\/") + 1);
            pid = pe.th32ProcessID;
        }
        CloseHandle(h);
        if (pid) break;
    }
    CloseHandle(snap);
    return pid;
}
static bool processAlive(DWORD pid) {
    HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (!h) return false;
    bool alive = WaitForSingleObject(h, 0) == WAIT_TIMEOUT;
    CloseHandle(h);
    return alive;
}

// ---------------------------------------------------------------- split logic
struct Splitter {
    std::string level;          // level currently loaded (from LoadMap.tsc)
    std::string missionRtc;     // last mission intro cutscene loaded (names the mission)
    bool missionWon = false;    // "Mission Success" seen; the split comes on the next "SetStartMission NULL"
    bool bossDone = false;
    int  splits = 0;

    static bool genericRtc(const std::string &r) {
        static const char *g[] = { "COUNTD", "L_START", "L_LOSE", "M_START", "M_END", "M_MOEND", "NEWGAME", "INTRO", "FINAL" };
        for (auto n : g) if (r == n) return true;
        if (r.rfind("M_V_", 0) == 0) return true;
        if (r.size() > 4 && r.compare(r.size() - 4, 4, "_STD") == 0) return true;
        if (r.find("_LOSE") != std::string::npos) return true;
        return false;
    }
    // Hall tutorials 1 and 2 (named by their intro cutscenes) do not split when combined,
    // so tutorials 1-3 form one "Hall 1" segment.
    static bool combinedMission(const std::string &r) {
        return g_combineHall && (r == "H_SPIN" || r == "H_DASH");
    }

    void line(const std::string &raw) {
        std::string l = trim(raw);
        if (l.empty()) return;
        std::string u = upper(l);
        auto tk = tokens(l);

        // New game
        if (u.find("PLAYLEVEL INTRO") != std::string::npos && u.find("NEWGAME") != std::string::npos) {
            // A finished run is never reset at the menu; reset it here, just before the new run starts.
            if (bossDone && g_resetOnMenu) { pressReset("new run after a finished run"); Sleep(150); }
            missionWon = false; bossDone = false; splits = 0; missionRtc.clear();
            pressSplit("New Game"); splits++;
            return;
        }
        // Level loaded: "+ Source TSC\LoadMap.tsc Hall HALL GameLogicAgent_G P_GARFLD"
        if (u.find("LOADMAP.TSC") != std::string::npos && u.find("SOURCE") != std::string::npos) {
            for (size_t i = 0; i + 1 < tk.size(); i++)
                if (upper(tk[i]).find("LOADMAP.TSC") != std::string::npos) { level = upper(tk[i + 1]); break; }
            tlog("level: %s", level.c_str());
            // Back at the main menu means the run was reset. A finished run (boss beaten) is left alone,
            // so the ending returning to the menu does not throw away a completed time.
            if (level == "MENU") {
                missionWon = false;
                if (g_resetOnMenu) {
                    if (bossDone) tlog("menu after a finished run: no reset");
                    else pressReset("back at the main menu");
                }
            }
            return;
        }
        // Cutscene loaded: "+ LoadRtc Hall 1 RTC\H_SPIN RtcScriptAgent_G"
        if (tk.size() >= 5 && tk[0] == "+" && tk[1] == "LoadRtc") {
            std::string r = upper(tk[4]);
            size_t s = r.find_last_of("\\/");
            if (s != std::string::npos) r = r.substr(s + 1);
            if (r == "FINAL" && level == "CATACOMB" && !bossDone) {
                bossDone = true;
                pressSplit("Boss beaten (final cutscene)"); splits++;
            }
            if (!genericRtc(r)) missionRtc = r;
            return;
        }
        if (u == "MISSION SUCCESS") {
            if (bossDone) return;
            if (level == "CATACOMB") { bossDone = true; pressSplit("Boss beaten"); splits++; return; }
            missionWon = true;
            return;
        }
        // Written right after "Mission Success": one split per mission, however many success lines there are.
        if (u == "SETSTARTMISSION NULL") {
            if (!missionWon) return;
            missionWon = false;
            if (combinedMission(missionRtc)) { tlog("mission complete: %s %s, combined with the next Hall mission: no split", level.c_str(), missionRtc.c_str()); return; }
            std::string why = "Mission complete: " + level + (missionRtc.empty() ? "" : " " + missionRtc);
            pressSplit(why.c_str()); splits++;
            return;
        }
    }
};

// ---------------------------------------------------------------- watcher loop
// Sleeps in short steps; returns false when Stop was pressed.
static bool nap(DWORD ms) {
    for (DWORD t = 0; t < ms; t += 50) { if (g_stop) return false; Sleep(std::min<DWORD>(50, ms - t)); }
    return !g_stop;
}

// The game writes logfile.txt next to overlay.exe. Installed under Program Files, Windows redirects
// that write to %LOCALAPPDATA%\VirtualStore\<same path>, so both places are checked. Only a log the
// game has written since it started counts (an old one left in the other place would replay stale
// lines); if both qualify, the newer wins. Returns "" when there is none yet.
static std::vector<std::string> logCandidates(const std::string &folder) {
    std::vector<std::string> c = { folder + "logfile.txt" };
    char lad[MAX_PATH];
    DWORD n = GetEnvironmentVariableA("LOCALAPPDATA", lad, MAX_PATH);
    if (n && n < MAX_PATH && folder.size() > 3 && folder[1] == ':')
        c.push_back(std::string(lad) + "\\VirtualStore\\" + folder.substr(3) + "logfile.txt");
    return c;
}
static std::string findLog(DWORD pid, const std::string &folder) {
    FILETIME created, x1, x2, x3;
    ULONGLONG since = 0;
    HANDLE ph = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (ph) {
        if (GetProcessTimes(ph, &created, &x1, &x2, &x3))
            since = ((ULONGLONG)created.dwHighDateTime << 32 | created.dwLowDateTime) - 2 * 10000000ULL;   // 2 s slack
        CloseHandle(ph);
    }
    std::string best; ULONGLONG bestTime = 0;
    for (auto &c : logCandidates(folder)) {
        HANDLE f = CreateFileA(c.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (f == INVALID_HANDLE_VALUE) continue;
        BY_HANDLE_FILE_INFORMATION fi;   // read through a handle: exact even while the game holds the file open
        if (GetFileInformationByHandle(f, &fi)) {
            ULONGLONG t = (ULONGLONG)fi.ftLastWriteTime.dwHighDateTime << 32 | fi.ftLastWriteTime.dwLowDateTime;
            if (t >= since && t > bestTime) { best = c; bestTime = t; }
        }
        CloseHandle(f);
    }
    return best;
}

static void runWatcher() {
    Splitter sp;
    DWORD pid = 0;
    std::string folder;
    bool firstAttach = true;
    DWORD waitStart = 0;    // when the game was found: the missing-log warning waits a few seconds
    bool warned = false;    // missing-log warning already shown

    while (!g_stop) {
        // Find the game.
        if (!pid || !processAlive(pid)) {
            if (pid) { tlog("game closed, waiting for it to start"); firstAttach = false; }
            else tlog("waiting for Garfield 2 (overlay.exe)...");
            pid = 0;
            while (!(pid = findGame(folder))) if (!nap(500)) return;
            tlog("found game: %soverlay.exe", folder.c_str());
            if (!firstAttach && !nap(300)) return;   // let a fresh game create its new log
            waitStart = GetTickCount(); warned = false;
        }

        std::string path = findLog(pid, folder);
        HANDLE f = path.empty() ? INVALID_HANDLE_VALUE :
            CreateFileA(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                        NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (f == INVALID_HANDLE_VALUE) {
            // Say once, after a few seconds, where we looked; keep trying until the log shows up.
            if (!warned && GetTickCount() - waitStart > 3000) {
                warned = true;
                tlog("CAN'T FIND THE GAME'S LOG FILE (nothing will split). Looked for a logfile.txt written since the game started in:");
                for (auto &c : logCandidates(folder)) tlog("    %s", c.c_str());
                tlog("Still looking. If this does not go away, check that the game writes logfile.txt and that the game "
                     "folder is readable; running the game as administrator, or installing it outside Program Files, can help.");
            }
            if (!nap(500)) return;
            continue;
        }
        tlog("reading %s", path.c_str());
        warned = false;

        LARGE_INTEGER size; GetFileSizeEx(f, &size);
        // Attaching to a game that was already running: ignore what happened before.
        // A game started while we watch: read its log from the beginning.
        LONGLONG pos = firstAttach ? size.QuadPart : 0;
        if (firstAttach) tlog("attached; earlier log lines are ignored");
        firstAttach = false;
        std::string partial;
        DWORD lastCheck = GetTickCount();

        while (!g_stop) {
            GetFileSizeEx(f, &size);
            if (size.QuadPart < pos) { pos = 0; partial.clear(); tlog("log restarted"); }
            if (size.QuadPart > pos) {
                LARGE_INTEGER p; p.QuadPart = pos;
                SetFilePointerEx(f, p, NULL, FILE_BEGIN);
                static char buf[65536];
                DWORD got = 0;
                if (ReadFile(f, buf, sizeof buf, &got, NULL) && got) {
                    pos += got;
                    partial.append(buf, got);
                    size_t nl;
                    while ((nl = partial.find('\n')) != std::string::npos) {
                        std::string ln = partial.substr(0, nl);
                        if (g_trace && !traceNoise(ln)) tlog("LOG    %s", trim(ln).c_str());
                        sp.line(ln);
                        partial.erase(0, nl + 1);
                    }
                    continue;   // read the rest right away
                }
            }
            if (g_trace) { traceInput(); Sleep(5); } else Sleep(15);
            if (GetTickCount() - lastCheck > 1000) {
                lastCheck = GetTickCount();
                if (!processAlive(pid)) break;
            }
        }
        CloseHandle(f);
    }
}

// ---------------------------------------------------------------- window
enum { ID_RUN = 100, ID_STATUS, ID_SPLITNAME, ID_SPLITSET, ID_RESETNAME, ID_RESETSET, ID_AUTORESET, ID_COMBINE, ID_LOG, ID_SHOWLOG };

static const DWORD WIN_STYLE = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
static bool g_logShown = false;

static HANDLE g_thread = NULL;
static HHOOK  g_hook = NULL;
static int    g_capturing = 0;     // 0 none, 1 split key, 2 reset key
static DWORD  g_swallowUp = 0;     // vk whose key-up the hook also eats
static HFONT  g_font = NULL, g_boldFont = NULL;
static int    g_dpi = 96;

static int S(int v) { return MulDiv(v, g_dpi, 96); }
static HWND item(int id) { return GetDlgItem(g_hwnd, id); }

static void refreshKeyLabels() {
    SetWindowTextW(item(ID_SPLITNAME), keyName(g_scan).c_str());
    SetWindowTextW(item(ID_RESETNAME), keyName(g_resetScan).c_str());
    SetWindowTextW(item(ID_SPLITSET), g_capturing == 1 ? L"Press a key..." : L"Set");
    SetWindowTextW(item(ID_RESETSET), g_capturing == 2 ? L"Press a key..." : L"Set");
}

// Low-level hook, installed only while waiting for a key: takes the first real key press anywhere
// and keeps it (and its release) from reaching other programs, so setting a key never splits.
static LRESULT CALLBACK keyHook(int code, WPARAM wp, LPARAM lp) {
    if (code == HC_ACTION) {
        auto kb = (KBDLLHOOKSTRUCT *)lp;
        bool up = wp == WM_KEYUP || wp == WM_SYSKEYUP;
        if (!(kb->flags & LLKHF_INJECTED)) {
            if (!up && g_capturing && kb->scanCode) {
                UINT scan = kb->scanCode | ((kb->flags & LLKHF_EXTENDED) ? 0xE000 : 0);
                g_swallowUp = kb->vkCode;
                PostMessageW(g_hwnd, WM_APP_KEYSET, g_capturing, scan);
                g_capturing = 0;
                return 1;
            }
            if (g_swallowUp && kb->vkCode == g_swallowUp) {
                if (up) { g_swallowUp = 0; PostMessageW(g_hwnd, WM_APP_UNHOOK, 0, 0); }
                return 1;
            }
        }
    }
    return CallNextHookEx(g_hook, code, wp, lp);
}

static void stopCapture() {
    g_capturing = 0; g_swallowUp = 0;
    if (g_hook) { UnhookWindowsHookEx(g_hook); g_hook = NULL; }
}
static void startCapture(int which) {
    if (g_capturing == which) { stopCapture(); refreshKeyLabels(); return; }   // second click cancels
    g_capturing = which; g_swallowUp = 0;
    if (!g_hook) g_hook = SetWindowsHookExW(WH_KEYBOARD_LL, keyHook, GetModuleHandleW(NULL), 0);
    refreshKeyLabels();
}

static void setStatus(bool running) {
    SetWindowTextW(item(ID_STATUS), running ? L"RUNNING" : L"NOT RUNNING");
    InvalidateRect(item(ID_STATUS), NULL, TRUE);
}

static DWORD WINAPI watcherThread(void *) {
    tlog("started");
    runWatcher();
    tlog("stopped");
    PostMessageW(g_hwnd, WM_APP_STOPPED, 0, 0);
    return 0;
}
static void setRunning(bool run) {
    if (run && !g_thread) {
        g_stop = false;
        g_thread = CreateThread(NULL, 0, watcherThread, NULL, 0, NULL);
        SetWindowTextW(item(ID_RUN), L"Stop");
        setStatus(true);
    } else if (!run && g_thread) {
        g_stop = true;
        EnableWindow(item(ID_RUN), FALSE);
    }
}

// Client size: the controls end at y=200; the log adds 162 below that.
static SIZE windowSize(bool withLog) {
    RECT r = { 0, 0, S(348), S(withLog ? 362 : 200) };
    AdjustWindowRect(&r, WIN_STYLE, FALSE);
    return { r.right - r.left, r.bottom - r.top };
}
static void showLog(bool show) {
    g_logShown = show;
    ShowWindow(item(ID_LOG), show ? SW_SHOW : SW_HIDE);
    SetWindowTextW(item(ID_SHOWLOG), show ? L"Hide log" : L"Show log");
    SIZE sz = windowSize(show);
    SetWindowPos(g_hwnd, NULL, 0, 0, sz.cx, sz.cy, SWP_NOMOVE | SWP_NOZORDER);
    if (show) SendMessageW(item(ID_LOG), EM_SCROLLCARET, 0, 0);
}

static void appendLog(const std::string &s) {
    HWND e = item(ID_LOG);
    int len = GetWindowTextLengthW(e);
    if (len > 60000) { SendMessageW(e, EM_SETSEL, 0, 30000); SendMessageW(e, EM_REPLACESEL, FALSE, (LPARAM)L""); len = GetWindowTextLengthW(e); }
    int n = MultiByteToWideChar(CP_ACP, 0, s.c_str(), -1, NULL, 0);
    std::wstring w(n, L'\0'); MultiByteToWideChar(CP_ACP, 0, s.c_str(), -1, &w[0], n);
    w.resize(n - 1);
    w += L"\r\n";
    SendMessageW(e, EM_SETSEL, len, len);
    SendMessageW(e, EM_REPLACESEL, FALSE, (LPARAM)w.c_str());
}

static HWND makeCtl(HWND parent, const wchar_t *cls, const wchar_t *text, DWORD style, int id, int x, int y, int w, int h, DWORD ex = 0) {
    HWND c = CreateWindowExW(ex, cls, text, WS_CHILD | WS_VISIBLE | style, S(x), S(y), S(w), S(h),
                             parent, (HMENU)(INT_PTR)id, GetModuleHandleW(NULL), NULL);
    SendMessageW(c, WM_SETFONT, (WPARAM)g_font, TRUE);
    return c;
}

static LRESULT CALLBACK wndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        g_hwnd = h;
        makeCtl(h, L"BUTTON", L"Start", BS_PUSHBUTTON | WS_TABSTOP, ID_RUN, 12, 12, 110, 32);
        HWND st = makeCtl(h, L"STATIC", L"NOT RUNNING", SS_CENTER, ID_STATUS, 128, 20, 100, 20);
        SendMessageW(st, WM_SETFONT, (WPARAM)g_boldFont, TRUE);
        makeCtl(h, L"BUTTON", L"Show log", BS_PUSHBUTTON | WS_TABSTOP, ID_SHOWLOG, 232, 12, 104, 32);

        makeCtl(h, L"STATIC", L"Split key:", SS_LEFT, 0, 12, 62, 70, 20);
        makeCtl(h, L"STATIC", L"", SS_LEFT | SS_SUNKEN | SS_CENTERIMAGE, ID_SPLITNAME, 84, 58, 140, 24);
        makeCtl(h, L"BUTTON", L"Set", BS_PUSHBUTTON | WS_TABSTOP, ID_SPLITSET, 232, 57, 104, 26);
        makeCtl(h, L"STATIC", L"Reset key:", SS_LEFT, 0, 12, 96, 70, 20);
        makeCtl(h, L"STATIC", L"", SS_LEFT | SS_SUNKEN | SS_CENTERIMAGE, ID_RESETNAME, 84, 92, 140, 24);
        makeCtl(h, L"BUTTON", L"Set", BS_PUSHBUTTON | WS_TABSTOP, ID_RESETSET, 232, 91, 104, 26);

        makeCtl(h, L"BUTTON", L"Reset automatically when back at the main menu", BS_AUTOCHECKBOX | WS_TABSTOP, ID_AUTORESET, 12, 130, 324, 22);
        makeCtl(h, L"BUTTON", L"Combine the first Hall missions as one split", BS_AUTOCHECKBOX | BS_MULTILINE | WS_TABSTOP, ID_COMBINE, 12, 156, 324, 36);
        makeCtl(h, L"EDIT", L"", ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL | WS_TABSTOP, ID_LOG, 12, 200, 324, 150, WS_EX_CLIENTEDGE);

        CheckDlgButton(h, ID_AUTORESET, g_resetOnMenu ? BST_CHECKED : BST_UNCHECKED);
        CheckDlgButton(h, ID_COMBINE, g_combineHall ? BST_CHECKED : BST_UNCHECKED);
        refreshKeyLabels();
        return 0;
    }
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case ID_RUN: setRunning(!g_thread); break;
        case ID_SHOWLOG: showLog(!g_logShown); break;
        case ID_SPLITSET: startCapture(1); break;
        case ID_RESETSET: startCapture(2); break;
        case ID_AUTORESET:
            g_resetOnMenu = IsDlgButtonChecked(h, ID_AUTORESET) == BST_CHECKED;
            saveSetting("ResetOnMenu", g_resetOnMenu ? 1 : 0);
            break;
        case ID_COMBINE:
            g_combineHall = IsDlgButtonChecked(h, ID_COMBINE) == BST_CHECKED;
            saveSetting("CombineHallMissions", g_combineHall ? 1 : 0);
            break;
        }
        return 0;
    case WM_APP_KEYSET:
        if (wp == 1) { g_scan = (UINT)lp; saveSetting("SplitKeyScanCode", (UINT)lp); }
        else         { g_resetScan = (UINT)lp; saveSetting("ResetKeyScanCode", (UINT)lp); }
        refreshKeyLabels();
        return 0;
    case WM_APP_UNHOOK:
        if (!g_capturing) stopCapture();
        return 0;
    case WM_APP_LOG: {
        auto s = (std::string *)lp;
        appendLog(*s);
        delete s;
        return 0;
    }
    case WM_APP_STOPPED:
        if (g_thread) { WaitForSingleObject(g_thread, INFINITE); CloseHandle(g_thread); g_thread = NULL; }
        SetWindowTextW(item(ID_RUN), L"Start");
        setStatus(false);
        EnableWindow(item(ID_RUN), TRUE);
        return 0;
    case WM_CTLCOLORSTATIC:
        if ((HWND)lp == item(ID_STATUS)) {
            SetTextColor((HDC)wp, g_thread ? RGB(0, 150, 0) : RGB(200, 0, 0));
            SetBkColor((HDC)wp, GetSysColor(COLOR_BTNFACE));
            return (LRESULT)GetSysColorBrush(COLOR_BTNFACE);
        }
        // Key name boxes and the read-only log on a white background.
        if ((HWND)lp == item(ID_SPLITNAME) || (HWND)lp == item(ID_RESETNAME) || (HWND)lp == item(ID_LOG)) {
            SetBkColor((HDC)wp, GetSysColor(COLOR_WINDOW));
            return (LRESULT)GetSysColorBrush(COLOR_WINDOW);
        }
        break;
    case WM_DESTROY:
        stopCapture();
        if (g_thread) { g_stop = true; WaitForSingleObject(g_thread, 2000); }
        g_hwnd = NULL;
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

static int runWindow() {
    SetProcessDPIAware();
    HDC dc = GetDC(NULL); g_dpi = GetDeviceCaps(dc, LOGPIXELSY); ReleaseDC(NULL, dc);
    INITCOMMONCONTROLSEX icc = { sizeof icc, ICC_STANDARD_CLASSES };
    InitCommonControlsEx(&icc);
    g_boldFont = CreateFontW(-MulDiv(9, g_dpi, 72), 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET,
                             0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_font = CreateFontW(-MulDiv(9, g_dpi, 72), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
                         0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");

    // Icon 1 comes from autosplitter.rc (res\icon.ico): large for the taskbar, small for the title bar.
    WNDCLASSEXW wc = { sizeof wc };
    wc.lpfnWndProc = wndProc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hIcon   = (HICON)LoadImageW(wc.hInstance, MAKEINTRESOURCEW(1), IMAGE_ICON,
                                   GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), 0);
    wc.hIconSm = (HICON)LoadImageW(wc.hInstance, MAKEINTRESOURCEW(1), IMAGE_ICON,
                                   GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
    wc.hbrBackground = GetSysColorBrush(COLOR_BTNFACE);
    wc.lpszClassName = L"Garfield2Autosplitter";
    RegisterClassExW(&wc);

    SIZE sz = windowSize(false);
    CreateWindowW(wc.lpszClassName, L"Garfield 2 Autosplitter", WIN_STYLE, CW_USEDEFAULT, CW_USEDEFAULT,
                  sz.cx, sz.cy, NULL, NULL, wc.hInstance, NULL);
    showLog(false);
    ShowWindow(g_hwnd, SW_SHOW);

    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0) {
        if (IsDialogMessageW(g_hwnd, &m)) continue;
        TranslateMessage(&m); DispatchMessageW(&m);
    }
    return 0;
}

// ---------------------------------------------------------------- entry
static void useConsole() {
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    if (out && out != INVALID_HANDLE_VALUE && GetFileType(out) != FILE_TYPE_UNKNOWN) return;   // redirected: keep it
    if (!AttachConsole(ATTACH_PARENT_PROCESS)) AllocConsole();
    freopen("CONOUT$", "w", stdout);
    SetConsoleTitleA("Garfield 2 Autosplitter");
}

int main(int argc, char **argv) {
    char exe[MAX_PATH]; GetModuleFileNameA(NULL, exe, MAX_PATH);
    std::string dir = exe; dir = dir.substr(0, dir.find_last_of("\\/") + 1);
    g_iniPath = dir + "autosplitter.ini";
    loadSettings();

    if (argc < 2) return runWindow();
    useConsole();

    // --test: press the split key once after 3 seconds, to check the split program reacts.
    if (_stricmp(argv[1], "--test") == 0) {
        printf("Pressing the split key in 3 seconds...\n"); Sleep(3000);
        pressSplit("test"); return 0;
    }

    // --replay <logfile>: run a saved log through the split logic without pressing keys.
    if (argc > 2 && _stricmp(argv[1], "--replay") == 0) {
        g_dry = true;
        FILE *rf = fopen(argv[2], "rb");
        if (!rf) { printf("cannot open %s\n", argv[2]); return 1; }
        Splitter rs; char lb[4096];
        while (fgets(lb, sizeof lb, rf)) rs.line(lb);
        fclose(rf);
        printf("%d splits\n", rs.splits);
        return 0;
    }

    if (_stricmp(argv[1], "--trace") == 0) {
        g_trace = true; setvbuf(stdout, NULL, _IONBF, 0);
        printf("Garfield 2 autosplitter  (TRACE MODE: no keys are pressed)\n  close this window to stop.\n\n");
        runWatcher();
        return 0;
    }

    printf("usage: Garfield2Autosplitter [--test | --replay <logfile> | --trace]\n");
    return 1;
}
