#include "AppPicker.h"
#include "PickerResource.h"
#include <Darkmodelib.h>

#include <audiopolicy.h>
#include <dwmapi.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <string_view>

namespace {
using Microsoft::WRL::ComPtr;

void AddApp(std::vector<AudioApp>& apps, DWORD pid, std::wstring title = {})
{
    if (!pid || pid == GetCurrentProcessId())
        return;
    const auto seen = std::find_if(apps.begin(), apps.end(),
        [pid](const AudioApp& app) { return app.Process.Id == pid; });
    if (seen != apps.end())
        return;

    std::wstring path(32768, L'\0');
    DWORD length = static_cast<DWORD>(path.size());
    const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid);
    if (!process)
        return;
    FILETIME created{}, exited{}, kernel{}, user{};
    const bool readable = WaitForSingleObject(process, 0) == WAIT_TIMEOUT
        && QueryFullProcessImageNameW(process, 0, path.data(), &length)
        && GetProcessTimes(process, &created, &exited, &kernel, &user);
    CloseHandle(process);
    if (!readable)
        return;

    const std::wstring_view fullPath(path.data(), length);
    const auto separator = fullPath.find_last_of(L"\\/");
    const auto name = separator == fullPath.npos ? fullPath : fullPath.substr(separator + 1);
    for (auto& character : title) {
        if (character == L'\r' || character == L'\n')
            character = L' ';
    }
    apps.push_back({{pid, created}, std::wstring(name), std::move(title), std::wstring(fullPath)});
}

BOOL CALLBACK FindCoreWindow(HWND window, LPARAM parameter)
{
    wchar_t cls[64]{};
    if (GetClassNameW(window, cls, ARRAYSIZE(cls))
            && wcscmp(cls, L"Windows.UI.Core.CoreWindow") == 0) {
        GetWindowThreadProcessId(window, reinterpret_cast<DWORD*>(parameter));
        return FALSE;
    }
    return TRUE;
}

BOOL CALLBACK CollectWindow(HWND window, LPARAM parameter)
{
    if (!IsWindowVisible(window) || GetWindow(window, GW_OWNER))
        return TRUE;
    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked)
        return TRUE;
    wchar_t title[512]{}, cls[64]{};
    if (!GetWindowTextW(window, title, ARRAYSIZE(title)))
        return TRUE;
    DWORD pid = 0;
    if (GetClassNameW(window, cls, ARRAYSIZE(cls)) && wcscmp(cls, L"ApplicationFrameWindow") == 0) {
        EnumChildWindows(window, FindCoreWindow, reinterpret_cast<LPARAM>(&pid));
        // Do not register ApplicationFrameHost.exe when the hosted UWP CoreWindow is unavailable.
        if (!pid)
            return TRUE;
    } else {
        GetWindowThreadProcessId(window, &pid);
    }
    try {
        AddApp(*reinterpret_cast<std::vector<AudioApp>*>(parameter), pid, title);
    } catch (...) {
        return FALSE;
    }
    return TRUE;
}

void CollectAudioSessions(std::vector<AudioApp>& apps)
{
    ComPtr<IMMDeviceEnumerator> enumerator;
    ComPtr<IMMDeviceCollection> devices;
    UINT deviceCount = 0;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER,
                IID_PPV_ARGS(enumerator.GetAddressOf())))
            || FAILED(enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &devices))
            || FAILED(devices->GetCount(&deviceCount)))
        return;

    for (UINT i = 0; i < deviceCount; ++i) {
        ComPtr<IMMDevice> device;
        ComPtr<IAudioSessionManager2> manager;
        ComPtr<IAudioSessionEnumerator> sessions;
        int sessionCount = 0;
        if (FAILED(devices->Item(i, &device))
                || FAILED(device->Activate(__uuidof(IAudioSessionManager2), CLSCTX_INPROC_SERVER,
                    nullptr, reinterpret_cast<void**>(manager.GetAddressOf())))
                || FAILED(manager->GetSessionEnumerator(&sessions))
                || FAILED(sessions->GetCount(&sessionCount)))
            continue;
        for (int j = 0; j < sessionCount; ++j) {
            ComPtr<IAudioSessionControl> session;
            ComPtr<IAudioSessionControl2> control;
            DWORD pid = 0;
            AudioSessionState state = AudioSessionStateExpired;
            if (SUCCEEDED(sessions->GetSession(j, &session)) && SUCCEEDED(session.As(&control))
                    && SUCCEEDED(session->GetState(&state)) && state != AudioSessionStateExpired
                    && control->IsSystemSoundsSession() == S_FALSE
                    && SUCCEEDED(control->GetProcessId(&pid)))
                AddApp(apps, pid);
        }
    }
}

struct Picker {
    std::vector<AudioApp> Apps;
    AudioApp Selected;

    void Refresh(HWND dialog)
    {
        constexpr size_t NoSelection = static_cast<size_t>(-1);
        const auto previous = static_cast<size_t>(SendDlgItemMessageW(
            dialog, IDC_AUDIO_APP_LIST, LB_GETCURSEL, 0, 0));
        const AudioProcess keep = previous < Apps.size() ? Apps[previous].Process : AudioProcess{};
        Apps.clear();
        EnumWindows(CollectWindow, reinterpret_cast<LPARAM>(&Apps));
        CollectAudioSessions(Apps);
        std::sort(Apps.begin(), Apps.end(), [](const AudioApp& left, const AudioApp& right) {
            const auto order = CompareStringOrdinal(left.Name.c_str(), -1, right.Name.c_str(), -1, TRUE);
            return order == CSTR_EQUAL ? left.Process.Id < right.Process.Id : order == CSTR_LESS_THAN;
        });
        HWND list = GetDlgItem(dialog, IDC_AUDIO_APP_LIST);
        SendMessageW(list, LB_RESETCONTENT, 0, 0);
        size_t selected = NoSelection;
        int extent = 0;
        HDC dc = GetDC(list);
        const auto font = reinterpret_cast<HFONT>(SendMessageW(list, WM_GETFONT, 0, 0));
        const auto oldFont = dc && font ? SelectObject(dc, font) : nullptr;
        for (size_t i = 0; i < Apps.size(); ++i) {
            const auto& app = Apps[i];
            auto label = app.Name + L" (" + std::to_wstring(app.Process.Id) + L")";
            if (!app.Title.empty())
                label += L"  " + app.Title;
            SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
            SIZE size{};
            if (dc && GetTextExtentPoint32W(dc, label.c_str(), static_cast<int>(label.size()), &size))
                extent = std::max<int>(extent, size.cx);
            if (app.Process.Id == keep.Id && CompareFileTime(&app.Process.Created, &keep.Created) == 0)
                selected = i;
        }
        const int dpi = dc ? GetDeviceCaps(dc, LOGPIXELSX) : 96;
        const int padding = MulDiv(12, dpi > 0 ? dpi : 96, 96);
        if (oldFont && oldFont != HGDI_ERROR)
            SelectObject(dc, oldFont);
        if (dc)
            ReleaseDC(list, dc);
        SendMessageW(list, LB_SETHORIZONTALEXTENT, extent + padding, 0);
        if (selected != NoSelection)
            SendMessageW(list, LB_SETCURSEL, selected, 0);
        SetDlgItemTextW(dialog, IDC_AUDIO_APP_COUNT, (std::to_wstring(Apps.size()) + L" 件").c_str());
        EnableWindow(GetDlgItem(dialog, IDOK), selected != NoSelection);
    }

    void Confirm(HWND dialog)
    {
        const auto index = static_cast<size_t>(SendDlgItemMessageW(dialog, IDC_AUDIO_APP_LIST, LB_GETCURSEL, 0, 0));
        if (index < Apps.size()) {
            Selected = std::move(Apps[index]);
            EndDialog(dialog, IDOK);
        }
    }
};

INT_PTR CALLBACK PickerProc(HWND dialog, UINT msg, WPARAM wp, LPARAM lp)
{
    auto* picker = reinterpret_cast<Picker*>(GetWindowLongPtrW(dialog, DWLP_USER));
    try {
        if (msg == WM_INITDIALOG) {
            picker = reinterpret_cast<Picker*>(lp);
            SetWindowLongPtrW(dialog, DWLP_USER, reinterpret_cast<LONG_PTR>(picker));
            picker->Refresh(dialog);
            dmlib::setDarkWndNotifySafe(dialog);
            return TRUE;
        }
        if (msg != WM_COMMAND || !picker)
            return FALSE;
        switch (LOWORD(wp)) {
        case IDC_REFRESH_AUDIO_APPS:
            picker->Refresh(dialog);
            return TRUE;
        case IDC_AUDIO_APP_LIST:
            if (HIWORD(wp) == LBN_SELCHANGE)
                EnableWindow(GetDlgItem(dialog, IDOK),
                    SendDlgItemMessageW(dialog, IDC_AUDIO_APP_LIST, LB_GETCURSEL, 0, 0) != LB_ERR);
            else if (HIWORD(wp) == LBN_DBLCLK)
                picker->Confirm(dialog);
            return TRUE;
        case IDOK:
            picker->Confirm(dialog);
            return TRUE;
        case IDCANCEL:
            EndDialog(dialog, IDCANCEL);
            return TRUE;
        }
    } catch (...) {
        EndDialog(dialog, -1);
        return TRUE;
    }
    return FALSE;
}
}

AudioApp FindAudioApp(const std::wstring& path, const std::wstring& title)
{
    std::vector<AudioApp> apps;
    EnumWindows(CollectWindow, reinterpret_cast<LPARAM>(&apps));
    CollectAudioSessions(apps);
    const AudioApp* byPath = nullptr;
    const AudioApp* byTitle = nullptr;
    size_t paths = 0, titles = 0;
    for (const auto& app : apps) {
        if (CompareStringOrdinal(app.Path.c_str(), -1, path.c_str(), -1, TRUE) != CSTR_EQUAL)
            continue;
        byPath = &app;
        ++paths;
        if (!title.empty() && app.Title == title) {
            byTitle = &app;
            ++titles;
        }
    }
    if (titles == 1)
        return *byTitle;
    if (paths == 1)
        return *byPath;
    return {};
}

bool IsAudioAppRunning(const AudioApp& app)
{
    if (!app.Process.Id)
        return false;
    const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, app.Process.Id);
    if (!process)
        return false;
    FILETIME created{}, exited{}, kernel{}, user{};
    const bool running = WaitForSingleObject(process, 0) == WAIT_TIMEOUT
        && GetProcessTimes(process, &created, &exited, &kernel, &user)
        && CompareFileTime(&created, &app.Process.Created) == 0;
    CloseHandle(process);
    return running;
}

bool PickAudioApp(HWND owner, HINSTANCE instance, AudioApp& target)
{
    Picker picker;
    const INT_PTR result = DialogBoxParamW(instance, MAKEINTRESOURCEW(IDD_AUDIO_APPS), owner,
        PickerProc, reinterpret_cast<LPARAM>(&picker));
    if (result == -1)
        MessageBoxW(owner, L"ソフトの一覧を開けませんでした。", L"WhisperCaption WASAPI", MB_ICONERROR);
    if (result != IDOK)
        return false;
    target = std::move(picker.Selected);
    return true;
}
