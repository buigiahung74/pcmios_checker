#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <timeapi.h>

#include "app/AppController.h"
#include "ui/OverlayUI.h"
#include "video/D3D11Renderer.h"

#include <imgui.h>
#include <imgui_impl_win32.h>
#include <imgui_impl_dx11.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <vector>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace {

struct WindowState {
    pcm::app::AppController* app = nullptr;
    pcm::video::D3D11Renderer* renderer = nullptr;
    pcm::ui::OverlayUI* ui = nullptr;
    bool mouseLocked = false;
    bool editMode = false;
    bool cursorHidden = false;
    bool rawInputRegistered = false;
    bool directDragging = false;
    bool uiDirty = true;
    bool heldVks[256]{};
};

void ComputeViewportScreenBounds(HWND hwnd, const pcm::ui::ViewportRect& vp, RECT& outClip, POINT& outCenter) {
    if (vp.width > 10.0f && vp.height > 10.0f) {
        POINT tl{static_cast<LONG>(vp.x), static_cast<LONG>(vp.y)};
        POINT br{static_cast<LONG>(vp.x + vp.width), static_cast<LONG>(vp.y + vp.height)};
        ClientToScreen(hwnd, &tl);
        ClientToScreen(hwnd, &br);
        outClip = {tl.x, tl.y, br.x, br.y};
    } else {
        RECT client{};
        GetClientRect(hwnd, &client);
        POINT tl{client.left, client.top};
        POINT br{client.right, client.bottom};
        ClientToScreen(hwnd, &tl);
        ClientToScreen(hwnd, &br);
        outClip = {tl.x, tl.y, br.x, br.y};
    }
    outCenter.x = (outClip.left + outClip.right) / 2;
    outCenter.y = (outClip.top + outClip.bottom) / 2;
}

bool RegisterRawMouse(HWND hwnd, bool noLegacy) {
    RAWINPUTDEVICE rid{};
    rid.usUsagePage = 0x01; // Generic Desktop Controls
    rid.usUsage = 0x02;     // Mouse
    // Match BlueStacks 0x330 (RIDEV_NOLEGACY | RIDEV_INPUTSINK | RIDEV_CAPTUREMOUSE) when locked.
    rid.dwFlags = noLegacy ? (RIDEV_NOLEGACY | RIDEV_INPUTSINK | RIDEV_CAPTUREMOUSE) : 0u;
    rid.hwndTarget = hwnd;
    if (RegisterRawInputDevices(&rid, 1, sizeof(rid)) == TRUE) {
        return true;
    }
    if (noLegacy) {
        rid.dwFlags = RIDEV_NOLEGACY;
        return RegisterRawInputDevices(&rid, 1, sizeof(rid)) == TRUE;
    }
    return false;
}

void PinCursorToViewport(HWND hwnd, WindowState& state, bool warpToCenter) {
    RECT clip{};
    POINT center{};
    ComputeViewportScreenBounds(hwnd, state.ui ? state.ui->LastViewport() : pcm::ui::ViewportRect{}, clip, center);
    if (warpToCenter) {
        SetCursorPos(center.x, center.y);
    }
    const LONG boxHalf = 6;
    RECT centerBox{
        (std::max)(clip.left, center.x - boxHalf),
        (std::max)(clip.top, center.y - boxHalf),
        (std::min)(clip.right, center.x + boxHalf + 1),
        (std::min)(clip.bottom, center.y + boxHalf + 1),
    };
    if (centerBox.right <= centerBox.left || centerBox.bottom <= centerBox.top) {
        centerBox = clip;
    }
    ClipCursor(&centerBox);
}

void ApplyMouseLockClipAndCursor(HWND hwnd, WindowState& state, bool lock) {
    if (state.mouseLocked != lock) {
        state.mouseLocked = lock;
        std::vector<pcm::protocol::TouchPacket> events;
        state.app->Keymap().SetMouseLocked(lock, events);
        state.app->EnqueueTouchEvents(events);
    }

    if (ImGui::GetCurrentContext() != nullptr) {
        ImGuiIO& io = ImGui::GetIO();
        if (lock) {
            io.ConfigFlags |= ImGuiConfigFlags_NoMouse;
        } else {
            io.ConfigFlags &= ~ImGuiConfigFlags_NoMouse;
        }
    }

    if (lock) {
        state.editMode = false;
        state.directDragging = false;
        state.rawInputRegistered = RegisterRawMouse(hwnd, true);
        PinCursorToViewport(hwnd, state, true);
        if (!state.cursorHidden) {
            ShowCursor(FALSE);
            state.cursorHidden = true;
        }
    } else {
        ClipCursor(nullptr);
        state.rawInputRegistered = RegisterRawMouse(hwnd, false);
        if (GetForegroundWindow() == hwnd) {
            RECT clip{};
            POINT center{};
            ComputeViewportScreenBounds(hwnd, state.ui ? state.ui->LastViewport() : pcm::ui::ViewportRect{}, clip, center);
            SetCursorPos(center.x, center.y);
        }
        if (state.cursorHidden) {
            ShowCursor(TRUE);
            state.cursorHidden = false;
        }
    }
}

bool RegisterRawMouse(HWND hwnd) {
    return RegisterRawMouse(hwnd, false);
}

bool MapClientPointToViewport(const pcm::ui::ViewportRect& vp, LPARAM lParam,
                              float& outXNorm, float& outYNorm) {
    if (vp.width <= 1.0f || vp.height <= 1.0f) return false;
    // Both WM_LBUTTON* lParam and ImGui single-viewport coordinates are Win32 client coordinates.
    const float fx = static_cast<float>(static_cast<short>(LOWORD(lParam)));
    const float fy = static_cast<float>(static_cast<short>(HIWORD(lParam)));
    if (fx < vp.x || fx > vp.x + vp.width || fy < vp.y || fy > vp.y + vp.height) {
        return false;
    }
    outXNorm = (fx - vp.x) / vp.width;
    outYNorm = (fy - vp.y) / vp.height;
    return true;
}

float ClampUnit(float v) {
    if (v < 0.0f) return 0.0f;
    if (v > 1.0f) return 1.0f;
    return v;
}

uint32_t ResolveVirtualKey(WPARAM wParam, LPARAM lParam) {
    uint32_t vk = static_cast<uint32_t>(wParam);
    if (vk == VK_PROCESSKEY) {
        const UINT sc = static_cast<UINT>((lParam >> 16) & 0xFF);
        const UINT mapped = MapVirtualKeyW(sc, MAPVK_VSC_TO_VK);
        if (mapped != 0) vk = static_cast<uint32_t>(mapped);
    }
    if (vk == VK_LSHIFT || vk == VK_RSHIFT) return VK_SHIFT;
    if (vk == VK_LCONTROL || vk == VK_RCONTROL) return VK_CONTROL;
    if (vk == VK_LMENU || vk == VK_RMENU) return VK_MENU;
    return vk;
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* state = reinterpret_cast<WindowState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));

    if (!state || !state->mouseLocked) {
        if (msg == WM_LBUTTONDOWN || msg == WM_LBUTTONUP ||
            msg == WM_RBUTTONDOWN || msg == WM_RBUTTONUP ||
            msg == WM_MBUTTONDOWN || msg == WM_MBUTTONUP ||
            msg == WM_MOUSEWHEEL || msg == WM_KEYDOWN ||
            msg == WM_KEYUP || msg == WM_CHAR) {
            if (state) state->uiDirty = true;
        } else if (msg == WM_MOUSEMOVE && state && !state->directDragging &&
                   (wParam & (MK_LBUTTON | MK_RBUTTON | MK_MBUTTON)) != 0) {
            state->uiDirty = true;
        }
        if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wParam, lParam)) {
            return true;
        }
    }

    switch (msg) {
        case WM_SIZE:
            if (state && state->renderer && wParam != SIZE_MINIMIZED) {
                state->renderer->ResizeSwapChain(LOWORD(lParam), HIWORD(lParam));
                state->uiDirty = true;
                if (state->mouseLocked) {
                    PinCursorToViewport(hwnd, *state, true);
                }
            }
            return 0;

        case WM_MOVE:
            if (state && state->mouseLocked && GetForegroundWindow() == hwnd) {
                PinCursorToViewport(hwnd, *state, true);
            }
            return 0;

        case WM_KILLFOCUS:
            if (state) {
                std::fill(std::begin(state->heldVks), std::end(state->heldVks), false);
                if (state->directDragging) {
                    state->directDragging = false;
                    ReleaseCapture();
                }
                if (state->mouseLocked) {
                    ApplyMouseLockClipAndCursor(hwnd, *state, false);
                } else if (state->app) {
                    std::vector<pcm::protocol::TouchPacket> events;
                    state->app->Keymap().ReleaseAll(events);
                    if (!events.empty()) state->app->EnqueueTouchEvents(events);
                }
                state->uiDirty = true;
            }
            return 0;

        case WM_ACTIVATE:
            if (state && LOWORD(wParam) == WA_INACTIVE) {
                std::fill(std::begin(state->heldVks), std::end(state->heldVks), false);
                if (state->mouseLocked) {
                    ApplyMouseLockClipAndCursor(hwnd, *state, false);
                }
            }
            return 0;

        case WM_KEYDOWN:
        case WM_SYSKEYDOWN: {
            if (!state || !state->app) break;
            const uint32_t vk = ResolveVirtualKey(wParam, lParam);
            const bool isRepeat = (lParam & (1LL << 30)) != 0;

            if (state->editMode && state->ui && state->ui->IsRebindingKey() && !isRepeat) {
                state->ui->HandleRebindKey(*state->app, vk);
                return 0;
            }
            if (vk == state->app->Keymap().Profile().vkToggleMouseLock && !isRepeat) {
                ApplyMouseLockClipAndCursor(hwnd, *state, !state->mouseLocked);
                return 0;
            }
            if (vk == state->app->Keymap().Profile().vkToggleEditMode && !isRepeat) {
                if (state->mouseLocked) ApplyMouseLockClipAndCursor(hwnd, *state, false);
                state->editMode = !state->editMode;
                return 0;
            }
            const bool unlockedHotkey =
                !state->mouseLocked &&
                !state->editMode &&
                !ImGui::GetIO().WantTextInput &&
                state->app->Keymap().AllowKeysWhenUnlocked() &&
                state->app->Keymap().IsBoundKeyboardVk(vk);
            if ((state->mouseLocked || unlockedHotkey) && !isRepeat) {
                if (vk < 256u) state->heldVks[vk] = true;
                std::vector<pcm::protocol::TouchPacket> events;
                state->app->Keymap().OnKeyEvent(vk, true, events);
                state->app->EnqueueTouchEvents(events);
                return 0;
            }
            break;
        }

        case WM_KEYUP:
        case WM_SYSKEYUP: {
            if (!state || !state->app) break;
            const uint32_t vk = ResolveVirtualKey(wParam, lParam);
            const bool unlockedHotkey =
                !state->mouseLocked &&
                !state->editMode &&
                !ImGui::GetIO().WantTextInput &&
                state->app->Keymap().AllowKeysWhenUnlocked() &&
                state->app->Keymap().IsBoundKeyboardVk(vk);
            if (state->mouseLocked || unlockedHotkey || (vk < 256u && state->heldVks[vk])) {
                if (vk < 256u) state->heldVks[vk] = false;
                std::vector<pcm::protocol::TouchPacket> events;
                state->app->Keymap().OnKeyEvent(vk, false, events);
                state->app->EnqueueTouchEvents(events);
                return 0;
            }
            break;
        }

        case WM_INPUT: {
            if (!state || !state->app || !state->mouseLocked) break;
            UINT size = 0;
            GetRawInputData(reinterpret_cast<HRAWINPUT>(lParam), RID_INPUT, nullptr, &size, sizeof(RAWINPUTHEADER));
            if (size > 0 && size <= 1024) {
                BYTE buf[1024]{};
                if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lParam), RID_INPUT, buf, &size, sizeof(RAWINPUTHEADER)) == size) {
                    const auto* raw = reinterpret_cast<const RAWINPUT*>(buf);
                    if (raw->header.dwType == RIM_TYPEMOUSE) {
                        const auto& m = raw->data.mouse;
                        if ((m.usFlags & MOUSE_MOVE_ABSOLUTE) == 0 && (m.lLastX != 0 || m.lLastY != 0)) {
                            LONG rx = m.lLastX;
                            LONG ry = m.lLastY;
                            const LONG peak = (std::max)(std::abs(rx), std::abs(ry));
                            if (peak > 16384L) {
                                const double scale = 16384.0 / static_cast<double>(peak);
                                rx = static_cast<LONG>(std::llround(static_cast<double>(rx) * scale));
                                ry = static_cast<LONG>(std::llround(static_cast<double>(ry) * scale));
                            }
                            state->app->Keymap().OnRawMouseDelta(static_cast<int32_t>(rx), static_cast<int32_t>(ry));
                        }
                        std::vector<pcm::protocol::TouchPacket> events;
                        if (m.usButtonFlags & RI_MOUSE_LEFT_BUTTON_DOWN) {
                            state->app->Keymap().OnKeyEvent(VK_LBUTTON, true, events);
                        }
                        if (m.usButtonFlags & RI_MOUSE_LEFT_BUTTON_UP) {
                            state->app->Keymap().OnKeyEvent(VK_LBUTTON, false, events);
                        }
                        if (m.usButtonFlags & RI_MOUSE_RIGHT_BUTTON_DOWN) {
                            state->app->Keymap().OnKeyEvent(VK_RBUTTON, true, events);
                        }
                        if (m.usButtonFlags & RI_MOUSE_RIGHT_BUTTON_UP) {
                            state->app->Keymap().OnKeyEvent(VK_RBUTTON, false, events);
                        }
                        if (m.usButtonFlags & RI_MOUSE_MIDDLE_BUTTON_DOWN) {
                            state->app->Keymap().OnKeyEvent(VK_MBUTTON, true, events);
                        }
                        if (m.usButtonFlags & RI_MOUSE_MIDDLE_BUTTON_UP) {
                            state->app->Keymap().OnKeyEvent(VK_MBUTTON, false, events);
                        }
                        if (m.usButtonFlags & RI_MOUSE_BUTTON_4_DOWN) {
                            state->app->Keymap().OnKeyEvent(VK_XBUTTON1, true, events);
                        }
                        if (m.usButtonFlags & RI_MOUSE_BUTTON_4_UP) {
                            state->app->Keymap().OnKeyEvent(VK_XBUTTON1, false, events);
                        }
                        if (m.usButtonFlags & RI_MOUSE_BUTTON_5_DOWN) {
                            state->app->Keymap().OnKeyEvent(VK_XBUTTON2, true, events);
                        }
                        if (m.usButtonFlags & RI_MOUSE_BUTTON_5_UP) {
                            state->app->Keymap().OnKeyEvent(VK_XBUTTON2, false, events);
                        }
                        state->app->EnqueueTouchEvents(events);
                    }
                }
            }
            if (GET_RAWINPUT_CODE_WPARAM(wParam) == RIM_INPUT) {
                return DefWindowProcW(hwnd, msg, wParam, lParam);
            }
            return 0;
        }

        case WM_RBUTTONDOWN:
        case WM_MBUTTONDOWN:
        case WM_XBUTTONDOWN: {
            if (state && state->editMode && state->ui && state->ui->IsRebindingKey()) {
                uint32_t mvk = VK_RBUTTON;
                if (msg == WM_MBUTTONDOWN) mvk = VK_MBUTTON;
                else if (msg == WM_XBUTTONDOWN) mvk = (GET_XBUTTON_WPARAM(wParam) == XBUTTON1) ? VK_XBUTTON1 : VK_XBUTTON2;
                state->ui->HandleRebindKey(*state->app, mvk);
                return 0;
            }
            break;
        }

        case WM_LBUTTONDOWN: {
            if (!state || !state->app || state->mouseLocked || state->editMode) break;
            float xn = 0.0f, yn = 0.0f;
            if (MapClientPointToViewport(state->ui->LastViewport(), lParam, xn, yn)) {
                state->directDragging = true;
                SetCapture(hwnd);
                state->ui->NotifyDirectTouch(xn, yn);
                std::vector<pcm::protocol::TouchPacket> events;
                state->app->Keymap().OnDirectTouch(pcm::protocol::TouchAction::Down, xn, yn, events);
                state->app->EnqueueTouchEvents(events);
            }
            break;
        }

        case WM_LBUTTONUP: {
            if (!state || !state->app || !state->directDragging) break;
            state->directDragging = false;
            ReleaseCapture();
            const auto& vp = state->ui->LastViewport();
            const float fx = static_cast<float>(static_cast<short>(LOWORD(lParam)));
            const float fy = static_cast<float>(static_cast<short>(HIWORD(lParam)));
            const float xn = vp.width > 1.0f ? ClampUnit((fx - vp.x) / vp.width) : 0.5f;
            const float yn = vp.height > 1.0f ? ClampUnit((fy - vp.y) / vp.height) : 0.5f;
            state->ui->NotifyDirectTouch(xn, yn);
            std::vector<pcm::protocol::TouchPacket> events;
            state->app->Keymap().OnDirectTouch(pcm::protocol::TouchAction::Up, xn, yn, events);
            state->app->EnqueueTouchEvents(events);
            break;
        }

        case WM_MOUSEMOVE: {
            if (!state || !state->app || !state->directDragging || state->mouseLocked) break;
            const auto& vp = state->ui->LastViewport();
            if (vp.width <= 1.0f || vp.height <= 1.0f) break;
            const float fx = static_cast<float>(static_cast<short>(LOWORD(lParam)));
            const float fy = static_cast<float>(static_cast<short>(HIWORD(lParam)));
            const float xn = ClampUnit((fx - vp.x) / vp.width);
            const float yn = ClampUnit((fy - vp.y) / vp.height);
            state->ui->NotifyDirectTouch(xn, yn);
            std::vector<pcm::protocol::TouchPacket> events;
            state->app->Keymap().OnDirectTouch(pcm::protocol::TouchAction::Move, xn, yn, events);
            if (!events.empty()) {
                state->app->EnqueueTouchEvents(events);
            }
            break;
        }

        case WM_CAPTURECHANGED: {
            if (state && state->app && state->directDragging && reinterpret_cast<HWND>(lParam) != hwnd) {
                state->directDragging = false;
                std::vector<pcm::protocol::TouchPacket> events;
                const auto& vp = state->ui->LastViewport();
                POINT pt{};
                GetCursorPos(&pt);
                ScreenToClient(hwnd, &pt);
                const float xn = vp.width > 1.0f ? ClampUnit((static_cast<float>(pt.x) - vp.x) / vp.width) : 0.5f;
                const float yn = vp.height > 1.0f ? ClampUnit((static_cast<float>(pt.y) - vp.y) / vp.height) : 0.5f;
                state->app->Keymap().OnDirectTouch(pcm::protocol::TouchAction::Up, xn, yn, events);
                state->app->EnqueueTouchEvents(events);
            }
            break;
        }

        case WM_DESTROY:
            if (state && state->mouseLocked) {
                ApplyMouseLockClipAndCursor(hwnd, *state, false);
            }
            PostQuitMessage(0);
            return 0;
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int nCmdShow) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    timeBeginPeriod(1);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_CLASSDC;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInstance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"PcmIosMainWindow";
    RegisterClassExW(&wc);

    HWND hwnd = CreateWindowExW(
        0, wc.lpszClassName, L"PCM iOS - iPhone XS USB Mirror & Keymapper",
        WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 1480, 820,
        nullptr, nullptr, hInstance, nullptr);
    if (!hwnd) return 1;

    pcm::app::AppController app;
    pcm::video::D3D11Renderer renderer;
    pcm::ui::OverlayUI ui;
    WindowState state{};
    state.app = &app;
    state.renderer = &renderer;
    state.ui = &ui;
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&state));

    std::string err;
    if (!renderer.Initialize(hwnd, 1480, 820, err)) {
        MessageBoxA(hwnd, err.c_str(), "Direct3D 11 Init Error", MB_ICONERROR);
        return 1;
    }

    app.Initialize();
    state.rawInputRegistered = RegisterRawMouse(hwnd);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    pcm::ui::OverlayUI::ApplyBlueStacksTheme();
    {
        ImGuiIO& io = ImGui::GetIO();
        if (GetFileAttributesW(L"C:\\Windows\\Fonts\\seguisb.ttf") != INVALID_FILE_ATTRIBUTES) {
            io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\seguisb.ttf", 15.5f, nullptr, io.Fonts->GetGlyphRangesVietnamese());
        } else if (GetFileAttributesW(L"C:\\Windows\\Fonts\\segoeui.ttf") != INVALID_FILE_ATTRIBUTES) {
            io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segoeui.ttf", 15.5f, nullptr, io.Fonts->GetGlyphRangesVietnamese());
        }
    }
    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX11_Init(renderer.Device(), renderer.Context());

    ShowWindow(hwnd, nCmdShow);
    UpdateWindow(hwnd);

    bool vsync = false;
    pcm::ui::PerformanceState perf{};
    auto prevTime = std::chrono::steady_clock::now();
    auto lastRenderTime = prevTime;
    auto lastVideoTime = prevTime - std::chrono::seconds(1);
    auto fpsWindowStart = prevTime;
    uint64_t loopFrames = 0;
    uint64_t renderFrames = 0;
    bool renderedMouseLocked = state.mouseLocked;
    pcm::video::DecodedFrameNV12 cachedFrame;
    pcm::protocol::VideoOrientation cachedRawOri = pcm::protocol::VideoOrientation::Portrait;
    int lastAppliedRot = -1;
    float lastAppliedSharpness = -1.0f;
    MSG msg{};
    bool running = true;
    while (running) {
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (!state.mouseLocked) {
                TranslateMessage(&msg);
            }
            DispatchMessageW(&msg);
            if (msg.message == WM_QUIT) running = false;
        }
        if (!running) break;

        auto now = std::chrono::steady_clock::now();
        const float dt = std::chrono::duration<float>(now - prevTime).count();
        prevTime = now;

        pcm::video::DecodedFrameNV12 incomingFrame;
        pcm::protocol::VideoOrientation incomingOri = pcm::protocol::VideoOrientation::Portrait;
        const bool gotVideo = app.TakeLatestVideoFrame(incomingFrame, incomingOri);
        if (gotVideo) {
            cachedFrame = std::move(incomingFrame);
            cachedRawOri = incomingOri;
            lastVideoTime = now;
        }

        const int rotMode = ui.VideoRotateMode();
        int rotCwSteps = 0;
        if (rotMode == 0) {
            if (cachedFrame.width > cachedFrame.height) {
                rotCwSteps = 0;
            } else if (cachedRawOri == pcm::protocol::VideoOrientation::LandscapeRight) {
                rotCwSteps = 3; // 90 deg CCW
            } else if (cachedRawOri == pcm::protocol::VideoOrientation::LandscapeLeft) {
                rotCwSteps = 1; // 90 deg CW
            } else if (cachedRawOri == pcm::protocol::VideoOrientation::PortraitUpsideDown) {
                rotCwSteps = 2;
            } else {
                rotCwSteps = 0;
            }
        } else {
            rotCwSteps = rotMode - 1; // 1->0, 2->1(90CW), 3->2(180), 4->3(270/90CCW)
        }

        pcm::protocol::VideoOrientation effectiveTouchOri = pcm::protocol::VideoOrientation::Portrait;
        const int touchMode = ui.TouchOrientMode();
        if (touchMode == 0) {
            if (rotMode == 0) {
                if (cachedFrame.width > cachedFrame.height &&
                    cachedRawOri == pcm::protocol::VideoOrientation::Portrait) {
                    effectiveTouchOri = pcm::protocol::VideoOrientation::LandscapeRight;
                } else {
                    effectiveTouchOri = cachedRawOri;
                }
            } else if (rotCwSteps == 3) {
                effectiveTouchOri = pcm::protocol::VideoOrientation::LandscapeRight;
            } else if (rotCwSteps == 1) {
                effectiveTouchOri = pcm::protocol::VideoOrientation::LandscapeLeft;
            } else if (rotCwSteps == 2) {
                effectiveTouchOri = pcm::protocol::VideoOrientation::PortraitUpsideDown;
            } else {
                effectiveTouchOri = pcm::protocol::VideoOrientation::Portrait;
            }
        } else {
            switch (touchMode) {
                case 2: effectiveTouchOri = pcm::protocol::VideoOrientation::LandscapeRight; break;
                case 3: effectiveTouchOri = pcm::protocol::VideoOrientation::LandscapeLeft; break;
                case 4: effectiveTouchOri = pcm::protocol::VideoOrientation::PortraitUpsideDown; break;
                default: effectiveTouchOri = pcm::protocol::VideoOrientation::Portrait; break;
            }
        }
        app.Keymap().SetVideoOrientation(effectiveTouchOri);
        if (renderer.VideoWidth() >= 2u && renderer.VideoHeight() >= 2u) {
            app.Keymap().SetViewportDimensions(renderer.VideoWidth(), renderer.VideoHeight());
        } else if (cachedFrame.width >= 2u && cachedFrame.height >= 2u) {
            app.Keymap().SetViewportDimensions(cachedFrame.width, cachedFrame.height);
        }

        app.TickInput(dt);
        ++loopFrames;

        const double fpsWindowSec = std::chrono::duration<double>(now - fpsWindowStart).count();
        if (fpsWindowSec >= 0.25) {
            perf.measuredLoopFps = static_cast<double>(loopFrames) / fpsWindowSec;
            perf.measuredRenderFps = static_cast<double>(renderFrames) / fpsWindowSec;
            loopFrames = 0;
            renderFrames = 0;
            fpsWindowStart = now;
            if (state.mouseLocked && GetForegroundWindow() == hwnd) {
                PinCursorToViewport(hwnd, state, false);
            }
            // Reconcile any physically released keys if Windows missed a WM_KEYUP edge.
            std::vector<pcm::protocol::TouchPacket> stuckRelease;
            for (uint32_t vk = 1; vk < 256u; ++vk) {
                if (state.heldVks[vk] && (GetAsyncKeyState(static_cast<int>(vk)) & 0x8000) == 0) {
                    state.heldVks[vk] = false;
                    app.Keymap().OnKeyEvent(vk, false, stuckRelease);
                }
            }
            if (!stuckRelease.empty()) {
                app.EnqueueTouchEvents(stuckRelease);
            }
        }

        const float sinceRenderSec = std::chrono::duration<float>(now - lastRenderTime).count();
        const bool liveVideo = std::chrono::duration<float>(now - lastVideoTime).count() < 0.150f;
        const float idleUiInterval = (state.editMode || !liveVideo) ? 0.016f : 0.050f;
        // Render on fresh decoded video frames, active UI edits, lock changes, or 20Hz UI keepalive.
        const bool needRender = gotVideo || vsync || state.editMode || state.uiDirty ||
                                (state.mouseLocked != renderedMouseLocked) ||
                                (sinceRenderSec >= idleUiInterval);

        if (needRender) {
            state.uiDirty = false;
            const float sharpness = ui.Sharpness();
            if ((gotVideo || rotCwSteps != lastAppliedRot || std::fabs(sharpness - lastAppliedSharpness) > 0.01f) &&
                cachedFrame.width >= 2 && cachedFrame.height >= 2) {
                renderer.UpdateVideoFrame(cachedFrame, rotCwSteps, sharpness);
                lastAppliedRot = rotCwSteps;
                lastAppliedSharpness = sharpness;
            }

            const bool prevLock = state.mouseLocked;
            ImGui_ImplDX11_NewFrame();
            ImGui_ImplWin32_NewFrame();
            ImGui::NewFrame();

            ui.Render(app, renderer, state.mouseLocked, state.editMode, vsync, &perf);
            if (state.mouseLocked != prevLock) {
                ApplyMouseLockClipAndCursor(hwnd, state, state.mouseLocked);
            }

            ImGui::Render();
            const float clearColor[4] = {0.06f, 0.07f, 0.09f, 1.0f};
            renderer.BeginBackbufferPass(clearColor, vsync);
            ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
            renderer.Present(vsync);
            ++renderFrames;
            lastRenderTime = std::chrono::steady_clock::now();
            renderedMouseLocked = state.mouseLocked;
        }

        const bool turboActive = perf.unlockMaxFps && !vsync && !IsIconic(hwnd) &&
                                 (GetForegroundWindow() == hwnd || state.mouseLocked);
        if (perf.targetLoopFps > 0 && !vsync) {
            const double targetSec = 1.0 / static_cast<double>(perf.targetLoopFps);
            for (;;) {
                const double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - now).count();
                if (elapsed >= targetSec) break;
                const double remainSec = targetSec - elapsed;
                if (remainSec > 0.0025 && !state.mouseLocked) {
                    HANDLE videoEvt = reinterpret_cast<HANDLE>(app.VideoReadyEventHandle());
                    const DWORD waitMs = static_cast<DWORD>(remainSec * 1000.0) - 1u;
                    if (videoEvt) {
                        MsgWaitForMultipleObjectsEx(1, &videoEvt, waitMs, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
                    } else {
                        Sleep(waitMs);
                    }
                    break;
                }
                YieldProcessor();
            }
        } else if (!turboActive && !vsync && !gotVideo) {
            HANDLE videoEvt = reinterpret_cast<HANDLE>(app.VideoReadyEventHandle());
            const DWORD waitMs = state.mouseLocked ? 1u : 4u;
            if (videoEvt) {
                MsgWaitForMultipleObjectsEx(1, &videoEvt, waitMs, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            } else {
                Sleep(waitMs);
            }
        } else if (turboActive) {
            YieldProcessor();
        }
    }

    ApplyMouseLockClipAndCursor(hwnd, state, false);
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();

    app.Shutdown();
    renderer.Shutdown();
    DestroyWindow(hwnd);
    UnregisterClassW(wc.lpszClassName, hInstance);
    timeEndPeriod(1);
    return 0;
}
