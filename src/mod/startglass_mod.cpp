// StartGlassMod - makes the Windows 11 Start menu transparent / acrylic.
// Injected into SearchHost.exe (Win11 24H2+) or StartMenuExperienceHost.exe.
// Technique: XAML diagnostics TAP (InitializeXamlDiagnosticsEx + IVisualTreeServiceCallback2).

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <unknwn.h>
#include <ole2.h>
#include <ocidl.h>
#include <weakreference.h>
#include <xamlom.h>
#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.UI.h>
#include <winrt/Windows.UI.Xaml.h>
#include <winrt/Windows.UI.Xaml.Controls.h>
#include <winrt/Windows.UI.Xaml.Media.h>
#include <winrt/Windows.System.h>
#include "MinHook.h"
#include <chrono>
#include <vector>
#include <string>
#include <cstdio>
#include <cstdarg>
#include <algorithm>
#include <atomic>
#include <cmath>

namespace wf = winrt::Windows::Foundation;
namespace wux = winrt::Windows::UI::Xaml;
namespace wuim = winrt::Windows::UI::Xaml::Media;
namespace wus = winrt::Windows::System;

static constexpr CLSID CLSID_StartGlassTAP = { 0x7b8d4e0a, 0x6c3f, 0x4c9e, { 0x9a, 0x1b, 0x3f, 0x5d, 0x2e, 0x7c, 0x8a, 0x91 } };
static constexpr GUID IID_IXamlDiagnosticsTestHooks = { 0x735941a2, 0x3ee3, 0x495a, { 0x8d, 0xa9, 0x97, 0x26, 0x27, 0x00, 0x30, 0x75 } };

struct IXamlDiagnosticsTestHooks : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE UnregisterInstance(InstanceHandle handle) = 0;
    virtual HRESULT STDMETHODCALLTYPE TryGetDispatcherQueueForObject(InstanceHandle handle, void** dispatcherQueue) = 0;
};

// ---------------------------------------------------------------------------
// Logging
// ---------------------------------------------------------------------------

static std::atomic<bool> g_logOn{ false };
static std::wstring g_logPath;
static SRWLOCK g_logLock = SRWLOCK_INIT;

static void InitLogPath() {
    wchar_t buf[MAX_PATH] = {};
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH);
    std::wstring dir = (n > 0 && n < MAX_PATH) ? std::wstring(buf) : std::wstring(L"C:\\Windows\\Temp");
    dir += L"\\StartGlass";
    CreateDirectoryW(dir.c_str(), nullptr);
    g_logPath = dir + L"\\mod.log";
}

static void Log(const wchar_t* fmt, ...) {
    if (!g_logOn.load(std::memory_order_relaxed)) return;
    wchar_t msg[1024];
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf_s(msg, _countof(msg), _TRUNCATE, fmt, ap);
    va_end(ap);
    SYSTEMTIME st;
    GetLocalTime(&st);
    wchar_t line[1200];
    _snwprintf_s(line, _countof(line), _TRUNCATE, L"%02u:%02u:%02u.%03u [t%lu] %ls\r\n",
                 st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, GetCurrentThreadId(), msg);
    AcquireSRWLockExclusive(&g_logLock);
    HANDLE h = CreateFileW(g_logPath.c_str(), FILE_APPEND_DATA,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        DWORD w = 0;
        WriteFile(h, line, (DWORD)(wcslen(line) * sizeof(wchar_t)), &w, nullptr);
        CloseHandle(h);
    }
    ReleaseSRWLockExclusive(&g_logLock);
}

// ---------------------------------------------------------------------------
// Settings (HKCU\Software\StartGlass)
// ---------------------------------------------------------------------------

struct Settings {
    bool enabled = true;
    bool active = false;
    bool log = false;
    int mode = 0;            // 0 = clear (fully transparent), 1 = acrylic
    int tintOpacity = 40;    // 0..100
    DWORD tintColor = 0x202020;
};

static DWORD RegReadDword(HKEY key, const wchar_t* name, DWORD def) {
    DWORD v = def, sz = sizeof(v), type = 0;
    if (RegQueryValueExW(key, name, nullptr, &type, reinterpret_cast<LPBYTE>(&v), &sz) != ERROR_SUCCESS ||
        type != REG_DWORD || sz != sizeof(v)) {
        return def;
    }
    return v;
}

static Settings LoadSettings() {
    Settings s;
    // Primary source: config.bin written by the host into
    // %LOCALAPPDATA%\StartGlass (inside AppContainer processes this is the
    // package's AC folder, which the user-level host can write to).
    bool loaded = false;
    {
        wchar_t buf[MAX_PATH] = {};
        DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH);
        if (n > 0 && n < MAX_PATH) {
            std::wstring path = std::wstring(buf) + L"\\StartGlass\\config.bin";
            HANDLE h = CreateFileW(path.c_str(), GENERIC_READ,
                                   FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                   nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (h != INVALID_HANDLE_VALUE) {
                struct Raw {
                    DWORD magic, version, size, seq, enabled, active, mode, tintOpacity, tintColor, log;
                };
                Raw r{};
                DWORD got = 0;
                bool ok = ReadFile(h, &r, sizeof(r), &got, nullptr) == TRUE &&
                          got >= sizeof(r) && r.magic == 0x31434753 && r.version == 1;
                CloseHandle(h);
                if (ok) {
                    s.enabled = r.enabled != 0;
                    s.active = r.active != 0;
                    s.mode = (int)r.mode;
                    s.tintOpacity = (int)r.tintOpacity;
                    s.tintColor = r.tintColor;
                    s.log = r.log != 0;
                    loaded = true;
                }
            }
        }
    }
    if (!loaded) {
        // Fallback for standalone use (non-AppContainer targets see the
        // user's HKCU hive directly).
        HKEY k = nullptr;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\StartGlass", 0, KEY_QUERY_VALUE, &k) == ERROR_SUCCESS) {
            s.enabled = RegReadDword(k, L"Enabled", 1) != 0;
            s.active = RegReadDword(k, L"Active", 0) != 0;
            s.mode = (int)RegReadDword(k, L"Mode", 0);
            s.tintOpacity = (int)RegReadDword(k, L"TintOpacity", 40);
            s.tintColor = RegReadDword(k, L"TintColor", 0x202020);
            s.log = RegReadDword(k, L"Log", 0) != 0;
            RegCloseKey(k);
        }
    }
    if (s.tintOpacity < 0) s.tintOpacity = 0;
    if (s.tintOpacity > 100) s.tintOpacity = 100;
    if (s.mode < 0 || s.mode > 1) s.mode = 0;
    s.tintColor &= 0xFFFFFF;
    return s;
}

static bool WantStyle(const Settings& s) { return s.enabled && s.active; }

// ---------------------------------------------------------------------------
// Registry API hooks: the XAML diagnostics walker is disabled for the one
// AdviseVisualTreeChange call (avoids an unlocked process-wide tree walker).
// ---------------------------------------------------------------------------

static thread_local bool t_fakeCompositionDiag = false;

typedef LONG (WINAPI* PFN_RegOpenKeyExW)(HKEY, LPCWSTR, DWORD, REGSAM, PHKEY);
typedef LONG (WINAPI* PFN_RegQueryValueExW)(HKEY, LPCWSTR, LPDWORD, LPDWORD, LPBYTE, LPDWORD);
static PFN_RegOpenKeyExW g_origRegOpenKeyExW = nullptr;
static PFN_RegQueryValueExW g_origRegQueryValueExW = nullptr;

static LONG WINAPI DetourRegOpenKeyExW(HKEY hKey, LPCWSTR lpSubKey, DWORD ulOptions, REGSAM samDesired, PHKEY phkResult) {
    LONG ret = g_origRegOpenKeyExW(hKey, lpSubKey, ulOptions, samDesired, phkResult);
    if (t_fakeCompositionDiag && ret != ERROR_SUCCESS && hKey == HKEY_LOCAL_MACHINE && lpSubKey &&
        _wcsicmp(lpSubKey, L"Software\\Microsoft\\XAML\\Debug") == 0) {
        ret = g_origRegOpenKeyExW(HKEY_LOCAL_MACHINE, L"Software\\Microsoft", ulOptions, samDesired, phkResult);
        Log(L"reg: redirected XAML\\Debug open -> %ld", ret);
    }
    return ret;
}

static LONG WINAPI DetourRegQueryValueExW(HKEY hKey, LPCWSTR lpValueName, LPDWORD lpReserved, LPDWORD lpType, LPBYTE lpData, LPDWORD lpcbData) {
    if (t_fakeCompositionDiag && lpValueName && _wcsicmp(lpValueName, L"DisableCompositionDiag") == 0) {
        Log(L"reg: answered DisableCompositionDiag=1");
        if (lpType) *lpType = REG_DWORD;
        if (!lpcbData) return ERROR_INVALID_PARAMETER;
        if (lpData == nullptr) {
            *lpcbData = sizeof(DWORD);
            return ERROR_SUCCESS;
        }
        if (*lpcbData < sizeof(DWORD)) {
            *lpcbData = sizeof(DWORD);
            return ERROR_MORE_DATA;
        }
        DWORD v = 1;
        memcpy(lpData, &v, sizeof(v));
        *lpcbData = sizeof(DWORD);
        return ERROR_SUCCESS;
    }
    return g_origRegQueryValueExW(hKey, lpValueName, lpReserved, lpType, lpData, lpcbData);
}

static bool InstallRegistryHooks() {
    HMODULE kb = GetModuleHandleW(L"kernelbase.dll");
    if (!kb) kb = LoadLibraryW(L"kernelbase.dll");
    if (!kb) {
        Log(L"hooks: kernelbase.dll unavailable");
        return false;
    }
    LPVOID pOpen = reinterpret_cast<LPVOID>(GetProcAddress(kb, "RegOpenKeyExW"));
    LPVOID pQuery = reinterpret_cast<LPVOID>(GetProcAddress(kb, "RegQueryValueExW"));
    if (!pOpen || !pQuery) {
        Log(L"hooks: registry exports not found");
        return false;
    }
    MH_STATUS initStatus = MH_Initialize();
    if (initStatus != MH_OK && initStatus != MH_ERROR_ALREADY_INITIALIZED) {
        Log(L"hooks: MH_Initialize -> %d", (int)initStatus);
        return false;
    }
    MH_STATUS s1 = MH_CreateHook(pOpen, reinterpret_cast<LPVOID>(&DetourRegOpenKeyExW), reinterpret_cast<LPVOID*>(&g_origRegOpenKeyExW));
    MH_STATUS s2 = MH_CreateHook(pQuery, reinterpret_cast<LPVOID>(&DetourRegQueryValueExW), reinterpret_cast<LPVOID*>(&g_origRegQueryValueExW));
    MH_STATUS s3 = MH_EnableHook(MH_ALL_HOOKS);
    Log(L"hooks: open=%d query=%d enable=%d", (int)s1, (int)s2, (int)s3);
    return s1 == MH_OK && s2 == MH_OK && s3 == MH_OK;
}

// ---------------------------------------------------------------------------
// Styling
// ---------------------------------------------------------------------------

static Settings g_uiSettings;   // UI thread only
static DWORD g_targetThreadId = 0;

static int TargetKind(const std::wstring& name) {
    if (name == L"AcrylicBorder" || name == L"AppBorder" || name == L"AccentAppBorder" || name == L"BorderElement")
        return 1;
    if (name == L"AcrylicOverlay" || name == L"LayerBorder" || name == L"AccentLayerBorder")
        return 2;
    return 0;
}

static winrt::Windows::UI::Color MakeColor(DWORD rgb) {
    winrt::Windows::UI::Color c{};
    c.A = 255;
    c.R = (uint8_t)((rgb >> 16) & 0xFF);
    c.G = (uint8_t)((rgb >> 8) & 0xFF);
    c.B = (uint8_t)(rgb & 0xFF);
    return c;
}

struct StyleRecord {
    winrt::weak_ref<wux::Controls::Border> element;
    const void* key = nullptr;
    wuim::Brush origBackground{ nullptr };
    wuim::AcrylicBrush workBrush{ nullptr };   // brush object currently carrying our tint
    wux::Visibility origVisibility = wux::Visibility::Visible;
    bool origIsAcrylic = false;
    winrt::Windows::UI::Color origTint{};
    double origTintOpacity = 0.0;
    winrt::Windows::Foundation::IReference<double> origLum{ nullptr };
    int kind = 0;   // 1 = background, 2 = overlay/tint layer
    bool captured = false;
    bool applied = false;
    DWORD appliedTint = 0;
    double appliedOpacity = 0.0;
};

static std::vector<StyleRecord> g_styles;   // UI thread only
static bool g_menuOpen = false;             // UI thread only

static void LogBrushInfo(const wchar_t* name, wuim::Brush const& b) {
    if (!b) { Log(L"capture %ls brush=null", name); return; }
    try {
        auto acrylic = b.try_as<wuim::AcrylicBrush>();
        if (acrylic) {
            auto c = acrylic.TintColor();
            Log(L"capture %ls brush=AcrylicBrush source=%d tint=%02X%02X%02X opacity=%.2f",
                name, (int)acrylic.BackgroundSource(), (unsigned)c.R, (unsigned)c.G, (unsigned)c.B,
                (double)acrylic.TintOpacity());
            return;
        }
        auto solid = b.try_as<wuim::SolidColorBrush>();
        if (solid) {
            auto c = solid.Color();
            Log(L"capture %ls brush=SolidColorBrush color=%02X%02X%02X%02X opacity=%.2f",
                name, (unsigned)c.A, (unsigned)c.R, (unsigned)c.G, (unsigned)c.B,
                (double)solid.Opacity());
            return;
        }
        Log(L"capture %ls brush=%ls", name, winrt::get_class_name(b).c_str());
    } catch (...) {
        Log(L"capture %ls brush=? (log error)", name);
    }
}

static void CaptureRecord(StyleRecord& rec, wux::Controls::Border const& border) {
    rec.origBackground = border.Background();
    rec.origVisibility = border.Visibility();
    if (auto acrylic = rec.origBackground.try_as<wuim::AcrylicBrush>()) {
        rec.origIsAcrylic = true;
        rec.origTint = acrylic.TintColor();
        rec.origTintOpacity = acrylic.TintOpacity();
        auto lum = acrylic.TintLuminosityOpacity();
        rec.origLum = lum;
        Log(L"capture lum=%ls value=%.2f fallback=%08X", lum ? L"set" : L"null",
            lum ? lum.Value() : -1.0, 0u);
    }
    rec.captured = true;
    std::wstring nm(border.Name().c_str());
    Log(L"capture %ls visibility=%d", nm.c_str(), (int)rec.origVisibility);
    LogBrushInfo(nm.c_str(), rec.origBackground);
}

static bool SameObject(winrt::Windows::Foundation::IUnknown const& a,
                       winrt::Windows::Foundation::IUnknown const& b) {
    if (!a || !b) return false;
    auto ia = a.as<winrt::Windows::Foundation::IUnknown>();
    auto ib = b.as<winrt::Windows::Foundation::IUnknown>();
    return winrt::get_abi(ia) == winrt::get_abi(ib);
}

static void ApplyRecord(StyleRecord& rec, const Settings& s, bool want) {
    auto border = rec.element.get();
    if (!border) return;
    try {
        if (rec.kind == 1) {
            auto bg = border.Background();
            wuim::AcrylicBrush cur = bg ? bg.try_as<wuim::AcrylicBrush>() : nullptr;
            if (!want) {
                rec.applied = false;
                if (rec.origIsAcrylic) {
                    if (auto orig = rec.origBackground.try_as<wuim::AcrylicBrush>()) {
                        orig.TintColor(rec.origTint);
                        orig.TintOpacity(rec.origTintOpacity);
                        orig.TintLuminosityOpacity(rec.origLum);
                    }
                }
                border.Background(rec.origBackground);
                rec.workBrush = nullptr;
            } else if (s.mode == 0) {
                border.Background(nullptr);
            } else {
                if (!rec.workBrush) {
                    if (rec.origBackground) {
                        rec.workBrush = rec.origBackground.try_as<wuim::AcrylicBrush>();
                    }
                }
                if (!rec.workBrush) {
                    wuim::AcrylicBrush brush;
                    brush.BackgroundSource(wuim::AcrylicBackgroundSource::HostBackdrop);
                    brush.TintColor(MakeColor(s.tintColor));
                    brush.TintOpacity(s.tintOpacity / 100.0);
                    brush.TintLuminosityOpacity(
                        winrt::box_value(s.tintOpacity / 100.0)
                            .try_as<winrt::Windows::Foundation::IReference<double>>());
                    border.Background(brush);
                    rec.workBrush = brush;
                    rec.applied = true;
                    rec.appliedTint = s.tintColor;
                    rec.appliedOpacity = s.tintOpacity / 100.0;
                } else {
                    // A freshly created AcrylicBrush assigned live does not pick up a
                    // backdrop visual, so retint the app's own brush in place.
                    if (!SameObject(cur, rec.workBrush)) {
                        border.Background(rec.workBrush);
                    }
                    double wantOp = s.tintOpacity / 100.0;
                    if (!rec.applied || rec.appliedTint != s.tintColor ||
                        fabs(rec.appliedOpacity - wantOp) >= 0.001) {
                        rec.workBrush.TintColor(MakeColor(s.tintColor));
                        rec.workBrush.TintOpacity(wantOp);
                        rec.workBrush.TintLuminosityOpacity(
                            winrt::box_value(wantOp)
                                .try_as<winrt::Windows::Foundation::IReference<double>>());
                        rec.applied = true;
                        rec.appliedTint = s.tintColor;
                        rec.appliedOpacity = wantOp;
                    }
                }
            }
            // Track brush replacements by the app (light->dark theme switch when the
            // menu opens). Compare by object identity: the app's brush is mutated in
            // place, so its tint/opacity may already be ours.
            if (want && cur && !SameObject(cur, rec.workBrush) &&
                (!rec.origIsAcrylic || !SameObject(cur, rec.origBackground))) {
                rec.origBackground = cur;
                rec.origIsAcrylic = true;
                rec.origTint = cur.TintColor();
                rec.origTintOpacity = cur.TintOpacity();
                rec.origLum = cur.TintLuminosityOpacity();
                rec.workBrush = cur;
                rec.applied = false;
                std::wstring nm(border.Name().c_str());
                auto c = cur.TintColor();
                Log(L"re-captured %ls tint=%02X%02X%02X opacity=%.2f",
                    nm.c_str(),
                    (unsigned)c.R, (unsigned)c.G, (unsigned)c.B, (double)cur.TintOpacity());
                if (s.mode == 1) {
                    double wantOp = s.tintOpacity / 100.0;
                    border.Background(cur);
                    cur.TintColor(MakeColor(s.tintColor));
                    cur.TintOpacity(wantOp);
                    cur.TintLuminosityOpacity(
                        winrt::box_value(wantOp)
                            .try_as<winrt::Windows::Foundation::IReference<double>>());
                    rec.applied = true;
                    rec.appliedTint = s.tintColor;
                    rec.appliedOpacity = wantOp;
                }
            }
        } else {
            border.Visibility(want ? wux::Visibility::Collapsed : rec.origVisibility);
        }
    } catch (winrt::hresult_error const& ex) {
        Log(L"apply error %08X %ls", (unsigned)ex.code(), ex.message().c_str());
    } catch (...) {
        Log(L"apply error (unknown)");
    }
}

static void ApplyAll(const Settings& s) {
    for (auto it = g_styles.begin(); it != g_styles.end();) {
        if (!it->element.get()) it = g_styles.erase(it);
        else ++it;
    }
    bool want = WantStyle(s);
    for (auto& rec : g_styles) {
        if (!rec.captured) {
            if (!g_menuOpen) continue;
            auto border = rec.element.get();
            if (!border) continue;
            CaptureRecord(rec, border);
        }
        ApplyRecord(rec, s, want);
    }
}

static void OnBorderSeen(wux::Controls::Border const& border, int kind) {
    const void* key = reinterpret_cast<const void*>(winrt::get_abi(border));
    for (const auto& rec : g_styles) {
        if (rec.key == key) return;   // already tracked
    }
    if (!border.try_as<::IWeakReferenceSource>()) {
        Log(L"element does not support weak references");
        return;
    }
    StyleRecord rec;
    rec.key = key;
    rec.kind = kind;
    rec.element = winrt::make_weak(border);
    g_styles.push_back(std::move(rec));
    if (g_menuOpen) {
        StyleRecord& last = g_styles.back();
        CaptureRecord(last, border);
        ApplyRecord(last, g_uiSettings, WantStyle(g_uiSettings));
    }
}

// ---------------------------------------------------------------------------
// Visual tree watcher
// ---------------------------------------------------------------------------

static thread_local std::vector<InstanceHandle> t_pendingRelease;
static thread_local wus::DispatcherQueueTimer t_releaseTimer{ nullptr };
static void FlushPendingRelease();

class VisualTreeWatcher : public winrt::implements<VisualTreeWatcher, IVisualTreeServiceCallback2, winrt::non_agile> {
public:
    explicit VisualTreeWatcher(winrt::com_ptr<IUnknown> site) {
        m_site = site;
        m_xaml = site.as<IXamlDiagnostics>();
        HRESULT hr = m_xaml->QueryInterface(IID_IXamlDiagnosticsTestHooks, m_testHooks.put_void());
        if (FAILED(hr)) Log(L"TestHooks unavailable %08X", (unsigned)hr);
        AddRef();
        HANDLE th = CreateThread(nullptr, 0, &VisualTreeWatcher::AdviseThread, this, 0, nullptr);
        if (th) CloseHandle(th);
        else { Log(L"advise thread create failed"); Release(); }
    }

    ~VisualTreeWatcher() {
        Log(L"watcher destroyed");
    }

    void Unadvise() {
        try {
            m_xaml.as<IVisualTreeService3>()->UnadviseVisualTreeChange(this);
        } catch (...) {}
    }

    void ReleaseDiagnosticsReference(InstanceHandle handle) {
        if (!m_testHooks || !handle) return;
        HRESULT hr = m_testHooks->UnregisterInstance(handle);
        if (FAILED(hr)) Log(L"UnregisterInstance(%llu) -> %08X", (unsigned long long)handle, (unsigned)hr);
    }

    static DWORD WINAPI AdviseThread(LPVOID param) {
        auto* self = static_cast<VisualTreeWatcher*>(param);
        HRESULT hr = E_FAIL;
        try {
            auto service = self->m_xaml.as<IVisualTreeService3>();
            t_fakeCompositionDiag = true;
            hr = service->AdviseVisualTreeChange(self);
            t_fakeCompositionDiag = false;
        } catch (winrt::hresult_error const& ex) {
            t_fakeCompositionDiag = false;
            hr = ex.code();
        } catch (...) {
            t_fakeCompositionDiag = false;
        }
        Log(L"AdviseVisualTreeChange -> %08X", (unsigned)hr);
        self->Release();
        return 0;
    }

private:
    wf::IInspectable FromHandle(InstanceHandle handle) {
        wf::IInspectable obj{ nullptr };
        HRESULT hr = m_xaml->GetIInspectableFromHandle(handle, reinterpret_cast<::IInspectable**>(winrt::put_abi(obj)));
        if (FAILED(hr)) return nullptr;
        return obj;
    }

    HRESULT STDMETHODCALLTYPE OnVisualTreeChange(ParentChildRelation relation, VisualElement element, VisualMutationType mutationType) noexcept override {
        try {
            if (GetCurrentThreadId() != g_targetThreadId) return S_OK;
            if (mutationType == Add && element.Handle) {
                auto insp = FromHandle(element.Handle);
                if (insp) {
                    auto fe = insp.try_as<wux::FrameworkElement>();
                    if (fe) {
                        std::wstring name(fe.Name().c_str());
                        int kind = TargetKind(name);
                        if (kind) {
                            auto border = fe.try_as<wux::Controls::Border>();
                            if (border) OnBorderSeen(border, kind);
                        }
                        if (kind && g_uiSettings.log) {
                            Log(L"element type=%ls name=%ls", element.Type ? element.Type : L"", name.c_str());
                        }
                    }
                }
            }
            QueueRelease(element.Handle);
            QueueRelease(relation.Parent);
            ScheduleReleaseFlush();
        } catch (winrt::hresult_error const& ex) {
            Log(L"callback error %08X %ls", (unsigned)ex.code(), ex.message().c_str());
        } catch (...) {
            Log(L"callback error (unknown)");
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnElementStateChanged(InstanceHandle, VisualElementState, LPCWSTR) noexcept override {
        return S_OK;
    }

    static void QueueRelease(InstanceHandle h) {
        if (h) t_pendingRelease.push_back(h);
    }

    static void ScheduleReleaseFlush() {
        if (t_releaseTimer) return;
        try {
            auto dq = wus::DispatcherQueue::GetForCurrentThread();
            if (!dq) {
                Log(L"no DispatcherQueue on callback thread; not releasing diagnostics refs");
                return;
            }
            auto timer = dq.CreateTimer();
            timer.Interval(std::chrono::milliseconds(200));
            timer.IsRepeating(true);
            timer.Tick([](wus::DispatcherQueueTimer const&, wf::IInspectable const&) {
                try { FlushPendingRelease(); } catch (...) {}
            });
            timer.Start();
            t_releaseTimer = timer;
        } catch (winrt::hresult_error const& ex) {
            Log(L"release timer error %08X", (unsigned)ex.code());
        }
    }

    winrt::com_ptr<IUnknown> m_site;
    winrt::com_ptr<IXamlDiagnostics> m_xaml;
    winrt::com_ptr<IXamlDiagnosticsTestHooks> m_testHooks;
};

static winrt::com_ptr<VisualTreeWatcher> g_watcher;
static SRWLOCK g_watcherLock = SRWLOCK_INIT;

static void FlushPendingRelease() {
    if (t_pendingRelease.empty()) return;
    auto pending = std::move(t_pendingRelease);
    t_pendingRelease.clear();
    std::sort(pending.begin(), pending.end());
    pending.erase(std::unique(pending.begin(), pending.end()), pending.end());
    winrt::com_ptr<VisualTreeWatcher> w;
    AcquireSRWLockShared(&g_watcherLock);
    w = g_watcher;
    ReleaseSRWLockShared(&g_watcherLock);
    if (!w) return;
    for (auto h : pending) w->ReleaseDiagnosticsReference(h);
}

static winrt::com_ptr<VisualTreeWatcher> ExchangeWatcher(winrt::com_ptr<VisualTreeWatcher> w) {
    AcquireSRWLockExclusive(&g_watcherLock);
    std::swap(g_watcher, w);
    ReleaseSRWLockExclusive(&g_watcherLock);
    return w;
}

// ---------------------------------------------------------------------------
// TAP (implements IObjectWithSite) and class factory
// ---------------------------------------------------------------------------

class StartGlassTap : public winrt::implements<StartGlassTap, IObjectWithSite, winrt::non_agile> {
public:
    HRESULT STDMETHODCALLTYPE SetSite(IUnknown* pUnkSite) noexcept override {
        try {
            if (auto prev = ExchangeWatcher(nullptr)) prev->Unadvise();
            m_site.copy_from(pUnkSite);
            if (m_site) {
                HMODULE mod = nullptr;
                GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                   reinterpret_cast<LPCWSTR>(&StartGlassTap::ModuleAnchor), &mod);
                if (mod) FreeLibrary(mod);   // balance LoadLibrary done by InitializeXamlDiagnosticsEx
                auto w = winrt::make_self<VisualTreeWatcher>(m_site);
                ExchangeWatcher(w);
                Log(L"TAP: site set, watcher created");
            }
        } catch (winrt::hresult_error const& ex) {
            Log(L"TAP SetSite error %08X", (unsigned)ex.code());
            return ex.code();
        } catch (...) {
            return E_FAIL;
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetSite(REFIID riid, void** ppvSite) noexcept override {
        if (!ppvSite) return E_POINTER;
        if (!m_site) { *ppvSite = nullptr; return E_FAIL; }
        return m_site->QueryInterface(riid, ppvSite);
    }

private:
    static void ModuleAnchor() {}
    winrt::com_ptr<IUnknown> m_site;
};

template <class T>
struct SimpleFactory : winrt::implements<SimpleFactory<T>, IClassFactory, winrt::non_agile> {
    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown* outer, REFIID riid, void** ppv) noexcept override {
        if (outer) return CLASS_E_NOAGGREGATION;
        try {
            if (ppv) *ppv = nullptr;
            return winrt::make<T>().as(riid, ppv);
        } catch (...) {
            return winrt::to_hresult();
        }
    }
    HRESULT STDMETHODCALLTYPE LockServer(BOOL) noexcept override { return S_OK; }
};

extern "C" HRESULT __stdcall DllGetClassObject(REFCLSID rclsid, REFIID riid, LPVOID* ppv) {
    if (!ppv) return E_POINTER;
    *ppv = nullptr;
    if (rclsid != CLSID_StartGlassTAP) return CLASS_E_CLASSNOTAVAILABLE;
    try {
        return winrt::make<SimpleFactory<StartGlassTap>>().as(riid, ppv);
    } catch (...) {
        return winrt::to_hresult();
    }
}

extern "C" HRESULT __stdcall DllCanUnloadNow() {
    return winrt::get_module_lock() ? S_FALSE : S_OK;
}

// ---------------------------------------------------------------------------
// XAML diagnostics init
// ---------------------------------------------------------------------------

static HRESULT InitXamlTap() {
    HMODULE mod = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&InitXamlTap), &mod)) {
        return HRESULT_FROM_WIN32(GetLastError());
    }
    wchar_t path[MAX_PATH] = {};
    DWORD n = GetModuleFileNameW(mod, path, MAX_PATH);
    if (n == 0 || n == MAX_PATH) return HRESULT_FROM_WIN32(GetLastError());

    HMODULE xamlDll = LoadLibraryExW(L"Windows.UI.Xaml.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!xamlDll) return HRESULT_FROM_WIN32(GetLastError());
    auto fn = reinterpret_cast<decltype(&InitializeXamlDiagnosticsEx)>(GetProcAddress(xamlDll, "InitializeXamlDiagnosticsEx"));
    if (!fn) return HRESULT_FROM_WIN32(GetLastError());

    HRESULT hr = E_FAIL;
    for (int i = 0; i < 10000; ++i) {
        wchar_t name[64];
        _snwprintf_s(name, _countof(name), _TRUNCATE, L"VisualDiagConnection%d", i + 1);
        hr = fn(name, GetCurrentProcessId(), L"", path, CLSID_StartGlassTAP, nullptr);
        if (hr != HRESULT_FROM_WIN32(ERROR_NOT_FOUND)) break;
    }
    Log(L"InitializeXamlDiagnosticsEx -> %08X path=%ls", (unsigned)hr, path);
    return hr;
}

// ---------------------------------------------------------------------------
// Run a function on the CoreWindow's UI thread
// ---------------------------------------------------------------------------

static UINT g_wmRun = 0;

struct RunParam {
    void (*proc)(void*);
    void* param;
};

static LRESULT CALLBACK CallWndHook(int code, WPARAM wParam, LPARAM lParam) {
    if (code == HC_ACTION && lParam) {
        auto* cwp = reinterpret_cast<CWPSTRUCT*>(lParam);
        if (g_wmRun != 0 && cwp->message == g_wmRun) {
            auto* p = reinterpret_cast<RunParam*>(cwp->lParam);
            if (p && p->proc) p->proc(p->param);
        }
    }
    return CallNextHookEx(nullptr, code, wParam, lParam);
}

static bool RunOnWindowThreadSend(HWND hwnd, void (*proc)(void*), void* param) {
    DWORD tid = GetWindowThreadProcessId(hwnd, nullptr);
    if (tid == 0) return false;
    if (tid == GetCurrentThreadId()) {
        proc(param);
        return true;
    }
    if (g_wmRun == 0) g_wmRun = RegisterWindowMessageW(L"StartGlass_RunOnWindowThread");
    if (g_wmRun == 0) return false;
    RunParam rp{ proc, param };
    HHOOK hook = SetWindowsHookExW(WH_CALLWNDPROC, CallWndHook, nullptr, tid);
    if (!hook) {
        Log(L"SetWindowsHookEx(WH_CALLWNDPROC) failed %lu", GetLastError());
        return false;
    }
    DWORD_PTR res = 0;
    LRESULT ok = SendMessageTimeoutW(hwnd, g_wmRun, 0, reinterpret_cast<LPARAM>(&rp), SMTO_NORMAL, 3000, &res);
    UnhookWindowsHookEx(hook);
    return ok != 0;
}

static std::atomic<bool> g_tapReady{ false };
static std::atomic<bool> g_tapInProgress{ false };

static HWND FindCoreWindow();

// The Start/Search window itself stays "visible" even while the menu is
// closed, so detect the open state from the foreground window instead: while
// the Start menu is up, a Windows.UI.Core.CoreWindow owned by SearchHost.exe
// (or by this process) holds the foreground.
static bool IsStartMenuOpen() {
    HWND fg = GetForegroundWindow();
    thread_local HWND cachedFg = nullptr;
    thread_local bool cachedResult = false;
    if (!fg) return false;
    if (fg == cachedFg) return cachedResult;
    wchar_t cls[64] = {};
    if (!GetClassNameW(fg, cls, _countof(cls)) || wcscmp(cls, L"Windows.UI.Core.CoreWindow") != 0) {
        cachedFg = fg;
        cachedResult = false;
        return false;
    }
    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    bool isShell = false;
    if (pid == GetCurrentProcessId()) {
        isShell = true;
    } else if (pid != 0) {
        HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (!h) {
            isShell = true;   // cannot inspect the owner; CoreWindow is a strong hint
        } else {
            wchar_t path[MAX_PATH] = {};
            DWORD sz = _countof(path);
            if (QueryFullProcessImageNameW(h, 0, path, &sz)) {
                const wchar_t* base = wcsrchr(path, L'\\');
                base = base ? base + 1 : path;
                isShell = _wcsicmp(base, L"SearchHost.exe") == 0 ||
                          _wcsicmp(base, L"StartMenuExperienceHost.exe") == 0;
            }
            CloseHandle(h);
        }
    }
    cachedFg = fg;
    cachedResult = isShell;
    return isShell;
}

static void UiInit(void*) {
    if (g_tapReady.load()) return;
    if (g_tapInProgress.exchange(true)) return;
    if (g_targetThreadId == 0) g_targetThreadId = GetCurrentThreadId();
    g_uiSettings = LoadSettings();
    g_menuOpen = IsStartMenuOpen();
    Log(L"UiInit thread=%lu target=%lu", GetCurrentThreadId(), g_targetThreadId);
    HRESULT hr = InitXamlTap();
    g_tapReady = SUCCEEDED(hr);
    g_tapInProgress = false;
    if (!g_tapReady.load()) Log(L"TAP init failed, will retry");
}

static void UiApplySettings(void*) {
    Settings s = LoadSettings();
    g_uiSettings = s;
    g_menuOpen = IsStartMenuOpen();
    static Settings lastLogged{};
    static int lastOpenLogged = -1;
    static bool loggedOnce = false;
    if (!loggedOnce || lastOpenLogged != (int)g_menuOpen || lastLogged.enabled != s.enabled ||
        lastLogged.active != s.active || lastLogged.mode != s.mode ||
        lastLogged.tintOpacity != s.tintOpacity || lastLogged.tintColor != s.tintColor) {
        loggedOnce = true;
        lastLogged = s;
        lastOpenLogged = (int)g_menuOpen;
        Log(L"apply enabled=%d active=%d mode=%d tint=%d color=%06lX open=%d",
            (int)s.enabled, (int)s.active, s.mode, s.tintOpacity, (unsigned long)s.tintColor,
            (int)g_menuOpen);
    }
    ApplyAll(s);
}

static HWND FindCoreWindow() {
    struct Ctx { HWND found; } ctx{ nullptr };
    EnumWindows([](HWND h, LPARAM lp) -> BOOL {
        DWORD pid = 0;
        GetWindowThreadProcessId(h, &pid);
        if (pid != GetCurrentProcessId()) return TRUE;
        wchar_t cls[128] = {};
        if (GetClassNameW(h, cls, _countof(cls)) && wcscmp(cls, L"Windows.UI.Core.CoreWindow") == 0) {
            reinterpret_cast<Ctx*>(lp)->found = h;
            return FALSE;
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&ctx));
    return ctx.found;
}

// ---------------------------------------------------------------------------
// Background thread: attach + poll settings
// ---------------------------------------------------------------------------

static std::atomic<bool> g_running{ true };

static DWORD WINAPI ModThread(LPVOID) {
    Settings initial = LoadSettings();
    g_logOn = initial.log;
    InitLogPath();
    Log(L"mod loaded pid=%lu settings enabled=%d active=%d mode=%d tint=%d color=%06lX log=%d",
        GetCurrentProcessId(), (int)initial.enabled, (int)initial.active, initial.mode,
        initial.tintOpacity, (unsigned long)initial.tintColor, (int)initial.log);

    wchar_t mname[64];
    _snwprintf_s(mname, _countof(mname), _TRUNCATE, L"Local\\StartGlassMod_%lu", GetCurrentProcessId());
    HANDLE onceMutex = CreateMutexW(nullptr, FALSE, mname);
    if (onceMutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        Log(L"mod already initialized in this process");
        return 0;
    }

    InstallRegistryHooks();

    Settings last = initial;
    ULONGLONG firstSeenTick = 0;
    ULONGLONG lastInitAttempt = 0;
    ULONGLONG lastSettingsTick = 0;
    bool lastOpen = false;

    while (g_running.load()) {
        ULONGLONG now = GetTickCount64();
        HWND core = FindCoreWindow();
        if (core && firstSeenTick == 0) {
            firstSeenTick = now;
            Log(L"core window %p seen", core);
        }

        if (!g_tapReady.load() && !g_tapInProgress.load() && core &&
            now - firstSeenTick >= 1000 && (lastInitAttempt == 0 || now - lastInitAttempt >= 2000)) {
            lastInitAttempt = now;
            RunOnWindowThreadSend(core, &UiInit, nullptr);
        }

        bool open = IsStartMenuOpen();
        if (open != lastOpen) {
            lastOpen = open;
            Log(L"start menu open=%d", (int)open);
            if (core) RunOnWindowThreadSend(core, &UiApplySettings, nullptr);
        }

        if (lastSettingsTick == 0 || now - lastSettingsTick >= 250) {
            lastSettingsTick = now;
            Settings s = LoadSettings();
            if (s.log != g_logOn.load()) g_logOn = s.log;
            bool changed = s.enabled != last.enabled || s.active != last.active || s.mode != last.mode ||
                           s.tintOpacity != last.tintOpacity || s.tintColor != last.tintColor;
            if (changed) {
                last = s;
                if (core) {
                    RunOnWindowThreadSend(core, &UiApplySettings, nullptr);
                } else {
                    g_uiSettings = s;   // no window yet; will be read again on UiInit
                }
            } else if (open && core && g_tapReady.load()) {
                // While the menu is open the system may swap the background
                // brush in again (theme switch); re-check so the style sticks.
                RunOnWindowThreadSend(core, &UiApplySettings, nullptr);
            }
        }

        for (int i = 0; i < 3 && g_running.load(); ++i) Sleep(20);
    }
    return 0;
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(inst);
        CreateThread(nullptr, 0, &ModThread, nullptr, 0, nullptr);
    }
    return TRUE;
}
