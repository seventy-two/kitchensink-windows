// kitchensink's Windows dashboard: a window drawn with Dear ImGui on
// Direct3D 11, and a tray icon that shows notifications and keeps the app
// running when the window is closed.
#include <windows.h>
#include <d3d11.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <windowsx.h>

#include <algorithm>
#include <memory>

#include "app.h"
#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"
#include "imgui_internal.h"
#include "resource.h"
#include "winkeyhook.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandlerEx(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam,
                                                               ImGuiIO& io);

namespace {

constexpr UINT WM_APP_WAKE = WM_APP + 1;
constexpr UINT WM_APP_TRAY = WM_APP + 2;
constexpr UINT WM_APP_LAUNCHER = WM_APP + 3;  // from the Windows key's hook: open or close the launcher
constexpr UINT kTrayID = 1;
constexpr UINT kMenuOpen = 1, kMenuQuit = 2;
const wchar_t* kClassName = L"kitchensink";

ID3D11Device* device = nullptr;
ID3D11DeviceContext* context = nullptr;
IDXGISwapChain* swapChain = nullptr;
ID3D11RenderTargetView* target = nullptr;
UINT resizeW = 0, resizeH = 0;

HWND hwnd = nullptr;
UINT taskbarCreated = 0;
UINT shellHook = 0;  // RegisterShellHookWindow's message
UINT quitMessage = 0;  // "kitchensink-quit": quits as the tray menu's Quit does, for scripts
std::unique_ptr<ks::App> app;
bool quitting = false;
int framesWanted = 2;
ImGuiContext* mainCtx = nullptr;  // the dashboard's ImGui context
// Drawing either window: a message Windows sends while one draws (WM_SIZE,
// a launch's activation) mustn't start another frame inside it.
bool drawing = false;

// The launcher (Start's stand-in): a window of its own, with its own swap
// chain on the same device and its own ImGui context sharing the
// dashboard's fonts. Made hidden at start, so it opens at once.
namespace launcher {
const wchar_t* kClassName = L"kitchensink-launcher";
HWND hwnd = nullptr;
IDXGISwapChain* swapChain = nullptr;
ID3D11RenderTargetView* target = nullptr;
ImGuiContext* ctx = nullptr;
UINT resizeW = 0, resizeH = 0;
UINT openMessage = 0;  // "kitchensink-launcher": toggles it, for scripts
UINT showMessage = 0;  // "kitchensink-launcher-peek": shows it without taking the front, for screenshots
ks::WinKeyHook hook;
ULONGLONG lastInput = 0;  // when it last saw a key or the mouse
ULONGLONG shownAt = 0;
}  // namespace launcher

void createTarget() {
    ID3D11Texture2D* back = nullptr;
    swapChain->GetBuffer(0, IID_PPV_ARGS(&back));
    device->CreateRenderTargetView(back, nullptr, &target);
    back->Release();
}

void releaseTarget() {
    if (target) target->Release();
    target = nullptr;
}

bool createDevice() {
    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 2;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
    HRESULT hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 2,
                                               D3D11_SDK_VERSION, &sd, &swapChain, &device, nullptr, &context);
    if (hr == DXGI_ERROR_UNSUPPORTED)  // no GPU, e.g. some remote sessions
        hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, levels, 2, D3D11_SDK_VERSION,
                                           &sd, &swapChain, &device, nullptr, &context);
    if (FAILED(hr)) return false;
    createTarget();
    return true;
}

void destroyDevice() {
    releaseTarget();
    if (swapChain) swapChain->Release();
    if (context) context->Release();
    if (device) device->Release();
}

// renderFrame draws one frame, after resizing the swap chain if the window
// has changed size. Without present, it only lays out, so sizes measured
// this frame are right in the next.
void renderFrame(bool present) {
    if (drawing || !app) return;
    drawing = true;
    ImGuiContext* was = ImGui::GetCurrentContext();
    ImGui::SetCurrentContext(mainCtx);
    if (resizeW != 0) {
        releaseTarget();
        swapChain->ResizeBuffers(0, resizeW, resizeH, DXGI_FORMAT_UNKNOWN, 0);
        resizeW = resizeH = 0;
        createTarget();
    }
    // A new theme can need other fonts, which must be loaded between frames.
    if (app->FontsDirty()) {
        app->ReloadFonts();
        ImGui_ImplDX11_InvalidateDeviceObjects();
        if (launcher::ctx) {
            // The atlas is shared: the launcher's copy of its texture goes too.
            ImGuiContext* main = ImGui::GetCurrentContext();
            ImGui::SetCurrentContext(launcher::ctx);
            ImGui_ImplDX11_InvalidateDeviceObjects();
            ImGui::SetCurrentContext(main);
        }
    }
    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();
    app->Frame();
    ImGui::Render();
    app->PostRender(ImGui::GetDrawData());
    if (present) {
        const ImVec4& bg = ks::Colours().bg;
        const float clear[4] = {bg.x, bg.y, bg.z, 1};
        context->OMSetRenderTargets(1, &target, nullptr);
        context->ClearRenderTargetView(target, clear);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        swapChain->Present(1, 0);
    }
    ImGui::SetCurrentContext(was);
    drawing = false;
}

void bringToFront(HWND w);

namespace launcher {

void createTarget() {
    ID3D11Texture2D* back = nullptr;
    swapChain->GetBuffer(0, IID_PPV_ARGS(&back));
    device->CreateRenderTargetView(back, nullptr, &target);
    back->Release();
}

void releaseTarget() {
    if (target) target->Release();
    target = nullptr;
}

bool visible() { return hwnd && IsWindowVisible(hwnd); }

void hide() {
    if (hwnd) ShowWindow(hwnd, SW_HIDE);
}

// place sizes it for the display under the pointer: centred, a third of
// the way down.
void place() {
    POINT pt;
    GetCursorPos(&pt);
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST), &mi);
    const RECT& r = mi.rcWork;
    float scale = ImGui_ImplWin32_GetDpiScaleForHwnd(::hwnd);
    int w = int(680 * scale), h = int(600 * scale);
    h = std::min<int>(h, (r.bottom - r.top) - int(40 * scale));
    int x = r.left + (r.right - r.left - w) / 2;
    int y = r.top + std::max<int>(int(20 * scale), (r.bottom - r.top) / 4 - h / 6);
    SetWindowPos(hwnd, HWND_TOPMOST, x, y, w, h, SWP_NOACTIVATE);
}

// show opens it for a new search; active takes the front so typing goes
// to it (a peek for screenshots leaves the front where it is).
void render(bool force = false);

void show(bool active) {
    if (!hwnd || !app || drawing) return;
    app->LauncherOpened();
    // It hid on a key going down (Esc, Enter), so it never saw it come
    // up: start clean, or that key would still be held.
    ImGuiContext* main = ImGui::GetCurrentContext();
    ImGui::SetCurrentContext(ctx);
    ImGui::GetIO().ClearEventsQueue();
    ImGui::GetIO().ClearInputKeys();
    ImGui::GetIO().ClearInputMouse();
    ImGui::SetCurrentContext(main);
    place();
    lastInput = shownAt = GetTickCount64();
    // Drawn before it's shown, so it doesn't open on an old frame.
    render(true);
    if (active) {
        ShowWindow(hwnd, SW_SHOW);
        bringToFront(hwnd);
        SetFocus(hwnd);
    } else {
        ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    }
}

void toggle() {
    if (visible() && GetForegroundWindow() == hwnd) {
        hide();
    } else {
        show(true);
    }
}

// render draws one frame in the launcher's own context, then does what it
// chose (opening an app) and hides it if it's done. It closes itself after
// a minute untouched, or once it can't be seen (the lock screen).
void render(bool force) {
    if ((!force && !visible()) || !app || drawing) return;
    ULONGLONG now = GetTickCount64();
    if (!force && now - lastInput > 60000) {
        hide();
        return;
    }
    drawing = true;
    ImGuiContext* main = ImGui::GetCurrentContext();
    ImGui::SetCurrentContext(ctx);
    if (resizeW != 0) {
        releaseTarget();
        swapChain->ResizeBuffers(0, resizeW, resizeH, DXGI_FORMAT_UNKNOWN, 0);
        resizeW = resizeH = 0;
        createTarget();
    }
    // The dashboard's style and theme, as they are now; and the shared
    // font texture, should the dashboard have made a new one.
    ctx->Style = main->Style;
    if (!ImGui::GetIO().Fonts->TexID) ImGui_ImplDX11_InvalidateDeviceObjects();
    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();
    bool keep = app->LauncherFrame();
    ImGui::Render();
    const ImVec4& bg = ks::Colours().bg;
    const float clear[4] = {bg.x, bg.y, bg.z, 1};
    context->OMSetRenderTargets(1, &target, nullptr);
    context->ClearRenderTargetView(target, clear);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    HRESULT hr = swapChain->Present(1, 0);
    ImGui::SetCurrentContext(main);
    drawing = false;
    if (force) return;
    // Opened while it still has the front, so the app may take it.
    bool failed = app->LauncherAfterFrame() < 0;
    if ((!keep && !failed) || (hr == DXGI_STATUS_OCCLUDED && now - shownAt > 1000)) hide();
}

LRESULT CALLBACK wndProc(HWND h, UINT msg, WPARAM wParam, LPARAM lParam) {
    if ((msg >= WM_KEYFIRST && msg <= WM_KEYLAST) || (msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST))
        lastInput = GetTickCount64();
    if (ctx && ImGui_ImplWin32_WndProcHandlerEx(h, msg, wParam, lParam, ctx->IO)) return true;
    switch (msg) {
    case WM_ACTIVATE:
        // Gone as soon as anything else takes the front, as Start is.
        if (LOWORD(wParam) == WA_INACTIVE) {
            hide();
            return 0;
        }
        // Taking the front takes the keyboard too, for the search box.
        SetFocus(h);
        return 0;
    case WM_SIZE:
        if (wParam != SIZE_MINIMIZED) resizeW = LOWORD(lParam), resizeH = HIWORD(lParam);
        return 0;
    case WM_MOUSEACTIVATE: return MA_ACTIVATE;
    case WM_CLOSE: hide(); return 0;
    }
    return DefWindowProcW(h, msg, wParam, lParam);
}

bool create(HINSTANCE instance, ImFontAtlas* fonts) {
    WNDCLASSEXW wc{sizeof(wc)};
    wc.style = CS_DROPSHADOW;
    wc.lpfnWndProc = wndProc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kClassName;
    RegisterClassExW(&wc);
    // A tool window: no taskbar button and not in Alt+Tab.
    hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, kClassName, L"kitchensink launcher", WS_POPUP, 0, 0, 640,
                           560, nullptr, nullptr, instance, nullptr);
    if (!hwnd) return false;
    IDXGIDevice* dxgiDevice = nullptr;
    IDXGIAdapter* adapter = nullptr;
    IDXGIFactory* factory = nullptr;
    bool ok = SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&dxgiDevice))) &&
              SUCCEEDED(dxgiDevice->GetAdapter(&adapter)) && SUCCEEDED(adapter->GetParent(IID_PPV_ARGS(&factory)));
    if (ok) {
        DXGI_SWAP_CHAIN_DESC sd{};
        sd.BufferCount = 2;
        sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sd.OutputWindow = hwnd;
        sd.SampleDesc.Count = 1;
        sd.Windowed = TRUE;
        sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        ok = SUCCEEDED(factory->CreateSwapChain(device, &sd, &swapChain));
        if (ok) factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
    }
    if (factory) factory->Release();
    if (adapter) adapter->Release();
    if (dxgiDevice) dxgiDevice->Release();
    if (!ok) {
        DestroyWindow(hwnd);
        hwnd = nullptr;
        return false;
    }
    createTarget();
    ImGuiContext* main = ImGui::GetCurrentContext();
    ctx = ImGui::CreateContext(fonts);
    ImGui::SetCurrentContext(ctx);
    ImGui::GetIO().IniFilename = nullptr;
    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX11_Init(device, context);
    ImGui::SetCurrentContext(main);
    openMessage = RegisterWindowMessageW(L"kitchensink-launcher");
    showMessage = RegisterWindowMessageW(L"kitchensink-launcher-peek");
    return true;
}

void destroy() {
    hook.Stop();
    if (!ctx) return;
    ImGuiContext* main = ImGui::GetCurrentContext();
    ImGui::SetCurrentContext(ctx);
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    // The font atlas is the dashboard's: only the context goes.
    ImGui::DestroyContext(ctx);
    ImGui::SetCurrentContext(main);
    ctx = nullptr;
    releaseTarget();
    if (swapChain) swapChain->Release();
    swapChain = nullptr;
    if (hwnd) DestroyWindow(hwnd);
    hwnd = nullptr;
}

// syncHook keeps the Windows key's hook as Settings says.
void syncHook() {
    bool want = app && app->WantsWinKey() && hwnd;
    if (want && !hook.Running()) hook.Start(::hwnd, WM_APP_LAUNCHER);
    if (!want && hook.Running()) hook.Stop();
}

}  // namespace launcher

void setDarkTitleBar(bool dark) {
    BOOL v = dark;
    DwmSetWindowAttribute(hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &v, sizeof(v));
}

void applyTheme() {
    bool dark = ks::SystemUsesDarkTheme();
    setDarkTitleBar(dark);
    app->SetDark(dark);
}

void addTrayIcon() {
    NOTIFYICONDATAW nid{sizeof(nid)};
    nid.hWnd = hwnd;
    nid.uID = kTrayID;
    nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP | NIF_SHOWTIP;
    nid.uCallbackMessage = WM_APP_TRAY;
    nid.hIcon = (HICON)LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON,
                                  GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
    wcscpy_s(nid.szTip, L"kitchensink");
    Shell_NotifyIconW(NIM_ADD, &nid);
    nid.uVersion = NOTIFYICON_VERSION_4;
    Shell_NotifyIconW(NIM_SETVERSION, &nid);
}

void removeTrayIcon() {
    NOTIFYICONDATAW nid{sizeof(nid)};
    nid.hWnd = hwnd;
    nid.uID = kTrayID;
    Shell_NotifyIconW(NIM_DELETE, &nid);
}

// truncate shortens text to fit a fixed-size buffer of n wide characters.
std::wstring truncate(const std::string& s, size_t n) {
    std::wstring w = ks::Widen(s);
    if (w.size() >= n) w = w.substr(0, n - 2) + L"…";
    return w;
}

void showNotification(const std::string& title, const std::string& body) {
    NOTIFYICONDATAW nid{sizeof(nid)};
    nid.hWnd = hwnd;
    nid.uID = kTrayID;
    nid.uFlags = NIF_INFO;
    nid.dwInfoFlags = NIIF_USER | NIIF_LARGE_ICON;
    nid.hBalloonIcon = (HICON)LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON,
                                         GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), 0);
    wcscpy_s(nid.szInfoTitle, truncate(title, ARRAYSIZE(nid.szInfoTitle)).c_str());
    wcscpy_s(nid.szInfo, truncate(body.empty() ? " " : body, ARRAYSIZE(nid.szInfo)).c_str());
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

void showWindow() {
    ShowWindow(hwnd, IsIconic(hwnd) ? SW_RESTORE : SW_SHOW);
    SetForegroundWindow(hwnd);
    framesWanted = 3;
}

void trayMenu() {
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, kMenuOpen, L"Open kitchensink");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kMenuQuit, L"Quit");
    SetMenuDefaultItem(menu, kMenuOpen, FALSE);
    POINT pt;
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd);  // so the menu closes when clicking away
    UINT cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd, nullptr);
    DestroyMenu(menu);
    if (cmd == kMenuOpen) showWindow();
    if (cmd == kMenuQuit) {
        quitting = true;
        DestroyWindow(hwnd);
    }
}

// hitTest finds what part of the window a point is over. There's no
// frame, so the resize borders are a band inside the window's own edges.
LRESULT hitTest(HWND h, LPARAM lParam) {
    POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
    ScreenToClient(h, &pt);
    if (!IsZoomed(h)) {
        RECT rc;
        GetClientRect(h, &rc);
        UINT dpi = GetDpiForWindow(h);
        int band = GetSystemMetricsForDpi(SM_CXFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
        int corner = band * 2;
        bool left = pt.x < band, right = pt.x >= rc.right - band;
        bool top = pt.y < band, bottom = pt.y >= rc.bottom - band;
        bool nearLeft = pt.x < corner, nearRight = pt.x >= rc.right - corner;
        bool nearTop = pt.y < corner, nearBottom = pt.y >= rc.bottom - corner;
        if ((top && nearLeft) || (left && nearTop)) return HTTOPLEFT;
        if ((top && nearRight) || (right && nearTop)) return HTTOPRIGHT;
        if ((bottom && nearLeft) || (left && nearBottom)) return HTBOTTOMLEFT;
        if ((bottom && nearRight) || (right && nearBottom)) return HTBOTTOMRIGHT;
        if (top) return HTTOP;
        if (bottom) return HTBOTTOM;
        if (left) return HTLEFT;
        if (right) return HTRIGHT;
    }
    if (app && app->InCaption(float(pt.x), float(pt.y))) return HTCAPTION;
    return HTCLIENT;
}

LRESULT CALLBACK wndProc(HWND h, UINT msg, WPARAM wParam, LPARAM lParam) {
    // The dashboard's own context, whichever is current (the launcher's,
    // while it draws).
    if (mainCtx && ImGui_ImplWin32_WndProcHandlerEx(h, msg, wParam, lParam, mainCtx->IO)) return true;
    if (msg == taskbarCreated && taskbarCreated) {
        addTrayIcon();  // Explorer restarted
        if (app) app->TaskbarCreated();
        return 0;
    }
    if (msg == quitMessage && quitMessage) {
        quitting = true;
        DestroyWindow(h);
        return 0;
    }
    if ((msg == launcher::openMessage && launcher::openMessage) || msg == WM_APP_LAUNCHER) {
        launcher::toggle();
        return 0;
    }
    if (msg == launcher::showMessage && launcher::showMessage) {
        launcher::show(false);
        return 0;
    }
    if (msg == shellHook && shellHook) {
        if (app) app->ShellEvent(UINT(wParam), uintptr_t(lParam));
        return 0;
    }
    switch (msg) {
    case WM_NCCALCSIZE:
        if (wParam) {
            // No frame at all: the window is all client area, with no
            // border lines. It keeps the frame's styles so it still
            // resizes, snaps and has a shadow like any other.
            auto* params = reinterpret_cast<NCCALCSIZE_PARAMS*>(lParam);
            if (IsZoomed(h)) {
                // A maximised window hangs over the screen edges by its
                // frame width, so inset it by that on every side.
                RECT before = params->rgrc[0];
                DefWindowProcW(h, msg, wParam, lParam);
                params->rgrc[0].top = before.top + (params->rgrc[0].left - before.left);
            }
            return 0;
        }
        break;
    case WM_NCHITTEST: return hitTest(h, lParam);
    case WM_MOUSEACTIVATE:
        // Clicks on the open windows, pins and tray leave whatever's in
        // front there, as the taskbar does, so a click on the window in
        // front can minimise it and the tray's apps get the front.
        if (app && LOWORD(lParam) == HTCLIENT) {
            POINT pt;
            GetCursorPos(&pt);
            ScreenToClient(h, &pt);
            if (app->NoActivate(float(pt.x), float(pt.y))) return MA_NOACTIVATE;
        }
        break;
    case WM_SIZE:
        if (wParam != SIZE_MINIMIZED) {
            resizeW = LOWORD(lParam);
            resizeH = HIWORD(lParam);
            // While the window is being dragged to a new size, Windows runs
            // its own message loop and ours waits, so draw from here; else
            // the last frame is stretched until the drag ends. Lay out once
            // first so the new size is measured.
            if (IsWindowVisible(h)) {
                renderFrame(false);
                renderFrame(true);
            }
        }
        return 0;
    case WM_GETMINMAXINFO: {
        float scale = ImGui_ImplWin32_GetDpiScaleForHwnd(h);
        auto* mmi = reinterpret_cast<MINMAXINFO*>(lParam);
        mmi->ptMinTrackSize = {LONG(480 * scale), LONG(360 * scale)};
        return 0;
    }
    case WM_DPICHANGED: {
        if (app) {
            app->SetScale(float(HIWORD(wParam)) / 96.0f);
            ImGui_ImplDX11_InvalidateDeviceObjects();
        }
        const RECT* r = reinterpret_cast<RECT*>(lParam);
        SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_SETTINGCHANGE:
        if (lParam && wcscmp(reinterpret_cast<const wchar_t*>(lParam), L"ImmersiveColorSet") == 0 && app) applyTheme();
        return 0;
    case WM_CLOSE:
        // Alt+F4 and the like ask first, as the close button does: with the
        // taskbar hidden, a hidden window has no way back but a relaunch.
        // The dialog hides it (the app stays in the tray) or quits.
        if (app && IsWindowVisible(h) && !IsIconic(h)) {
            app->AskWindow(ks::App::WindowAsk::Close);
            framesWanted = 3;
        } else {
            ShowWindow(h, SW_HIDE);
        }
        return 0;
    case WM_SYSCOMMAND:
        // Win+Down, the window menu's Minimise and the like ask first too.
        if ((wParam & 0xFFF0) == SC_MINIMIZE && app && IsWindowVisible(h) && !IsIconic(h)) {
            app->AskWindow(ks::App::WindowAsk::Minimise);
            framesWanted = 3;
            return 0;
        }
        break;
    case WM_APP_TRAY:
        switch (LOWORD(lParam)) {
        case WM_LBUTTONUP:
        case NIN_SELECT:
        case NIN_KEYSELECT: showWindow(); break;
        case WM_RBUTTONUP:
        case WM_CONTEXTMENU: trayMenu(); break;
        case NIN_BALLOONUSERCLICK:
            if (!app || !app->NotificationClicked()) showWindow();
            break;
        }
        return 0;
    case WM_ENDSESSION:
        if (wParam) {
            // Windows is shutting down or signing out: put the taskbar back
            // as it was, as its auto-hide setting outlives the session.
            if (app) app->RestoreTaskbar();
            removeTrayIcon();
        }
        return 0;
    case WM_DESTROY:
        removeTrayIcon();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, msg, wParam, lParam);
}

// bringToFront puts w in front even when Windows' foreground lock would
// refuse (another app has had input lately): joining the foreground
// window's input queue for a moment lets SetForegroundWindow through.
void bringToFront(HWND w) {
    HWND fg = GetForegroundWindow();
    DWORD fgThread = fg ? GetWindowThreadProcessId(fg, nullptr) : 0, me = GetCurrentThreadId();
    // Not to a stuck window's thread: joining its input would stall ours.
    bool attached = fgThread && fgThread != me && !IsHungAppWindow(fg) && AttachThreadInput(me, fgThread, TRUE);
    BringWindowToTop(w);
    SetForegroundWindow(w);
    if (attached) AttachThreadInput(me, fgThread, FALSE);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR cmdLine, int) {
    // One instance: a second launch shows the first one's window.
    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Local\\kitchensink-dashboard");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        if (HWND other = FindWindowW(kClassName, nullptr)) {
            ShowWindow(other, SW_SHOW);
            ShowWindow(other, SW_RESTORE);
            bringToFront(other);
        }
        return 0;
    }
    // It always opens with its window up, even from the Run key's older
    // "--tray": with the taskbar hidden, a window starting in the tray
    // has no way up but a relaunch.
    (void)cmdLine;

    ImGui_ImplWin32_EnableDpiAwareness();
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    WNDCLASSEXW wc{sizeof(wc)};
    wc.style = CS_CLASSDC;
    wc.lpfnWndProc = wndProc;
    wc.hInstance = instance;
    wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(IDI_APP));
    wc.hIconSm = (HICON)LoadImageW(instance, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
                                   GetSystemMetrics(SM_CYSMICON), 0);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kClassName;
    RegisterClassExW(&wc);

    float scale = ImGui_ImplWin32_GetDpiScaleForMonitor(MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY));
    hwnd = CreateWindowExW(0, kClassName, L"kitchensink", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                           int(1360 * scale), int(860 * scale), nullptr, nullptr, instance, nullptr);
    // A sliver of DWM frame under the client area keeps the shadow; the
    // app paints over it, so it doesn't show.
    MARGINS margins{0, 0, 0, 1};
    DwmExtendFrameIntoClientArea(hwnd, &margins);
    // Recalculate the frame now WM_NCCALCSIZE has removed it.
    SetWindowPos(hwnd, nullptr, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER);
    taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    shellHook = RegisterWindowMessageW(L"SHELLHOOK");
    quitMessage = RegisterWindowMessageW(L"kitchensink-quit");
    // Let scripts send it from a lower integrity level too.
    ChangeWindowMessageFilterEx(hwnd, quitMessage, MSGFLT_ALLOW, nullptr);
    if (!createDevice()) {
        MessageBoxW(nullptr, L"Couldn't start Direct3D 11.", L"kitchensink", MB_ICONERROR);
        return 1;
    }

    IMGUI_CHECKVERSION();
    mainCtx = ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX11_Init(device, context);

    app = std::make_unique<ks::App>(
        hwnd, device, [] { PostMessageW(hwnd, WM_APP_WAKE, 0, 0); }, showNotification);
    app->SetScale(ImGui_ImplWin32_GetDpiScaleForHwnd(hwnd));
    applyTheme();
    addTrayIcon();
    if (launcher::create(instance, io.Fonts)) {
        ChangeWindowMessageFilterEx(hwnd, launcher::openMessage, MSGFLT_ALLOW, nullptr);
        ChangeWindowMessageFilterEx(hwnd, launcher::showMessage, MSGFLT_ALLOW, nullptr);
    }
    launcher::syncHook();
    // Up and in front, whatever the launcher asked for: the first
    // ShowWindow takes the launcher's show state (Hidden, Minimized), so a
    // second one makes sure.
    ShowWindow(hwnd, SW_SHOWNORMAL);
    ShowWindow(hwnd, SW_SHOWNORMAL);
    bringToFront(hwnd);
    UpdateWindow(hwnd);

    // Draw only when something happens: input, data from the server, or
    // once a second so "updated 3m ago" stays current; more often while the
    // cat's moving.
    bool running = true;
    while (running) {
        bool visible = IsWindowVisible(hwnd) && !IsIconic(hwnd);
        DWORD timeout = launcher::visible()                    ? 0
                        : !visible                             ? INFINITE
                        : (framesWanted > 0 || app->Busy()) ? 0
                        : app->FrameInterval() > 0          ? app->FrameInterval()
                                                            : 1000;
        timeout = std::min<DWORD>(timeout, app->FlushIn());
        MsgWaitForMultipleObjectsEx(0, nullptr, timeout, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) running = false;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            // ImGui needs a couple of frames to settle after input. The
            // shell's window events come with every title change anywhere:
            // only activations and flashes change what's drawn here at once
            // (the window list wakes the dashboard itself when it changes).
            bool quietShell = shellHook && msg.message == shellHook && msg.wParam != HSHELL_WINDOWACTIVATED &&
                              msg.wParam != HSHELL_RUDEAPPACTIVATED && msg.wParam != (HSHELL_REDRAW | HSHELL_HIGHBIT);
            if (!quietShell) framesWanted = 2;
        }
        if (!running) break;
        app->Pump();
        launcher::syncHook();
        // While it's open the launcher draws every frame (Present waits for
        // the display), as it's small and only up for a moment.
        launcher::render();
        if (!IsWindowVisible(hwnd) || IsIconic(hwnd)) continue;

        // Under the open launcher, only when something changed.
        if (!launcher::visible() || framesWanted > 0 || app->Busy()) renderFrame(true);
        if (framesWanted > 0) framesWanted--;
    }

    launcher::destroy();
    app.reset();
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    destroyDevice();
    CoUninitialize();
    ReleaseMutex(mutex);
    return 0;
}
