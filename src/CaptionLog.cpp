#include "CaptionLog.h"
#include "PickerResource.h"
#include "WebVtt.h"
#include <commdlg.h>
#include <fstream>

namespace {
std::wstring HistoryLines(const std::vector<Transcript::Cue>& cues)
{
    std::wstring lines;
    for (const auto& cue : cues)
        lines += cue.Clock + L"  " + cue.Text + L"\r\n";
    return lines;
}

std::wstring Timestamp(std::wstring time, bool vtt)
{
    if (time.find(L':') == 1)
        time.insert(0, 1, L'0');
    auto dot = time.find(L'.');
    if (dot == std::wstring::npos) {
        dot = time.size();
        time += L'.';
    }
    time[dot] = vtt ? L'.' : L',';
    time.resize(dot + 4, L'0');
    return time;
}

} // namespace

// Snapshot the cues before opening the modal file picker, which pumps timer messages.
// Returns false only when writing failed; true when saved or canceled.
bool SaveTranscript(HWND owner, const std::vector<Transcript::Cue> cues)
{
    wchar_t file[MAX_PATH] = L"WhisperCaption-WASAPI";
    OPENFILENAMEW dialog{};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = owner;
    dialog.lpstrFile = file;
    dialog.nMaxFile = MAX_PATH;
    dialog.lpstrFilter = L"テキスト (*.txt)\0*.txt\0SubRip (*.srt)\0*.srt\0WebVTT (*.vtt)\0*.vtt\0";
    dialog.lpstrDefExt = L"txt";
    dialog.nFilterIndex = 1;
    dialog.Flags = OFN_OVERWRITEPROMPT | OFN_NOCHANGEDIR | OFN_PATHMUSTEXIST;
    if (!GetSaveFileNameW(&dialog))
        return true;

    std::wstring content;
    if (dialog.nFilterIndex == 1) {
        content = HistoryLines(cues);
    } else {
        const bool vtt = dialog.nFilterIndex == 3;
        if (vtt)
            content = L"WEBVTT\r\n\r\n";
        size_t index = 0;
        for (const auto &cue : cues) {
            if (!vtt)
                content += std::to_wstring(++index) + L"\r\n";
            content += Timestamp(cue.Start, vtt) + L" --> " + Timestamp(cue.End, vtt)
                + L"\r\n" + (vtt ? EscapeWebVtt(cue.Text) : SanitizeSrtText(cue.Text)) + L"\r\n\r\n";
        }
    }
    const int length = static_cast<int>(content.size());
    std::string bytes(WideCharToMultiByte(CP_UTF8, 0, content.data(), length, nullptr, 0, nullptr, nullptr), '\0');
    WideCharToMultiByte(CP_UTF8, 0, content.data(), length, bytes.data(), static_cast<int>(bytes.size()), nullptr, nullptr);
    std::ofstream output(file, std::ios::binary);
    output << bytes;
    output.close();
    return !!output;
}


void AppendHistory(HWND edit, const std::vector<Transcript::Cue>& cues)
{
    if (cues.empty())
        return;
    const auto lines = HistoryLines(cues);
    SCROLLINFO scroll{};
    scroll.cbSize = sizeof(scroll);
    scroll.fMask = SIF_POS | SIF_PAGE | SIF_RANGE;
    const bool bottom = !GetScrollInfo(edit, SB_VERT, &scroll)
        || scroll.nPos + static_cast<int>(scroll.nPage) > scroll.nMax;
    DWORD start, end;
    SendMessage(edit, EM_GETSEL, reinterpret_cast<WPARAM>(&start), reinterpret_cast<LPARAM>(&end));
    const auto first = SendMessage(edit, EM_GETFIRSTVISIBLELINE, 0, 0);
    SendMessage(edit, WM_SETREDRAW, FALSE, 0);
    const int length = GetWindowTextLengthW(edit);
    SendMessage(edit, EM_SETSEL, length, length);
    SendMessage(edit, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>(lines.c_str()));
    SendMessage(edit, EM_SETSEL, start, end);
    if (bottom)
        SendMessage(edit, WM_VSCROLL, SB_BOTTOM, 0);
    else
        SendMessage(edit, EM_LINESCROLL, 0, first - SendMessage(edit, EM_GETFIRSTVISIBLELINE, 0, 0));
    SendMessage(edit, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(edit, nullptr, TRUE);
}

void LayoutLog(HWND window)
{
    RECT area{};
    GetClientRect(window, &area);
    RECT units{8, 8, 54, 16};
    MapDialogRect(window, &units);
    const int x = units.left, y = units.top, w = units.right, h = units.bottom;
    const int width = area.right - 2 * x;
    const int bottom = area.bottom - y - h;
    auto place = [&](int id, int left, int top, int cx, int cy) {
        MoveWindow(GetDlgItem(window, id), left, top, cx, cy, TRUE);
    };
    place(IDC_LOG_STATUS, x, y, width, h);
    place(IDC_LOG_HISTORY, x, y + h, width, bottom - 3 * h - 2 * y);
    place(IDC_LOG_PARTIAL, x, bottom - 2 * h, width, 2 * h);
    place(IDC_LOG_OVERLAY, x, bottom, w, h);
    place(IDC_LOG_TRANSLATE, x + w, bottom, w, h);
    place(IDC_LOG_TOPMOST, x + 2 * w, bottom, w, h);
    place(IDC_LOG_PAUSE, area.right - 3 * (x + w), bottom, w, h);
    place(IDC_LOG_SAVE, area.right - 2 * (x + w), bottom, w, h);
    place(IDC_LOG_CLEAR, area.right - x - w, bottom, w, h);
}
