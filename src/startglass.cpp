// StartGlass - Windows 11 Start menu transparency tray host.
// The embedded StartGlassMod DLL is injected into SearchHost.exe /
// StartMenuExperienceHost.exe / ShellExperienceHost.exe / ShellHost.exe /
// explorer.exe (the shell instance) and styled via XAML diagnostics.

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <commctrl.h>
#include <commdlg.h>
#include <tlhelp32.h>
#include <appmodel.h>
#include <winternl.h>
#include <string>
#include <vector>
#include <map>
#include <set>
#include <algorithm>
#include <cstdio>
#include <cstdarg>
#include <cstdlib>
#include <atomic>
#include "resource.h"

static const wchar_t* kClassName = L"StartGlassMainWindow";
static const wchar_t* kMutexName = L"Local\\StartGlass_SingleInstance_7D2B";
static const wchar_t* kRunKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
static const wchar_t* kRunValue = L"StartGlass";
static const wchar_t* kRegKey = L"Software\\StartGlass";

static const UINT WM_TRAY_MSG = WM_APP + 1;
static const UINT WM_APP_CMD = WM_APP + 2;
static const UINT WM_DESK_TOGGLE = WM_APP + 3;

enum CmdId {
    CMD_TOGGLE = 1, CMD_ENABLE, CMD_DISABLE, CMD_MODE, CMD_OPACITY, CMD_COLOR,
    CMD_LOG, CMD_EXIT, CMD_AUTOSTART,
    CMD_TOGGLE_ICONS, CMD_HIDE_ICONS, CMD_SHOW_ICONS,
    CMD_CORNER, CMD_BORDER, CMD_SHADOW, CMD_SEARCH, CMD_THEME, CMD_SHOW_SETTINGS
};

struct Settings {
    bool enabled = true;
    int mode = 0;              // 0 = clear, 1 = acrylic
    int tintOpacity = 5;       // 0..100
    DWORD tintColor = 0x202020;
    bool log = false;
    int cornerRadius = 8;      // 0..32 DIP
    int borderWidth = 0;       // 0..6 DIP
    bool shadow = false;
    int searchTransparency = 0; // 0..100, 0 = untouched, 100 = fully transparent
};

struct ConfigFile {
    DWORD magic;
    DWORD version;
    DWORD size;
    DWORD seq;
    DWORD enabled;
    DWORD active;
    DWORD mode;
    DWORD tintOpacity;
    DWORD tintColor;
    DWORD log;
    DWORD cornerRadius;
    DWORD borderWidth;
    DWORD shadow;
    DWORD searchTransparency;
};
static const DWORD kCfgMagic = 0x31434753;   // "SGC1"
static const DWORD kCfgVersion = 2;

static HINSTANCE g_hInst = nullptr;
static HWND g_hwnd = nullptr;
static HANDLE g_mutex = nullptr;
static HICON g_icon = nullptr;
static UINT g_wmTaskbarCreated = 0;
static bool g_trayAdded = false;
static std::atomic<bool> g_running{ true };
static std::atomic<bool> g_dirty{ false };
static std::atomic<bool> g_active{ true };
static bool g_logOn = false;
static std::wstring g_logPath;
static SRWLOCK g_logLock = SRWLOCK_INIT;

static CRITICAL_SECTION g_lock;
static Settings g_settings;
static std::set<std::wstring> g_targetDirs;
static DWORD g_seq = 0;

// ---------------------------------------------------------------------------
// Logging
// ---------------------------------------------------------------------------

static void Log(const wchar_t* fmt, ...) {
    if (!g_logOn) return;
    wchar_t msg[1024];
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf_s(msg, _countof(msg), _TRUNCATE, fmt, ap);
    va_end(ap);
    SYSTEMTIME st;
    GetLocalTime(&st);
    wchar_t line[1200];
    _snwprintf_s(line, _countof(line), _TRUNCATE, L"%04u-%02u-%02u %02u:%02u:%02u.%03u %ls\r\n",
                 st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, msg);
    AcquireSRWLockExclusive(&g_logLock);
    HANDLE h = CreateFileW(g_logPath.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        DWORD w = 0;
        WriteFile(h, line, (DWORD)(wcslen(line) * sizeof(wchar_t)), &w, nullptr);
        CloseHandle(h);
    }
    ReleaseSRWLockExclusive(&g_logLock);
}

// ---------------------------------------------------------------------------
// Registry settings
// ---------------------------------------------------------------------------

static DWORD RegReadDword(HKEY key, const wchar_t* name, DWORD def) {
    DWORD v = def, sz = sizeof(v), type = 0;
    if (RegQueryValueExW(key, name, nullptr, &type, reinterpret_cast<LPBYTE>(&v), &sz) != ERROR_SUCCESS ||
        type != REG_DWORD || sz != sizeof(v)) {
        return def;
    }
    return v;
}

static void ClampSettings(Settings& s) {
    if (s.tintOpacity < 0) s.tintOpacity = 0;
    if (s.tintOpacity > 100) s.tintOpacity = 100;
    if (s.mode < 0 || s.mode > 1) s.mode = 0;
    s.tintColor &= 0xFFFFFF;
    if (s.cornerRadius < 0) s.cornerRadius = 0;
    if (s.cornerRadius > 32) s.cornerRadius = 32;
    if (s.borderWidth < 0) s.borderWidth = 0;
    if (s.borderWidth > 6) s.borderWidth = 6;
    if (s.searchTransparency < 0) s.searchTransparency = 0;
    if (s.searchTransparency > 100) s.searchTransparency = 100;
}

static Settings LoadSettings() {
    Settings s;
    HKEY k = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRegKey, 0, KEY_READ, &k) == ERROR_SUCCESS) {
        s.enabled = RegReadDword(k, L"Enabled", 1) != 0;
        s.mode = (int)RegReadDword(k, L"Mode", 0);
        s.tintOpacity = (int)RegReadDword(k, L"TintOpacity", 5);
        s.tintColor = RegReadDword(k, L"TintColor", 0x202020);
        s.log = RegReadDword(k, L"Log", 0) != 0;
        s.cornerRadius = (int)RegReadDword(k, L"CornerRadius", 8);
        s.borderWidth = (int)RegReadDword(k, L"BorderWidth", 0);
        s.shadow = RegReadDword(k, L"Shadow", 0) != 0;
        s.searchTransparency = (int)RegReadDword(k, L"SearchTransparency", 0);
        RegCloseKey(k);
    }
    ClampSettings(s);
    return s;
}

static void SaveSettings(const Settings& s) {
    HKEY k = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRegKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &k, nullptr) != ERROR_SUCCESS)
        return;
    auto set = [&](const wchar_t* name, DWORD v) {
        RegSetValueExW(k, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&v), sizeof(v));
    };
    set(L"Enabled", s.enabled ? 1 : 0);
    set(L"Mode", (DWORD)s.mode);
    set(L"TintOpacity", (DWORD)s.tintOpacity);
    set(L"TintColor", s.tintColor);
    set(L"Log", s.log ? 1 : 0);
    set(L"CornerRadius", (DWORD)s.cornerRadius);
    set(L"BorderWidth", (DWORD)s.borderWidth);
    set(L"Shadow", s.shadow ? 1 : 0);
    set(L"SearchTransparency", (DWORD)s.searchTransparency);
    RegCloseKey(k);
}

static bool IsAutostart() {
    HKEY k = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_READ, &k) != ERROR_SUCCESS) return false;
    wchar_t buf[1024] = {};
    DWORD sz = sizeof(buf), type = 0;
    LONG r = RegQueryValueExW(k, kRunValue, nullptr, &type, reinterpret_cast<LPBYTE>(buf), &sz);
    RegCloseKey(k);
    return r == ERROR_SUCCESS && type == REG_SZ;
}

static bool SetAutostart(bool on) {
    HKEY k = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRunKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &k, nullptr) != ERROR_SUCCESS)
        return false;
    bool ok = true;
    if (on) {
        wchar_t exe[MAX_PATH] = {};
        DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
        if (n == 0 || n >= MAX_PATH) {
            ok = false;
        } else {
            std::wstring val = L"\"" + std::wstring(exe) + L"\"";
            ok = RegSetValueExW(k, kRunValue, 0, REG_SZ, reinterpret_cast<const BYTE*>(val.c_str()),
                                (DWORD)((val.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
        }
    } else {
        LONG r = RegDeleteValueW(k, kRunValue);
        ok = (r == ERROR_SUCCESS || r == ERROR_FILE_NOT_FOUND);
    }
    RegCloseKey(k);
    return ok;
}

// ---------------------------------------------------------------------------
// Config file shared with the mod (per target process data dir)
// ---------------------------------------------------------------------------

static bool WriteConfigTo(const std::wstring& dir) {
    if (dir.empty()) return false;
    ConfigFile c{};
    EnterCriticalSection(&g_lock);
    c.magic = kCfgMagic;
    c.version = kCfgVersion;
    c.size = sizeof(c);
    c.seq = ++g_seq;
    c.enabled = g_settings.enabled ? 1 : 0;
    c.active = g_active ? 1 : 0;
    c.mode = (DWORD)g_settings.mode;
    c.tintOpacity = (DWORD)g_settings.tintOpacity;
    c.tintColor = g_settings.tintColor;
    c.log = g_settings.log ? 1 : 0;
    c.cornerRadius = (DWORD)g_settings.cornerRadius;
    c.borderWidth = (DWORD)g_settings.borderWidth;
    c.shadow = g_settings.shadow ? 1 : 0;
    c.searchTransparency = (DWORD)g_settings.searchTransparency;
    LeaveCriticalSection(&g_lock);

    std::wstring tmp = dir + L"\\config.tmp";
    std::wstring dst = dir + L"\\config.bin";
    HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD w = 0;
    BOOL ok = WriteFile(h, &c, sizeof(c), &w, nullptr) && w == sizeof(c);
    CloseHandle(h);
    if (!ok) {
        DeleteFileW(tmp.c_str());
        return false;
    }
    if (!MoveFileExW(tmp.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmp.c_str());
        return false;
    }
    return true;
}

static void PublishToAllDirs() {
    std::vector<std::wstring> dirs;
    EnterCriticalSection(&g_lock);
    for (const auto& d : g_targetDirs) dirs.push_back(d);
    LeaveCriticalSection(&g_lock);
    for (const auto& d : dirs) WriteConfigTo(d);
}

// ---------------------------------------------------------------------------
// Mod DLL extraction / process helpers / injection
// ---------------------------------------------------------------------------

static std::wstring EnsureModDll(const std::wstring& dir) {
    if (dir.empty()) return L"";
    HRSRC res = FindResourceW(g_hInst, MAKEINTRESOURCEW(IDR_MOD_DLL), RT_RCDATA);
    if (!res) {
        Log(L"embedded mod resource missing");
        return L"";
    }
    DWORD size = SizeofResource(g_hInst, res);
    HGLOBAL hres = LoadResource(g_hInst, res);
    const void* data = hres ? LockResource(hres) : nullptr;
    if (!data || size == 0) return L"";

    unsigned long long hash = 1469598103934665603ULL;
    const unsigned char* p = static_cast<const unsigned char*>(data);
    for (DWORD i = 0; i < size; ++i) {
        hash ^= p[i];
        hash *= 1099511628211ULL;
    }
    wchar_t fname[64];
    _snwprintf_s(fname, _countof(fname), _TRUNCATE, L"StartGlassMod_%08X.dll", (unsigned)(hash & 0xFFFFFFFFu));
    std::wstring path = dir + L"\\" + fname;

    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad) &&
        fad.nFileSizeLow == size && fad.nFileSizeHigh == 0) {
        return path;
    }

    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        Log(L"cannot write mod dll %ls err=%lu", path.c_str(), GetLastError());
        return L"";
    }
    DWORD w = 0;
    BOOL ok = WriteFile(h, data, size, &w, nullptr) && w == size;
    CloseHandle(h);
    if (!ok) {
        Log(L"mod dll write failed %ls", path.c_str());
        return L"";
    }
    Log(L"extracted mod dll %ls (%lu bytes)", path.c_str(), (unsigned long)size);
    return path;
}

static ULONGLONG ProcessCreationTime(HANDLE h) {
    FILETIME c{}, e{}, k{}, u{};
    if (!GetProcessTimes(h, &c, &e, &k, &u)) return 0;
    ULARGE_INTEGER li;
    li.LowPart = c.dwLowDateTime;
    li.HighPart = c.dwHighDateTime;
    return li.QuadPart;
}

static bool IsAppContainerProc(HANDLE hProc) {
    HANDLE tok = nullptr;
    if (!OpenProcessToken(hProc, TOKEN_QUERY, &tok)) return false;
    DWORD v = 0, sz = 0;
    BOOL ok = GetTokenInformation(tok, TokenIsAppContainer, &v, sizeof(v), &sz);
    CloseHandle(tok);
    return ok && v != 0;
}

static std::wstring GetTargetDataDir(HANDLE hProc, bool appContainer) {
    wchar_t base[MAX_PATH] = {};
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return L"";
    std::wstring dir = base;
    if (appContainer) {
        wchar_t pfn[256] = {};
        UINT len = _countof(pfn);
        if (GetPackageFamilyName(hProc, &len, pfn) == ERROR_SUCCESS && pfn[0]) {
            return dir + L"\\Packages\\" + pfn + L"\\AC\\StartGlass";
        }
    }
    return dir + L"\\StartGlass";
}

static std::wstring LoadedModModule(DWORD pid) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
    if (snap == INVALID_HANDLE_VALUE) return L"";
    MODULEENTRY32W me{};
    me.dwSize = sizeof(me);
    std::wstring found;
    for (BOOL ok = Module32FirstW(snap, &me); ok; ok = Module32NextW(snap, &me)) {
        if (_wcsnicmp(me.szModule, L"StartGlassMod_", 14) == 0) {
            found = me.szModule;
            break;
        }
    }
    CloseHandle(snap);
    return found;
}

static bool InjectDll(HANDLE hProc, const std::wstring& dllPath) {
    if (dllPath.empty()) return false;
    SIZE_T len = (dllPath.size() + 1) * sizeof(wchar_t);
    LPVOID mem = VirtualAllocEx(hProc, nullptr, len, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!mem) {
        Log(L"VirtualAllocEx failed %lu", GetLastError());
        return false;
    }
    if (!WriteProcessMemory(hProc, mem, dllPath.c_str(), len, nullptr)) {
        Log(L"WriteProcessMemory failed %lu", GetLastError());
        VirtualFreeEx(hProc, mem, 0, MEM_RELEASE);
        return false;
    }
    HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
    LPTHREAD_START_ROUTINE loadLib =
        reinterpret_cast<LPTHREAD_START_ROUTINE>(
            reinterpret_cast<void*>(GetProcAddress(k32, "LoadLibraryW")));
    HANDLE th = CreateRemoteThread(hProc, nullptr, 0, loadLib, mem, 0, nullptr);
    if (!th) {
        Log(L"CreateRemoteThread failed %lu", GetLastError());
        VirtualFreeEx(hProc, mem, 0, MEM_RELEASE);
        return false;
    }
    DWORD wait = WaitForSingleObject(th, 10000);
    DWORD exitCode = 0;
    GetExitCodeThread(th, &exitCode);
    CloseHandle(th);
    if (wait == WAIT_OBJECT_0) {
        VirtualFreeEx(hProc, mem, 0, MEM_RELEASE);
    } else {
        // The remote thread is still inside LoadLibraryW and may run later if
        // the target process is resumed (UWP apps are suspended while idle).
        // Freeing the argument buffer here would crash the target when that
        // happens, so deliberately leak it.
        Log(L"remote LoadLibrary timed out; keeping path buffer alive");
    }
    bool ok = (wait == WAIT_OBJECT_0) && exitCode != 0;
    if (!ok) Log(L"remote LoadLibrary failed wait=%lu exit=%lu", wait, exitCode);
    return ok;
}

// A UWP process parked by the app lifecycle has every thread waiting with
// WaitReason=Suspended. Injection cannot succeed there (new threads do not
// run either) and leaves a stuck LoadLibrary thread behind, so skip it until
// it becomes active again (for example when the user opens notification center).
static bool IsProcessSuspended(DWORD pid) {
    if (sizeof(void*) != 8) return false;
    using NtQuerySystemInformationFn =
        NTSTATUS(NTAPI*)(SYSTEM_INFORMATION_CLASS, PVOID, ULONG, PULONG);
    static NtQuerySystemInformationFn query = reinterpret_cast<NtQuerySystemInformationFn>(
        reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"),
                                              "NtQuerySystemInformation")));
    if (!query) return false;
    static std::vector<BYTE> buffer;
    if (buffer.empty()) buffer.resize(1 << 20);
    for (;;) {
        ULONG needed = 0;
        NTSTATUS st = query(SystemProcessInformation, buffer.data(),
                            static_cast<ULONG>(buffer.size()), &needed);
        if (st == 0) break;
        if (st == static_cast<NTSTATUS>(0xC0000004L) && needed > buffer.size()) {
            buffer.resize(needed + 64 * 1024);
            continue;
        }
        return false;
    }
    const BYTE* p = buffer.data();
    for (;;) {
        ULONG next = *reinterpret_cast<const ULONG*>(p);
        ULONG threadCount = *reinterpret_cast<const ULONG*>(p + 4);
        ULONG_PTR processId = *reinterpret_cast<const ULONG_PTR*>(p + 0x50);
        if (static_cast<DWORD>(processId) == pid) {
            ULONG suspended = 0;
            for (ULONG i = 0; i < threadCount; ++i) {
                const BYTE* t = p + 0x100 + static_cast<size_t>(i) * 0x48;
                ULONG state = *reinterpret_cast<const ULONG*>(t + 0x3C);
                ULONG reason = *reinterpret_cast<const ULONG*>(t + 0x40);
                if (state == 5 && reason == 5) ++suspended;  // Waiting / Suspended
            }
            return threadCount > 0 && suspended == threadCount;
        }
        if (next == 0) break;
        p += next;
    }
    return false;
}

// ---------------------------------------------------------------------------
// Watcher thread: inject into the shell XAML processes
// ---------------------------------------------------------------------------

static DWORD FindShellExplorerPid() {
    // EnumWindows does not always list the taskbar window (for example when the
    // caller's desktop differs from the shell desktop), while FindWindow finds it.
    HWND h = FindWindowW(L"Shell_TrayWnd", nullptr);
    if (!h) return 0;
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    return pid;
}

static DWORD WINAPI WatcherProc(LPVOID) {
    std::map<DWORD, ULONGLONG> injected;     // pid -> creation time
    std::map<DWORD, ULONGLONG> nextTry;      // pid -> tick of next attempt after failure
    std::set<DWORD> loggedSuspended;

    for (;;) {
        if (!g_running.load()) break;
        if (g_dirty.exchange(false)) PublishToAllDirs();

        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snap != INVALID_HANDLE_VALUE) {
            PROCESSENTRY32W pe{};
            pe.dwSize = sizeof(pe);
            std::vector<std::pair<DWORD, std::wstring>> targets;
            DWORD shellExplorerPid = FindShellExplorerPid();
            for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe)) {
                bool isTarget = _wcsicmp(pe.szExeFile, L"SearchHost.exe") == 0 ||
                                _wcsicmp(pe.szExeFile, L"StartMenuExperienceHost.exe") == 0 ||
                                _wcsicmp(pe.szExeFile, L"ShellExperienceHost.exe") == 0 ||
                                _wcsicmp(pe.szExeFile, L"ShellHost.exe") == 0;
                if (_wcsicmp(pe.szExeFile, L"explorer.exe") == 0 &&
                    shellExplorerPid != 0 && pe.th32ProcessID == shellExplorerPid) {
                    isTarget = true;
                }
                if (isTarget) {
                    targets.emplace_back(pe.th32ProcessID, pe.szExeFile);
                }
            }
            CloseHandle(snap);

            for (auto it = injected.begin(); it != injected.end();) {
                bool alive = false;
                HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, it->first);
                if (h) {
                    alive = ProcessCreationTime(h) == it->second;
                    CloseHandle(h);
                }
                if (!alive) {
                    Log(L"target pid=%lu exited; will re-inject", it->first);
                    it = injected.erase(it);
                } else {
                    ++it;
                }
            }
            for (auto it = nextTry.begin(); it != nextTry.end();) {
                bool alive = false;
                HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, it->first);
                if (h) {
                    alive = ProcessCreationTime(h) != 0;
                    CloseHandle(h);
                }
                if (!alive) it = nextTry.erase(it);
                else ++it;
            }

            for (const auto& t : targets) {
                DWORD pid = t.first;
                if (injected.count(pid)) continue;
                auto nt = nextTry.find(pid);
                if (nt != nextTry.end() && GetTickCount64() < nt->second) continue;
                if (IsProcessSuspended(pid)) {
                    if (loggedSuspended.insert(pid).second) {
                        Log(L"%ls pid=%lu is suspended; waiting for it to become active",
                            t.second.c_str(), pid);
                    }
                    nextTry[pid] = GetTickCount64() + 500;
                    continue;
                }
                loggedSuspended.erase(pid);

                HANDLE h = OpenProcess(PROCESS_CREATE_THREAD | PROCESS_VM_OPERATION | PROCESS_VM_WRITE |
                                       PROCESS_VM_READ | PROCESS_QUERY_LIMITED_INFORMATION |
                                       PROCESS_TERMINATE,
                                       FALSE, pid);
                if (!h) {
                    nextTry[pid] = GetTickCount64() + 5000;
                    Log(L"OpenProcess %ls pid=%lu failed err=%lu", t.second.c_str(), pid, GetLastError());
                    continue;
                }
                ULONGLONG ct = ProcessCreationTime(h);
                bool ac = IsAppContainerProc(h);
                std::wstring dir = GetTargetDataDir(h, ac);
                bool ok = false;
                bool adopted = false;
                if (!dir.empty()) {
                    CreateDirectoryW(dir.c_str(), nullptr);
                    EnterCriticalSection(&g_lock);
                    bool newlyAdded = g_targetDirs.insert(dir).second;
                    LeaveCriticalSection(&g_lock);
                    if (newlyAdded) Log(L"target dir %ls", dir.c_str());
                    std::wstring dll = EnsureModDll(dir);
                    WriteConfigTo(dir);
                    if (!dll.empty()) {
                        std::wstring want = dll.substr(dll.find_last_of(L'\\') + 1);
                        std::wstring loaded = LoadedModModule(pid);
                        if (loaded.empty()) {
                            ok = InjectDll(h, dll);
                        } else if (!_wcsicmp(loaded.c_str(), want.c_str())) {
                            ok = true;
                            adopted = true;
                        } else {
                            Log(L"mod update: %ls pid=%lu has %ls, want %ls; restarting target",
                                t.second.c_str(), pid, loaded.c_str(), want.c_str());
                            if (TerminateProcess(h, 0)) {
                                Log(L"restarted %ls pid=%lu for mod update", t.second.c_str(), pid);
                            } else {
                                Log(L"TerminateProcess %ls pid=%lu failed err=%lu",
                                    t.second.c_str(), pid, GetLastError());
                            }
                        }
                    }
                }
                CloseHandle(h);
                if (ok) {
                    injected[pid] = ct;
                    nextTry.erase(pid);
                    if (adopted) {
                        Log(L"mod already loaded in %ls pid=%lu", t.second.c_str(), pid);
                    } else {
                        Log(L"injected %ls pid=%lu appcontainer=%d dir=%ls",
                            t.second.c_str(), pid, (int)ac, dir.c_str());
                    }
                } else {
                    nextTry[pid] = GetTickCount64() + 5000;
                }
            }
        }
        for (int i = 0; i < 10 && g_running.load(); ++i) Sleep(50);
    }
    return 0;
}

// ---------------------------------------------------------------------------
// Desktop icon hiding (merged from DeskHide):
// double-click empty desktop toggles desktop icons through Explorer's own
// "show desktop icons" command (WM_COMMAND 0x7402 on SHELLDLL_DefView).
// ---------------------------------------------------------------------------

static const UINT TIMER_DESK_POLL = 1;

static HHOOK g_deskHook = nullptr;
static HWND g_deskLv = nullptr;      // desktop SysListView32
static HWND g_deskDv = nullptr;      // desktop SHELLDLL_DefView
static bool g_weHidIcons = false;    // we hid the icons -> restore on exit
static bool g_deskPollMode = false;
static bool g_btnDown = false;
static DWORD g_prevTime = 0;
static POINT g_prevPt = { 0, 0 };
static bool g_prevDesktop = false;

struct DeskFindCtx { HWND dv; HWND lv; };

static BOOL CALLBACK DeskEnumChildProc(HWND h, LPARAM lp) {
    DeskFindCtx* c = reinterpret_cast<DeskFindCtx*>(lp);
    wchar_t cls[64];
    if (!GetClassNameW(h, cls, _countof(cls))) return TRUE;
    if (_wcsicmp(cls, L"SHELLDLL_DefView") == 0) {
        c->dv = h;
        HWND lv = FindWindowExW(h, nullptr, L"SysListView32", nullptr);
        if (lv) { c->lv = lv; return FALSE; }
    }
    return TRUE;
}

static BOOL CALLBACK DeskEnumTopProc(HWND h, LPARAM lp) {
    DeskFindCtx* c = reinterpret_cast<DeskFindCtx*>(lp);
    wchar_t cls[64];
    if (!GetClassNameW(h, cls, _countof(cls))) return TRUE;
    if (_wcsicmp(cls, L"Progman") != 0 && _wcsicmp(cls, L"WorkerW") != 0) return TRUE;
    if (!IsWindowVisible(h)) return TRUE;
    EnumChildWindows(h, DeskEnumChildProc, lp);
    return c->lv ? FALSE : TRUE;
}

static void RefreshDesktopHandles(bool force) {
    if (!force && g_deskLv && IsWindow(g_deskLv)) {
        if (!g_deskDv || !IsWindow(g_deskDv)) g_deskDv = GetParent(g_deskLv);
        return;
    }
    DeskFindCtx c = { nullptr, nullptr };
    EnumWindows(DeskEnumTopProc, reinterpret_cast<LPARAM>(&c));
    g_deskDv = c.dv;
    g_deskLv = c.lv;
    Log(L"desktop handles: dv=%p lv=%p", (void*)g_deskDv, (void*)g_deskLv);
}

static bool IsDesktopRoot(HWND root) {
    wchar_t cls[64];
    if (!root || !GetClassNameW(root, cls, _countof(cls))) return false;
    return _wcsicmp(cls, L"Progman") == 0 || _wcsicmp(cls, L"WorkerW") == 0;
}

static bool IsDesktopPoint(POINT pt) {
    HWND h = WindowFromPoint(pt);
    if (!h) return false;
    return IsDesktopRoot(GetAncestor(h, GA_ROOT));
}

// 0 = nothing selected, 1 = something selected, -1 = unknown
static int DesktopSelectionState() {
    RefreshDesktopHandles(false);
    if (!g_deskLv) return -1;
    DWORD_PTR result = 0;
    LRESULT ok = SendMessageTimeoutW(g_deskLv, LVM_GETNEXTITEM, (WPARAM)-1, LVNI_SELECTED,
                                     SMTO_ABORTIFHUNG | SMTO_BLOCK, 50, &result);
    if (!ok) return -1;
    return (result == (DWORD_PTR)-1) ? 0 : 1;
}

static bool IconsVisible() {
    RefreshDesktopHandles(false);
    return g_deskLv && IsWindowVisible(g_deskLv);
}

static void NotifyBalloon(const wchar_t* text) {
    if (!g_trayAdded || !g_hwnd) return;
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = g_hwnd;
    nid.uID = 1;
    nid.uFlags = NIF_INFO;
    nid.dwInfoFlags = NIIF_WARNING;
    lstrcpynW(nid.szInfoTitle, L"StartGlass", 64);
    lstrcpynW(nid.szInfo, text, 256);
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

// Toggle through Explorer's own "show desktop icons" command so the state is
// native and survives Explorer restarts; fall back to ShowWindow if needed.
static bool ApplyIconsVisible(bool show) {
    RefreshDesktopHandles(true);
    if (!g_deskLv || !g_deskDv) { Log(L"desktop icons: windows not found"); return false; }

    bool vis = IsWindowVisible(g_deskLv) != FALSE;
    if (vis == show) return true;

    DWORD_PTR r = 0;
    SetLastError(0);
    LRESULT sendOk = SendMessageTimeoutW(g_deskDv, WM_COMMAND, 0x7402, 0,
                        SMTO_ABORTIFHUNG | SMTO_BLOCK, 2000, &r);
    DWORD sendErr = GetLastError();
    Log(L"desktop icons: WM_COMMAND 0x7402 dv=%p ok=%d r=%p err=%lu",
        (void*)g_deskDv, (int)sendOk, (void*)r, (unsigned long)sendErr);

    // Access denied means UIPI dropped it: do not burn a second waiting.
    bool hopeless = (!sendOk && sendErr == ERROR_ACCESS_DENIED);
    for (int i = 0; !hopeless && i < 40; ++i) {
        if (!g_deskLv || !IsWindow(g_deskLv)) RefreshDesktopHandles(true);
        if (g_deskLv && IsWindow(g_deskLv) && ((IsWindowVisible(g_deskLv) != FALSE) == show)) {
            g_weHidIcons = !show;
            Log(L"desktop icons: native toggle ok, visible=%d", (int)show);
            return true;
        }
        Sleep(25);
    }

    // fallback: plain window visibility
    RefreshDesktopHandles(true);
    if (g_deskLv) {
        SetLastError(0);
        BOOL sw = ShowWindow(g_deskLv, show ? SW_SHOW : SW_HIDE);
        Log(L"desktop icons: ShowWindow(%d)=%d err=%lu visible_now=%d",
            (int)show, (int)sw, (unsigned long)GetLastError(),
            (int)(IsWindowVisible(g_deskLv) != FALSE));
        if ((IsWindowVisible(g_deskLv) != FALSE) == show) {
            g_weHidIcons = !show;
            return true;
        }
    }
    return false;
}

static void ToggleDesktopIcons() {
    RefreshDesktopHandles(true);
    if (!g_deskLv) { Log(L"desktop icons: desktop listview not found"); return; }
    bool vis = IconsVisible();
    Log(L"desktop icons: visible before=%d", (int)vis);
    if (!ApplyIconsVisible(!vis))
        NotifyBalloon(L"无法切换桌面图标：权限不足。请把 StartGlass.exe 放到本地普通目录后再试。");
}

static void RestoreIconsIfWeHid() {
    if (!g_weHidIcons) return;
    Log(L"desktop icons: restoring on exit");
    ApplyIconsVisible(true);
    g_weHidIcons = false;
}

// Returns true when this click completed a double-click on the bare desktop.
static bool HandleDesktopClick(POINT pt, DWORD msgTime) {
    if (!IsDesktopPoint(pt)) {
        g_prevDesktop = false;
        return false;
    }
    int sel = DesktopSelectionState();   // state BEFORE this click is processed
    bool noSel = (sel == 0);
    int halfW = GetSystemMetrics(SM_CXDOUBLECLK) / 2;
    int halfH = GetSystemMetrics(SM_CYDOUBLECLK) / 2;
    bool isDouble = g_prevDesktop && noSel
                 && (DWORD)(msgTime - g_prevTime) <= GetDoubleClickTime()
                 && abs(pt.x - g_prevPt.x) <= halfW
                 && abs(pt.y - g_prevPt.y) <= halfH;
    if (isDouble) {
        Log(L"desktop double-click at (%ld,%ld), no selection -> toggle icons", pt.x, pt.y);
        g_prevDesktop = false;
        return true;
    }
    g_prevDesktop = true;
    g_prevTime = msgTime;
    g_prevPt = pt;
    return false;
}

static LRESULT CALLBACK DeskMouseProc(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode == HC_ACTION && wParam == WM_LBUTTONDOWN) {
        MSLLHOOKSTRUCT* ms = reinterpret_cast<MSLLHOOKSTRUCT*>(lParam);
        if (HandleDesktopClick(ms->pt, ms->time)) {
            // Never touch Explorer from inside a global hook: post instead.
            PostMessageW(g_hwnd, WM_DESK_TOGGLE, 0, 0);
        }
    }
    return CallNextHookEx(g_deskHook, nCode, wParam, lParam);
}

static void DeskPollTick() {
    bool down = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
    if (down && !g_btnDown) {
        POINT pt;
        GetCursorPos(&pt);
        if (HandleDesktopClick(pt, GetTickCount())) {
            PostMessageW(g_hwnd, WM_DESK_TOGGLE, 0, 0);
        }
    }
    g_btnDown = down;
}

// ---------------------------------------------------------------------------
// Tray UI
// ---------------------------------------------------------------------------

static void UpdateTrayTooltip() {
    if (!g_trayAdded) return;
    Settings s;
    EnterCriticalSection(&g_lock);
    s = g_settings;
    LeaveCriticalSection(&g_lock);
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = g_hwnd;
    nid.uID = 1;
    nid.uFlags = NIF_TIP;
    bool iconsShown = IconsVisible();
    _snwprintf_s(nid.szTip, _countof(nid.szTip), _TRUNCATE, L"StartGlass - %ls%ls",
                 s.enabled ? L"透明效果已启用" : L"透明效果已关闭",
                 iconsShown ? L"" : L"，桌面图标已隐藏");
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

static void AddTrayIcon() {
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = g_hwnd;
    nid.uID = 1;
    nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    nid.uCallbackMessage = WM_TRAY_MSG;
    nid.hIcon = g_icon;
    _snwprintf_s(nid.szTip, _countof(nid.szTip), _TRUNCATE, L"StartGlass");
    g_trayAdded = Shell_NotifyIconW(NIM_ADD, &nid) != FALSE;
    Log(L"tray add: %s", g_trayAdded ? L"ok" : L"failed");
    UpdateTrayTooltip();
}

static void RemoveTrayIcon() {
    if (!g_trayAdded) return;
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = g_hwnd;
    nid.uID = 1;
    Shell_NotifyIconW(NIM_DELETE, &nid);
    g_trayAdded = false;
}

static void PublishSettings() {
    PublishToAllDirs();
    UpdateTrayTooltip();
}

static void ShowSettingsWindow();

// Built-in themes. Order must match IDM_THEME_BASE + index and the theme combo.
struct ThemePreset {
    const wchar_t* id;
    const wchar_t* name;
    Settings s;
};
static const ThemePreset kThemes[] = {
    { L"standard", L"标准",      { true, 1, 5,  0x202020, false, 8,  0, false, 0 } },
    { L"frosted",  L"毛玻璃",    { true, 1, 30, 0x202020, false, 12, 1, true,  0 } },
    { L"clear",    L"纯透",      { true, 0, 5,  0x202020, false, 8,  0, false, 0 } },
    { L"dark",     L"暗色",      { true, 1, 60, 0x101010, false, 10, 1, true,  20 } },
    { L"apple",    L"Apple 风",  { true, 1, 35, 0x48484A, false, 20, 1, true,  10 } },
};
static const int kThemeCount = (int)(sizeof(kThemes) / sizeof(kThemes[0]));

static int MatchTheme(const Settings& s) {
    for (int i = 0; i < kThemeCount; ++i) {
        const Settings& t = kThemes[i].s;
        if (s.enabled == t.enabled && s.mode == t.mode && s.tintOpacity == t.tintOpacity &&
            s.tintColor == t.tintColor && s.cornerRadius == t.cornerRadius &&
            s.borderWidth == t.borderWidth && s.shadow == t.shadow &&
            s.searchTransparency == t.searchTransparency)
            return i;
    }
    return -1;
}

static bool IsLowIntegrityProcess() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    DWORD needed = 0;
    GetTokenInformation(token, TokenIntegrityLevel, nullptr, 0, &needed);
    std::vector<BYTE> buf(needed);
    bool low = false;
    if (needed && GetTokenInformation(token, TokenIntegrityLevel, buf.data(), needed, &needed)) {
        auto* label = reinterpret_cast<TOKEN_MANDATORY_LABEL*>(buf.data());
        if (label->Label.Sid) {
            UCHAR sub = *GetSidSubAuthorityCount(label->Label.Sid);
            if (sub > 0) {
                DWORD rid = *GetSidSubAuthority(label->Label.Sid, sub - 1);
                low = rid < SECURITY_MANDATORY_MEDIUM_RID;
            }
        }
    }
    CloseHandle(token);
    return low;
}

static void ApplyCmd(int cmd, int arg) {
    if (cmd == CMD_EXIT) {
        DestroyWindow(g_hwnd);
        return;
    }
    if (cmd == CMD_SHOW_SETTINGS) {
        ShowSettingsWindow();
        return;
    }
    if (cmd == CMD_AUTOSTART) {
        SetAutostart(arg != 0);
        return;
    }
    if (cmd == CMD_TOGGLE_ICONS) {
        ToggleDesktopIcons();
        UpdateTrayTooltip();
        return;
    }
    if (cmd == CMD_HIDE_ICONS) {
        ApplyIconsVisible(false);
        UpdateTrayTooltip();
        return;
    }
    if (cmd == CMD_SHOW_ICONS) {
        ApplyIconsVisible(true);
        UpdateTrayTooltip();
        return;
    }
    bool changed = false;
    Settings snapshot;
    EnterCriticalSection(&g_lock);
    switch (cmd) {
    case CMD_TOGGLE:
        g_settings.enabled = !g_settings.enabled;
        changed = true;
        break;
    case CMD_ENABLE:
        if (!g_settings.enabled) { g_settings.enabled = true; changed = true; }
        break;
    case CMD_DISABLE:
        if (g_settings.enabled) { g_settings.enabled = false; changed = true; }
        break;
    case CMD_MODE:
        if (arg < 0 || arg > 1) arg = 0;
        if (g_settings.mode != arg) { g_settings.mode = arg; changed = true; }
        break;
    case CMD_OPACITY:
        if (arg < 0) arg = 0;
        if (arg > 100) arg = 100;
        if (g_settings.tintOpacity != arg) { g_settings.tintOpacity = arg; changed = true; }
        break;
    case CMD_COLOR:
        if (g_settings.tintColor != (DWORD)(arg & 0xFFFFFF)) {
            g_settings.tintColor = (DWORD)(arg & 0xFFFFFF);
            changed = true;
        }
        break;
    case CMD_LOG:
        if (g_settings.log != (arg != 0)) {
            g_settings.log = arg != 0;
            g_logOn = g_settings.log;
            changed = true;
        }
        break;
    case CMD_CORNER:
        if (arg < 0) arg = 0;
        if (arg > 32) arg = 32;
        if (g_settings.cornerRadius != arg) { g_settings.cornerRadius = arg; changed = true; }
        break;
    case CMD_BORDER:
        if (arg < 0) arg = 0;
        if (arg > 6) arg = 6;
        if (g_settings.borderWidth != arg) { g_settings.borderWidth = arg; changed = true; }
        break;
    case CMD_SHADOW:
        if (g_settings.shadow != (arg != 0)) { g_settings.shadow = arg != 0; changed = true; }
        break;
    case CMD_SEARCH:
        if (arg < 0) arg = 0;
        if (arg > 100) arg = 100;
        if (g_settings.searchTransparency != arg) { g_settings.searchTransparency = arg; changed = true; }
        break;
    case CMD_THEME:
        if (arg >= 0 && arg < kThemeCount) {
            const Settings& t = kThemes[arg].s;
            g_settings.enabled = t.enabled;
            g_settings.mode = t.mode;
            g_settings.tintOpacity = t.tintOpacity;
            g_settings.tintColor = t.tintColor;
            g_settings.cornerRadius = t.cornerRadius;
            g_settings.borderWidth = t.borderWidth;
            g_settings.shadow = t.shadow;
            g_settings.searchTransparency = t.searchTransparency;
            changed = true;
        }
        break;
    }
    snapshot = g_settings;
    LeaveCriticalSection(&g_lock);
    if (changed) {
        SaveSettings(snapshot);
        PublishSettings();
        Log(L"settings enabled=%d mode=%d tint=%d color=%06lX radius=%d border=%d shadow=%d search=%d log=%d",
            (int)snapshot.enabled, snapshot.mode, snapshot.tintOpacity,
            (unsigned long)snapshot.tintColor, snapshot.cornerRadius, snapshot.borderWidth,
            (int)snapshot.shadow, snapshot.searchTransparency, (int)snapshot.log);
    }
}

static void ShowTrayMenu() {
    Settings s;
    EnterCriticalSection(&g_lock);
    s = g_settings;
    LeaveCriticalSection(&g_lock);

    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING | (s.enabled ? MF_CHECKED : 0), IDM_ENABLE, L"启用透明效果");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | (s.mode == 0 ? MF_CHECKED : 0), IDM_MODE_CLEAR, L"完全透明");
    AppendMenuW(menu, MF_STRING | (s.mode == 1 ? MF_CHECKED : 0), IDM_MODE_ACRYLIC, L"亚克力模糊");
    HMENU sub = CreatePopupMenu();
    const int levels[] = { 1, 5, 10, 20, 30, 40, 50, 60, 70, 80 };
    for (int lv : levels) {
        wchar_t label[32];
        _snwprintf_s(label, _countof(label), _TRUNCATE, L"%d%%", lv);
        AppendMenuW(sub, MF_STRING | (s.mode == 1 && s.tintOpacity == lv ? MF_CHECKED : 0),
                    IDM_OPACITY_BASE + lv, label);
    }
    AppendMenuW(sub, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(sub, MF_STRING, IDM_OPACITY_CUSTOM, L"自定义…");
    AppendMenuW(menu, MF_POPUP, (UINT_PTR)sub, L"亚克力浓度");
    HMENU themeSub = CreatePopupMenu();
    int curTheme = MatchTheme(s);
    for (int i = 0; i < kThemeCount; ++i) {
        AppendMenuW(themeSub, MF_STRING | (curTheme == i ? MF_CHECKED : 0),
                    IDM_THEME_BASE + i, kThemes[i].name);
    }
    AppendMenuW(menu, MF_POPUP, (UINT_PTR)themeSub, L"主题");
    AppendMenuW(menu, MF_STRING, IDM_SETTINGS, L"外观设置…");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, IDM_ICONS, IconsVisible() ? L"隐藏桌面图标" : L"显示桌面图标");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | (IsAutostart() ? MF_CHECKED : 0), IDM_AUTOSTART, L"开机自启");
    AppendMenuW(menu, MF_STRING | (s.log ? MF_CHECKED : 0), IDM_LOG, L"写入日志");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, IDM_EXIT, L"退出");

    POINT pt;
    GetCursorPos(&pt);
    SetForegroundWindow(g_hwnd);
    TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN | TPM_LEFTALIGN, pt.x, pt.y, 0, g_hwnd, nullptr);
    PostMessageW(g_hwnd, WM_NULL, 0, 0);
    DestroyMenu(menu);
}

// ---------------------------------------------------------------------------
// Appearance settings window (plain Win32 controls; no dialog resources)
// ---------------------------------------------------------------------------
static HWND g_settingsWnd = nullptr;
static Settings g_settingsSnapshot;
static bool g_settingsDialogDone = false;
static bool g_settingsDialogBusy = false;
static HBRUSH g_swatchBrush = nullptr;
static DWORD g_swatchColor = 0x202020;

static DWORD ParseHexColor(const wchar_t* text, DWORD fallback) {
    while (*text == L' ' || *text == L'#' || *text == L'\t') ++text;
    wchar_t* end = nullptr;
    DWORD v = (DWORD)wcstoul(text, &end, 16);
    if (end == text) return fallback;
    return v & 0xFFFFFF;
}

static void DialogLabel(HWND hwnd, int id, const wchar_t* fmt, int v) {
    wchar_t buf[32];
    _snwprintf_s(buf, _countof(buf), _TRUNCATE, fmt, v);
    SetDlgItemTextW(hwnd, id, buf);
}

static void RefreshDialogLabels(HWND hwnd) {
    DialogLabel(hwnd, IDC_OPACITY_LABEL, L"%d%%",
                (int)SendDlgItemMessageW(hwnd, IDC_OPACITY_SLIDER, TBM_GETPOS, 0, 0));
    DialogLabel(hwnd, IDC_CORNER_LABEL, L"%d",
                (int)SendDlgItemMessageW(hwnd, IDC_CORNER_SLIDER, TBM_GETPOS, 0, 0));
    DialogLabel(hwnd, IDC_BORDER_LABEL, L"%d",
                (int)SendDlgItemMessageW(hwnd, IDC_BORDER_SLIDER, TBM_GETPOS, 0, 0));
    DialogLabel(hwnd, IDC_SEARCH_LABEL, L"%d%%",
                (int)SendDlgItemMessageW(hwnd, IDC_SEARCH_SLIDER, TBM_GETPOS, 0, 0));
}

static int AddComboItem(HWND combo, const wchar_t* text) {
    return (int)SendMessageW(combo, CB_ADDSTRING, 0, (LPARAM)text);
}

static void SettingsToControls(HWND hwnd, const Settings& s) {
    SendDlgItemMessageW(hwnd, IDC_ENABLE, BM_SETCHECK, s.enabled ? BST_CHECKED : BST_UNCHECKED, 0);
    SendDlgItemMessageW(hwnd, IDC_MODE, CB_SETCURSEL, s.mode ? 1 : 0, 0);
    SendDlgItemMessageW(hwnd, IDC_OPACITY_SLIDER, TBM_SETPOS, TRUE, s.tintOpacity);
    wchar_t col[16];
    _snwprintf_s(col, _countof(col), _TRUNCATE, L"%06lX", (unsigned long)(s.tintColor & 0xFFFFFF));
    SetDlgItemTextW(hwnd, IDC_COLOR_EDIT, col);
    SendDlgItemMessageW(hwnd, IDC_CORNER_SLIDER, TBM_SETPOS, TRUE, s.cornerRadius);
    SendDlgItemMessageW(hwnd, IDC_BORDER_SLIDER, TBM_SETPOS, TRUE, s.borderWidth);
    SendDlgItemMessageW(hwnd, IDC_SHADOW, BM_SETCHECK, s.shadow ? BST_CHECKED : BST_UNCHECKED, 0);
    SendDlgItemMessageW(hwnd, IDC_SEARCH_SLIDER, TBM_SETPOS, TRUE, s.searchTransparency);
    int ti = MatchTheme(s);
    SendDlgItemMessageW(hwnd, IDC_THEME, CB_SETCURSEL, ti < 0 ? 0 : ti + 1, 0);
}

static void SettingsControlsToState(HWND hwnd, Settings& s) {
    s.enabled = SendDlgItemMessageW(hwnd, IDC_ENABLE, BM_GETCHECK, 0, 0) == BST_CHECKED;
    int mode = (int)SendDlgItemMessageW(hwnd, IDC_MODE, CB_GETCURSEL, 0, 0);
    s.mode = mode == 1 ? 1 : 0;
    s.tintOpacity = (int)SendDlgItemMessageW(hwnd, IDC_OPACITY_SLIDER, TBM_GETPOS, 0, 0);
    wchar_t col[32] = {};
    GetDlgItemTextW(hwnd, IDC_COLOR_EDIT, col, _countof(col));
    s.tintColor = ParseHexColor(col, s.tintColor);
    s.cornerRadius = (int)SendDlgItemMessageW(hwnd, IDC_CORNER_SLIDER, TBM_GETPOS, 0, 0);
    s.borderWidth = (int)SendDlgItemMessageW(hwnd, IDC_BORDER_SLIDER, TBM_GETPOS, 0, 0);
    s.shadow = SendDlgItemMessageW(hwnd, IDC_SHADOW, BM_GETCHECK, 0, 0) == BST_CHECKED;
    s.searchTransparency = (int)SendDlgItemMessageW(hwnd, IDC_SEARCH_SLIDER, TBM_GETPOS, 0, 0);
}

static void SettingsPreview(HWND hwnd) {
    if (g_settingsDialogBusy) return;
    Settings ns;
    EnterCriticalSection(&g_lock);
    ns = g_settings;
    LeaveCriticalSection(&g_lock);
    SettingsControlsToState(hwnd, ns);
    EnterCriticalSection(&g_lock);
    g_settings = ns;
    LeaveCriticalSection(&g_lock);
    g_settingsDialogBusy = true;
    int ti = MatchTheme(ns);
    SendDlgItemMessageW(hwnd, IDC_THEME, CB_SETCURSEL, ti < 0 ? 0 : ti + 1, 0);
    g_settingsDialogBusy = false;
    PublishSettings();
    RefreshDialogLabels(hwnd);
    InvalidateRect(GetDlgItem(hwnd, IDC_COLOR_SWATCH), nullptr, TRUE);
}

static void ApplyThemeToDialog(HWND hwnd, const Settings& theme) {
    Settings ns;
    EnterCriticalSection(&g_lock);
    ns = g_settings;
    LeaveCriticalSection(&g_lock);
    ns.enabled = true;
    ns.mode = theme.mode;
    ns.tintOpacity = theme.tintOpacity;
    ns.tintColor = theme.tintColor;
    ns.cornerRadius = theme.cornerRadius;
    ns.borderWidth = theme.borderWidth;
    ns.shadow = theme.shadow;
    ns.searchTransparency = theme.searchTransparency;
    g_settingsDialogBusy = true;
    SettingsToControls(hwnd, ns);
    g_settingsDialogBusy = false;
    EnterCriticalSection(&g_lock);
    g_settings = ns;
    LeaveCriticalSection(&g_lock);
    PublishSettings();
    RefreshDialogLabels(hwnd);
    InvalidateRect(GetDlgItem(hwnd, IDC_COLOR_SWATCH), nullptr, TRUE);
}

static LRESULT CALLBACK SettingsWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        g_settingsDialogBusy = true;
        auto mk = [hwnd](const wchar_t* cls, const wchar_t* text, DWORD style, int x, int y,
                         int w, int h, int id) -> HWND {
            HWND c = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, x, y, w, h,
                                     hwnd, (HMENU)(INT_PTR)id, g_hInst, nullptr);
            if (c) SendMessageW(c, WM_SETFONT, (WPARAM)GetStockObject(DEFAULT_GUI_FONT), TRUE);
            return c;
        };
        mk(L"STATIC", L"主题", 0, 20, 16, 60, 18, 0);
        HWND hTheme = mk(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, 84, 12, 180, 200, IDC_THEME);
        AddComboItem(hTheme, L"自定义");
        for (int i = 0; i < kThemeCount; ++i) AddComboItem(hTheme, kThemes[i].name);
        mk(L"BUTTON", L"启用透明效果", BS_AUTOCHECKBOX | WS_TABSTOP, 84, 44, 140, 20, IDC_ENABLE);
        mk(L"STATIC", L"背景模式", 0, 20, 74, 60, 18, 0);
        HWND hMode = mk(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, 84, 70, 140, 120, IDC_MODE);
        AddComboItem(hMode, L"完全透明");
        AddComboItem(hMode, L"亚克力模糊");
        mk(L"STATIC", L"亚克力浓度", 0, 20, 108, 72, 18, 0);
        HWND hOp = mk(TRACKBAR_CLASSW, L"", TBS_HORZ | TBS_AUTOTICKS | TBS_TOOLTIPS | WS_TABSTOP,
                      96, 102, 240, 28, IDC_OPACITY_SLIDER);
        SendMessageW(hOp, TBM_SETRANGE, TRUE, MAKELONG(1, 100));
        SendMessageW(hOp, TBM_SETTICFREQ, 10, 0);
        mk(L"STATIC", L"5%", 0, 348, 108, 50, 18, IDC_OPACITY_LABEL);
        mk(L"STATIC", L"色调颜色", 0, 20, 144, 60, 18, 0);
        mk(L"EDIT", L"", ES_UPPERCASE | ES_AUTOHSCROLL | WS_TABSTOP, 84, 140, 80, 22, IDC_COLOR_EDIT);
        mk(L"BUTTON", L"选择…", BS_PUSHBUTTON | WS_TABSTOP, 170, 139, 64, 24, IDC_COLOR_BTN);
        mk(L"STATIC", L"", SS_SUNKEN, 242, 141, 44, 20, IDC_COLOR_SWATCH);
        mk(L"STATIC", L"圆角半径", 0, 20, 176, 72, 18, 0);
        HWND hCorner = mk(TRACKBAR_CLASSW, L"", TBS_HORZ | TBS_AUTOTICKS | TBS_TOOLTIPS | WS_TABSTOP,
                          96, 170, 240, 28, IDC_CORNER_SLIDER);
        SendMessageW(hCorner, TBM_SETRANGE, TRUE, MAKELONG(0, 32));
        SendMessageW(hCorner, TBM_SETTICFREQ, 4, 0);
        mk(L"STATIC", L"8", 0, 348, 176, 50, 18, IDC_CORNER_LABEL);
        mk(L"STATIC", L"边框宽度", 0, 20, 208, 72, 18, 0);
        HWND hBorder = mk(TRACKBAR_CLASSW, L"", TBS_HORZ | TBS_AUTOTICKS | TBS_TOOLTIPS | WS_TABSTOP,
                          96, 202, 240, 28, IDC_BORDER_SLIDER);
        SendMessageW(hBorder, TBM_SETRANGE, TRUE, MAKELONG(0, 6));
        SendMessageW(hBorder, TBM_SETTICFREQ, 1, 0);
        mk(L"STATIC", L"0", 0, 348, 208, 50, 18, IDC_BORDER_LABEL);
        mk(L"BUTTON", L"添加阴影", BS_AUTOCHECKBOX | WS_TABSTOP, 84, 234, 140, 20, IDC_SHADOW);
        mk(L"STATIC", L"搜索框透明度", 0, 20, 268, 84, 18, 0);
        HWND hSearch = mk(TRACKBAR_CLASSW, L"", TBS_HORZ | TBS_AUTOTICKS | TBS_TOOLTIPS | WS_TABSTOP,
                          108, 262, 228, 28, IDC_SEARCH_SLIDER);
        SendMessageW(hSearch, TBM_SETRANGE, TRUE, MAKELONG(0, 100));
        SendMessageW(hSearch, TBM_SETTICFREQ, 10, 0);
        mk(L"STATIC", L"0%", 0, 348, 268, 50, 18, IDC_SEARCH_LABEL);
        mk(L"BUTTON", L"恢复默认", BS_PUSHBUTTON | WS_TABSTOP, 20, 306, 84, 26, IDC_RESET);
        mk(L"BUTTON", L"取消", BS_PUSHBUTTON | WS_TABSTOP, 296, 306, 64, 26, IDCANCEL);
        mk(L"BUTTON", L"确定", BS_DEFPUSHBUTTON | WS_TABSTOP, 366, 306, 64, 26, IDOK);
        EnterCriticalSection(&g_lock);
        Settings cur = g_settings;
        LeaveCriticalSection(&g_lock);
        SettingsToControls(hwnd, cur);
        g_settingsDialogBusy = false;
        RefreshDialogLabels(hwnd);
        return 0;
    }
    case WM_CTLCOLORSTATIC: {
        if ((HWND)lp == GetDlgItem(hwnd, IDC_COLOR_SWATCH)) {
            wchar_t t[32] = {};
            GetDlgItemTextW(hwnd, IDC_COLOR_EDIT, t, _countof(t));
            DWORD c = ParseHexColor(t, g_swatchColor);
            if (!g_swatchBrush || c != g_swatchColor) {
                if (g_swatchBrush) DeleteObject(g_swatchBrush);
                g_swatchColor = c;
                g_swatchBrush = CreateSolidBrush(RGB((c >> 16) & 0xFF, (c >> 8) & 0xFF, c & 0xFF));
            }
            SetBkColor((HDC)wp, RGB((c >> 16) & 0xFF, (c >> 8) & 0xFF, c & 0xFF));
            return (LRESULT)g_swatchBrush;
        }
        break;
    }
    case WM_HSCROLL: {
        HWND ctl = (HWND)lp;
        if (ctl && !g_settingsDialogBusy) {
            int id = GetDlgCtrlID(ctl);
            if (id == IDC_OPACITY_SLIDER || id == IDC_CORNER_SLIDER ||
                id == IDC_BORDER_SLIDER || id == IDC_SEARCH_SLIDER) {
                SettingsPreview(hwnd);
            }
        }
        return 0;
    }
    case WM_COMMAND: {
        if (g_settingsDialogBusy) return 0;
        int id = LOWORD(wp);
        int code = HIWORD(wp);
        if (id == IDC_THEME && code == CBN_SELCHANGE) {
            int idx = (int)SendDlgItemMessageW(hwnd, IDC_THEME, CB_GETCURSEL, 0, 0);
            if (idx >= 1 && idx <= kThemeCount) {
                ApplyThemeToDialog(hwnd, kThemes[idx - 1].s);
            } else {
                int ti = MatchTheme([&]() {
                    Settings s;
                    EnterCriticalSection(&g_lock);
                    s = g_settings;
                    LeaveCriticalSection(&g_lock);
                    return s;
                }());
                g_settingsDialogBusy = true;
                SendDlgItemMessageW(hwnd, IDC_THEME, CB_SETCURSEL, ti < 0 ? 0 : ti + 1, 0);
                g_settingsDialogBusy = false;
            }
            return 0;
        }
        if (id == IDC_MODE && code == CBN_SELCHANGE) { SettingsPreview(hwnd); return 0; }
        if (id == IDC_COLOR_EDIT && code == EN_CHANGE) { SettingsPreview(hwnd); return 0; }
        if (code == BN_CLICKED) {
            if (id == IDC_ENABLE || id == IDC_SHADOW) { SettingsPreview(hwnd); return 0; }
            if (id == IDC_COLOR_BTN) {
                wchar_t t[32] = {};
                GetDlgItemTextW(hwnd, IDC_COLOR_EDIT, t, _countof(t));
                DWORD c = ParseHexColor(t, 0x202020);
                CHOOSECOLORW cc{};
                cc.lStructSize = sizeof(cc);
                cc.hwndOwner = hwnd;
                static COLORREF custom[16] = {};
                cc.lpCustColors = custom;
                cc.rgbResult = RGB((c >> 16) & 0xFF, (c >> 8) & 0xFF, c & 0xFF);
                cc.Flags = CC_FULLOPEN | CC_RGBINIT;
                if (ChooseColorW(&cc)) {
                    wchar_t buf[16];
                    _snwprintf_s(buf, _countof(buf), _TRUNCATE, L"%02X%02X%02X",
                                 GetRValue(cc.rgbResult), GetGValue(cc.rgbResult), GetBValue(cc.rgbResult));
                    g_settingsDialogBusy = true;
                    SetDlgItemTextW(hwnd, IDC_COLOR_EDIT, buf);
                    g_settingsDialogBusy = false;
                    SettingsPreview(hwnd);
                }
                return 0;
            }
            if (id == IDC_RESET) {
                ApplyThemeToDialog(hwnd, kThemes[0].s);
                return 0;
            }
            if (id == IDOK) {
                Settings ns;
                EnterCriticalSection(&g_lock);
                ns = g_settings;
                LeaveCriticalSection(&g_lock);
                SettingsControlsToState(hwnd, ns);
                EnterCriticalSection(&g_lock);
                g_settings = ns;
                LeaveCriticalSection(&g_lock);
                SaveSettings(ns);
                PublishSettings();
                g_settingsDialogDone = true;
                DestroyWindow(hwnd);
                return 0;
            }
            if (id == IDCANCEL) {
                EnterCriticalSection(&g_lock);
                g_settings = g_settingsSnapshot;
                LeaveCriticalSection(&g_lock);
                PublishSettings();
                g_settingsDialogDone = true;
                DestroyWindow(hwnd);
                return 0;
            }
        }
        return 0;
    }
    case WM_CLOSE:
        PostMessageW(hwnd, WM_COMMAND, IDCANCEL, 0);
        return 0;
    case WM_DESTROY:
        if (!g_settingsDialogDone) {
            EnterCriticalSection(&g_lock);
            g_settings = g_settingsSnapshot;
            LeaveCriticalSection(&g_lock);
            PublishSettings();
        }
        if (g_swatchBrush) { DeleteObject(g_swatchBrush); g_swatchBrush = nullptr; }
        g_settingsWnd = nullptr;
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void ShowSettingsWindow() {
    if (g_settingsWnd) {
        // Raise reliably: on this system a plain HWND_TOP raise is a no-op for
        // this window, but topmost-then-notopmost moves it to the top band.
        SetWindowPos(g_settingsWnd, HWND_TOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
        SetWindowPos(g_settingsWnd, HWND_NOTOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
        SetForegroundWindow(g_settingsWnd);
        return;
    }
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = SettingsWndProc;
    wc.hInstance = g_hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = L"StartGlassSettingsWindow";
    wc.hIcon = g_icon;
    RegisterClassExW(&wc);
    EnterCriticalSection(&g_lock);
    g_settingsSnapshot = g_settings;
    LeaveCriticalSection(&g_lock);
    g_settingsDialogDone = false;
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
    RECT rc = { 0, 0, 450, 350 };
    AdjustWindowRectEx(&rc, style, FALSE, 0);
    int w = rc.right - rc.left, h = rc.bottom - rc.top;
    int x = (GetSystemMetrics(SM_CXSCREEN) - w) / 2;
    int y = (GetSystemMetrics(SM_CYSCREEN) - h) / 2;
    g_settingsWnd = CreateWindowExW(WS_EX_APPWINDOW, L"StartGlassSettingsWindow",
                                    L"StartGlass 外观设置", style, x, y, w, h,
                                    nullptr, nullptr, g_hInst, nullptr);
    if (g_settingsWnd) {
        // A window first created hidden keeps a bottom z-order position, and a
        // plain HWND_TOP raise is a no-op here; topmost-then-notopmost works.
        SetWindowPos(g_settingsWnd, HWND_TOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
        SetWindowPos(g_settingsWnd, HWND_NOTOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
        UpdateWindow(g_settingsWnd);
        SetForegroundWindow(g_settingsWnd);
    }
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_TRAY_MSG) {
        if (lp == WM_RBUTTONUP || lp == WM_CONTEXTMENU) {
            ShowTrayMenu();
        } else if (lp == WM_LBUTTONDBLCLK) {
            ApplyCmd(CMD_TOGGLE, 0);
        }
        return 0;
    }
    if (msg == WM_APP_CMD) {
        ApplyCmd((int)wp, (int)lp);
        return 0;
    }
    if (msg == WM_COMMAND) {
        int id = LOWORD(wp);
        if (id == IDM_ENABLE) ApplyCmd(CMD_TOGGLE, 0);
        else if (id == IDM_MODE_CLEAR) ApplyCmd(CMD_MODE, 0);
        else if (id == IDM_MODE_ACRYLIC) ApplyCmd(CMD_MODE, 1);
        else if (id >= IDM_OPACITY_BASE && id <= IDM_OPACITY_BASE + 100) ApplyCmd(CMD_OPACITY, id - IDM_OPACITY_BASE);
        else if (id == IDM_ICONS) ApplyCmd(CMD_TOGGLE_ICONS, 0);
        else if (id == IDM_AUTOSTART) ApplyCmd(CMD_AUTOSTART, IsAutostart() ? 0 : 1);
        else if (id == IDM_LOG) {
            bool on;
            EnterCriticalSection(&g_lock);
            on = g_settings.log;
            LeaveCriticalSection(&g_lock);
            ApplyCmd(CMD_LOG, on ? 0 : 1);
        } else if (id >= IDM_THEME_BASE + 1 && id <= IDM_THEME_BASE + kThemeCount) {
            ApplyCmd(CMD_THEME, id - IDM_THEME_BASE - 1);
        } else if (id == IDM_SETTINGS || id == IDM_OPACITY_CUSTOM) {
            ApplyCmd(CMD_SHOW_SETTINGS, 0);
        } else if (id == IDM_EXIT) ApplyCmd(CMD_EXIT, 0);
        return 0;
    }
    if (g_wmTaskbarCreated != 0 && msg == g_wmTaskbarCreated) {
        g_trayAdded = false;
        RefreshDesktopHandles(true);
        AddTrayIcon();
        return 0;
    }
    if (msg == WM_DESK_TOGGLE) {
        ToggleDesktopIcons();
        UpdateTrayTooltip();
        return 0;
    }
    switch (msg) {
    case WM_QUERYENDSESSION:
        RestoreIconsIfWeHid();
        return TRUE;
    case WM_ENDSESSION:
        if (wp != 0) {
            RestoreIconsIfWeHid();
            g_active = false;
            PublishSettings();
        }
        return 0;
    case WM_TIMER:
        if (wp == TIMER_DESK_POLL && g_deskPollMode) DeskPollTick();
        return 0;
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        RestoreIconsIfWeHid();
        if (g_deskHook) { UnhookWindowsHookEx(g_deskHook); g_deskHook = nullptr; }
        g_running = false;
        g_active = false;
        PublishToAllDirs();
        RemoveTrayIcon();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int) {
    g_hInst = hInst;
    InitializeCriticalSection(&g_lock);
    INITCOMMONCONTROLSEX icc{};
    icc.dwSize = sizeof(icc);
    icc.dwICC = ICC_BAR_CLASSES | ICC_STANDARD_CLASSES | ICC_WIN95_CLASSES;
    InitCommonControlsEx(&icc);

    if (IsLowIntegrityProcess()) {
        MessageBoxW(nullptr,
                    L"StartGlass 正在以低完整性级别（Low IL）运行，无法访问开始菜单进程，托盘图标也可能无法显示。\n\n"
                    L"这通常是因为程序位于受限制的目录（例如开发工作区、沙箱目录）。\n"
                    L"请把 StartGlass.exe 复制到本地普通目录后再运行，例如：\n"
                    L"%LOCALAPPDATA%\\StartGlass\\StartGlass.exe",
                    L"StartGlass", MB_ICONWARNING | MB_OK | MB_SETFOREGROUND);
        return 1;
    }

    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);

    std::vector<std::pair<int, int>> cmds;
    bool cliAutostart = false, cliNoAutostart = false, cliLog = false, cliNoLog = false;
    bool cliExit = false;
    bool cliShowSettings = false;
    bool cliIconCmd = false;
    bool hasNonIconArg = false;
    std::wstring logFileArg;

    for (int i = 1; i < argc; ++i) {
        std::wstring a = argv[i];
        if (a == L"--toggle") { cmds.push_back({ CMD_TOGGLE, 0 }); hasNonIconArg = true; }
        else if (a == L"--enable") { cmds.push_back({ CMD_ENABLE, 0 }); hasNonIconArg = true; }
        else if (a == L"--disable") { cmds.push_back({ CMD_DISABLE, 0 }); hasNonIconArg = true; }
        else if (a == L"--mode" && i + 1 < argc) {
            std::wstring m = argv[++i];
            int v = (m == L"acrylic" || m == L"1") ? 1 : 0;
            cmds.push_back({ CMD_MODE, v });
            hasNonIconArg = true;
        } else if (a == L"--opacity" && i + 1 < argc) {
            cmds.push_back({ CMD_OPACITY, _wtoi(argv[++i]) });
            hasNonIconArg = true;
        } else if (a == L"--color" && i + 1 < argc) {
            wchar_t* end = nullptr;
            DWORD c = (DWORD)wcstoul(argv[++i], &end, 16);
            cmds.push_back({ CMD_COLOR, (int)(c & 0xFFFFFF) });
            hasNonIconArg = true;
        } else if (a == L"--log") { cliLog = true; hasNonIconArg = true; }
        else if (a == L"--nolog") { cliNoLog = true; hasNonIconArg = true; }
        else if (a == L"--autostart") { cliAutostart = true; hasNonIconArg = true; }
        else if (a == L"--no-autostart") { cliNoAutostart = true; hasNonIconArg = true; }
        else if (a == L"--exit") { cliExit = true; hasNonIconArg = true; }
        else if (a == L"--logfile" && i + 1 < argc) { logFileArg = argv[++i]; hasNonIconArg = true; }
        else if (a == L"--toggle-icons") { cmds.push_back({ CMD_TOGGLE_ICONS, 0 }); cliIconCmd = true; }
        else if (a == L"--hide-icons") { cmds.push_back({ CMD_HIDE_ICONS, 0 }); cliIconCmd = true; }
        else if (a == L"--show-icons") { cmds.push_back({ CMD_SHOW_ICONS, 0 }); cliIconCmd = true; }
        else if (a == L"--theme" && i + 1 < argc) {
            std::wstring id = argv[++i];
            for (int t = 0; t < kThemeCount; ++t) {
                if (id == kThemes[t].id) { cmds.push_back({ CMD_THEME, t }); hasNonIconArg = true; break; }
            }
        } else if (a == L"--radius" && i + 1 < argc) {
            cmds.push_back({ CMD_CORNER, _wtoi(argv[++i]) }); hasNonIconArg = true;
        } else if (a == L"--border" && i + 1 < argc) {
            cmds.push_back({ CMD_BORDER, _wtoi(argv[++i]) }); hasNonIconArg = true;
        } else if (a == L"--shadow") { cmds.push_back({ CMD_SHADOW, 1 }); hasNonIconArg = true; }
        else if (a == L"--noshadow") { cmds.push_back({ CMD_SHADOW, 0 }); hasNonIconArg = true; }
        else if (a == L"--search" && i + 1 < argc) {
            cmds.push_back({ CMD_SEARCH, _wtoi(argv[++i]) }); hasNonIconArg = true;
        } else if (a == L"--show-settings") { cliShowSettings = true; hasNonIconArg = true; }
    }
    if (argc > 0) LocalFree(argv);

    // Single instance: forward commands to the running host.
    g_mutex = CreateMutexW(nullptr, FALSE, kMutexName);
    if (g_mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND hwnd = FindWindowW(kClassName, nullptr);
        if (hwnd) {
            if (cliExit) SendMessageW(hwnd, WM_APP_CMD, CMD_EXIT, 0);
            for (const auto& c : cmds) SendMessageW(hwnd, WM_APP_CMD, (WPARAM)c.first, (LPARAM)c.second);
            if (cliShowSettings) SendMessageW(hwnd, WM_APP_CMD, CMD_SHOW_SETTINGS, 0);
            if (cliLog) SendMessageW(hwnd, WM_APP_CMD, CMD_LOG, 1);
            if (cliNoLog) SendMessageW(hwnd, WM_APP_CMD, CMD_LOG, 0);
            if (cliAutostart) SetAutostart(true);
            if (cliNoAutostart) SetAutostart(false);
        } else if (cliAutostart) {
            SetAutostart(true);
        } else if (cliNoAutostart) {
            SetAutostart(false);
        }
        return 0;
    }

    // Log file path.
    {
        wchar_t base[MAX_PATH] = {};
        if (!logFileArg.empty()) {
            g_logPath = logFileArg;
        } else {
            DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
            std::wstring dir = (n > 0 && n < MAX_PATH) ? base : L".";
            dir += L"\\StartGlass";
            CreateDirectoryW(dir.c_str(), nullptr);
            g_logPath = dir + L"\\host.log";
        }
        if (g_logPath.size() < MAX_PATH) {
            wchar_t dir[MAX_PATH] = {};
            wcsncpy_s(dir, g_logPath.c_str(), _TRUNCATE);
            wchar_t* p = wcsrchr(dir, L'\\');
            if (p) { *p = 0; CreateDirectoryW(dir, nullptr); }
        }
    }

    // Load + apply CLI to settings.
    Settings s = LoadSettings();
    for (const auto& c : cmds) {
        switch (c.first) {
        case CMD_TOGGLE: s.enabled = !s.enabled; break;
        case CMD_ENABLE: s.enabled = true; break;
        case CMD_DISABLE: s.enabled = false; break;
        case CMD_MODE: s.mode = c.second; break;
        case CMD_OPACITY: s.tintOpacity = c.second; break;
        case CMD_COLOR: s.tintColor = (DWORD)c.second; break;
        case CMD_CORNER: s.cornerRadius = c.second; break;
        case CMD_BORDER: s.borderWidth = c.second; break;
        case CMD_SHADOW: s.shadow = c.second != 0; break;
        case CMD_SEARCH: s.searchTransparency = c.second; break;
        case CMD_THEME:
            if (c.second >= 0 && c.second < kThemeCount) {
                const Settings& t = kThemes[c.second].s;
                s.enabled = t.enabled;
                s.mode = t.mode;
                s.tintOpacity = t.tintOpacity;
                s.tintColor = t.tintColor;
                s.cornerRadius = t.cornerRadius;
                s.borderWidth = t.borderWidth;
                s.shadow = t.shadow;
                s.searchTransparency = t.searchTransparency;
            }
            break;
        }
    }
    if (cliLog) s.log = true;
    if (cliNoLog) s.log = false;
    ClampSettings(s);
    g_settings = s;
    g_logOn = s.log;
    SaveSettings(s);
    if (cliAutostart) SetAutostart(true);
    if (cliNoAutostart) SetAutostart(false);

    if (cliExit) {
        Log(L"no running instance to exit");
        return 0;
    }
    if (cliIconCmd) {
        for (const auto& c : cmds) {
            if (c.first == CMD_TOGGLE_ICONS || c.first == CMD_HIDE_ICONS ||
                c.first == CMD_SHOW_ICONS) {
                ApplyCmd(c.first, 0);
            }
        }
        if (!hasNonIconArg) return 0;
    }

    // DeskHide is superseded by StartGlass: stop the old instance (its clean
    // exit restores icons it hid) and drop its autostart entry so only one
    // tray icon remains.
    {
        HWND oldDeskHide = FindWindowW(L"DeskHideMainWindow", nullptr);
        if (oldDeskHide) {
            PostMessageW(oldDeskHide, WM_CLOSE, 0, 0);
            Log(L"migration: asked old DeskHide instance to exit");
        }
        HKEY rk = nullptr;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_SET_VALUE, &rk) == ERROR_SUCCESS) {
            if (RegDeleteValueW(rk, L"DeskHide") == ERROR_SUCCESS)
                Log(L"migration: removed old DeskHide autostart entry");
            RegCloseKey(rk);
        }
    }

    g_icon = reinterpret_cast<HICON>(LoadImageW(hInst, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON,
                                               GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0));
    if (!g_icon) g_icon = LoadIconW(nullptr, IDI_APPLICATION);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.lpszClassName = kClassName;
    wc.hIcon = g_icon;
    RegisterClassExW(&wc);
    g_hwnd = CreateWindowExW(WS_EX_TOOLWINDOW, kClassName, L"StartGlass", WS_POPUP,
                             0, 0, 0, 0, nullptr, nullptr, hInst, nullptr);
    if (!g_hwnd) {
        Log(L"CreateWindowEx failed %lu", GetLastError());
        return 1;
    }
    g_wmTaskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    AddTrayIcon();
    for (int i = 0; i < 20 && !g_trayAdded; ++i) {
        Sleep(250);
        AddTrayIcon();
    }
    if (!g_trayAdded) {
        MessageBoxW(nullptr,
                    L"StartGlass 无法在任务栏通知区域创建托盘图标。\n\n"
                    L"请确认资源管理器（explorer.exe）正在运行；若使用了屏蔽托盘程序的安全软件，请放行后重试。",
                    L"StartGlass", MB_ICONERROR | MB_OK | MB_SETFOREGROUND);
        DestroyWindow(g_hwnd);
        return 1;
    }

    HANDLE th = CreateThread(nullptr, 0, &WatcherProc, nullptr, 0, nullptr);
    if (th) CloseHandle(th);

    g_deskHook = SetWindowsHookExW(WH_MOUSE_LL, DeskMouseProc, hInst, 0);
    if (!g_deskHook) {
        Log(L"desktop hook failed (%lu), falling back to polling", GetLastError());
        g_deskPollMode = true;
        SetTimer(g_hwnd, TIMER_DESK_POLL, 10, nullptr);
    } else {
        Log(L"desktop hook installed");
    }

    g_active = true;
    PublishSettings();
    Log(L"host started: enabled=%d mode=%d tint=%d color=%06lX radius=%d border=%d shadow=%d search=%d log=%d",
        (int)s.enabled, s.mode, s.tintOpacity, (unsigned long)s.tintColor, s.cornerRadius,
        s.borderWidth, (int)s.shadow, s.searchTransparency, (int)s.log);

    if (cliShowSettings) PostMessageW(g_hwnd, WM_APP_CMD, CMD_SHOW_SETTINGS, 0);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}
