#include "CaptionLog.h"
#include "PickerResource.h"
#include "WebVtt.h"
#include <commdlg.h>
#include <algorithm>
#include <cwchar>
#include <filesystem>
#include <limits>
#include <string>

namespace {
std::wstring HistoryLine(const Transcript::Cue& cue)
{
    return cue.Clock + L"  " + cue.Text + L"\r\n";
}

std::wstring HistoryLines(const std::vector<Transcript::Cue>& cues)
{
    std::wstring lines;
    for (const auto& cue : cues)
        lines += HistoryLine(cue);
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

bool WriteAllBytes(HANDLE file, const char* data, size_t size)
{
    size_t offset = 0;
    while (offset < size) {
        const DWORD chunk = static_cast<DWORD>((std::min)(size - offset, static_cast<size_t>(1024 * 1024)));
        DWORD written = 0;
        if (!WriteFile(file, data + offset, chunk, &written, nullptr) || written == 0)
            return false;
        offset += written;
    }
    return true;
}

std::wstring ExtendedWin32Path(const std::filesystem::path& path)
{
    const std::wstring raw = path.wstring();
    if (raw.size() < MAX_PATH - 32 || raw.rfind(L"\\\\?\\", 0) == 0)
        return raw;
    DWORD needed = GetFullPathNameW(raw.c_str(), 0, nullptr, nullptr);
    if (needed == 0)
        return raw;
    std::wstring full(needed, L'\0');
    DWORD written = GetFullPathNameW(raw.c_str(), needed, full.data(), nullptr);
    if (written == 0 || written >= needed)
        return raw;
    full.resize(written);
    if (full.rfind(L"\\\\?\\", 0) == 0)
        return full;
    if (full.rfind(L"\\\\", 0) == 0)
        return L"\\\\?\\UNC\\" + full.substr(2);
    return L"\\\\?\\" + full;
}

bool WriteFileAtomically(const std::filesystem::path& target, const std::string& bytes)
{
    const auto parent = target.has_parent_path() ? target.parent_path() : std::filesystem::path(L".");
    const auto base = target.filename().wstring();
    const DWORD pid = GetCurrentProcessId();
    const ULONGLONG tick = GetTickCount64();
    const std::wstring targetWinPath = ExtendedWin32Path(target);

    HANDLE handle = INVALID_HANDLE_VALUE;
    std::wstring tempWinPath;
    for (unsigned attempt = 0; attempt < 64; ++attempt) {
        const auto tempPath = parent / (base + L".tmp." + std::to_wstring(pid) + L"."
            + std::to_wstring(tick) + L"." + std::to_wstring(attempt));
        tempWinPath = ExtendedWin32Path(tempPath);
        handle = CreateFileW(tempWinPath.c_str(), GENERIC_WRITE, 0, nullptr,
            CREATE_NEW, FILE_ATTRIBUTE_TEMPORARY, nullptr);
        if (handle != INVALID_HANDLE_VALUE)
            break;
        if (GetLastError() != ERROR_FILE_EXISTS)
            return false;
    }
    if (handle == INVALID_HANDLE_VALUE)
        return false;

    const bool ok = WriteAllBytes(handle, bytes.data(), bytes.size()) && FlushFileBuffers(handle);
    CloseHandle(handle);
    if (!ok) {
        DeleteFileW(tempWinPath.c_str());
        return false;
    }
    if (!MoveFileExW(tempWinPath.c_str(), targetWinPath.c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tempWinPath.c_str());
        return false;
    }
    return true;
}

} // namespace

// Snapshot the cues before opening the modal file picker, which pumps timer messages.
// Returns false only when writing or the save dialog failed; true when saved or canceled.
bool SaveTranscript(HWND owner, const std::vector<Transcript::Cue> cues)
{
    std::wstring file(32768, L'\0');
    constexpr wchar_t DefaultName[] = L"WhisperCaption-WASAPI";
    std::copy_n(DefaultName, std::size(DefaultName), file.data());

    OPENFILENAMEW dialog{};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = owner;
    dialog.lpstrFile = file.data();
    dialog.nMaxFile = static_cast<DWORD>(file.size());
    dialog.lpstrFilter = L"テキスト (*.txt)\0*.txt\0SubRip (*.srt)\0*.srt\0WebVTT (*.vtt)\0*.vtt\0";
    dialog.lpstrDefExt = L"txt";
    dialog.nFilterIndex = 1;
    dialog.Flags = OFN_OVERWRITEPROMPT | OFN_NOCHANGEDIR | OFN_PATHMUSTEXIST;
    if (!GetSaveFileNameW(&dialog))
        return CommDlgExtendedError() == 0;

    const std::filesystem::path targetPath(file.c_str());
    const std::wstring ext = targetPath.extension().wstring();
    enum class ExportFormat { Txt, Srt, Vtt };
    ExportFormat format = dialog.nFilterIndex == 2 ? ExportFormat::Srt
        : dialog.nFilterIndex == 3 ? ExportFormat::Vtt : ExportFormat::Txt;
    if (!_wcsicmp(ext.c_str(), L".txt"))
        format = ExportFormat::Txt;
    else if (!_wcsicmp(ext.c_str(), L".srt"))
        format = ExportFormat::Srt;
    else if (!_wcsicmp(ext.c_str(), L".vtt"))
        format = ExportFormat::Vtt;

    std::wstring content;
    if (format == ExportFormat::Txt) {
        content = HistoryLines(cues);
    } else {
        const bool vtt = format == ExportFormat::Vtt;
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
    std::string bytes;
    const bool addBom = format != ExportFormat::Vtt;
    if (addBom)
        bytes.assign("\xEF\xBB\xBF", 3);
    if (!content.empty()) {
        if (content.size() > static_cast<size_t>((std::numeric_limits<int>::max)()))
            return false;
        const int length = static_cast<int>(content.size());
        const int utf8Length = WideCharToMultiByte(CP_UTF8, 0, content.data(), length,
            nullptr, 0, nullptr, nullptr);
        if (utf8Length <= 0)
            return false;
        const size_t offset = bytes.size();
        bytes.resize(offset + static_cast<size_t>(utf8Length));
        if (WideCharToMultiByte(CP_UTF8, 0, content.data(), length,
                bytes.data() + offset, utf8Length, nullptr, nullptr) <= 0)
            return false;
    }
    return WriteFileAtomically(targetPath, bytes);
}


void AppendHistory(HWND edit, const std::vector<Transcript::Cue>& cues,
    std::deque<size_t>& displayedLengths, size_t maxCues)
{
    if (cues.empty())
        return;

    size_t startIndex = 0;
    bool resetAll = false;
    if (maxCues > 0 && cues.size() >= maxCues) {
        startIndex = cues.size() - maxCues;
        resetAll = true;
    }

    std::wstring lines;
    std::vector<size_t> addedLengths;
    addedLengths.reserve(cues.size() - startIndex);
    for (size_t i = startIndex; i < cues.size(); ++i) {
        const auto line = HistoryLine(cues[i]);
        addedLengths.push_back(line.size());
        lines += line;
    }

    SCROLLINFO scroll{};
    scroll.cbSize = sizeof(scroll);
    scroll.fMask = SIF_POS | SIF_PAGE | SIF_RANGE;
    const bool bottom = !GetScrollInfo(edit, SB_VERT, &scroll)
        || scroll.nPos + static_cast<int>(scroll.nPage) > scroll.nMax;
    DWORD start = 0, end = 0;
    SendMessage(edit, EM_GETSEL, reinterpret_cast<WPARAM>(&start), reinterpret_cast<LPARAM>(&end));
    const auto first = SendMessage(edit, EM_GETFIRSTVISIBLELINE, 0, 0);

    SendMessage(edit, WM_SETREDRAW, FALSE, 0);
    if (resetAll) {
        SetWindowTextW(edit, lines.c_str());
        displayedLengths.assign(addedLengths.begin(), addedLengths.end());
        start = end = 0;
    } else {
        const int length = GetWindowTextLengthW(edit);
        SendMessage(edit, EM_SETSEL, length, length);
        SendMessage(edit, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>(lines.c_str()));
        for (size_t len : addedLengths)
            displayedLengths.push_back(len);

        size_t trimChars = 0;
        while (maxCues > 0 && displayedLengths.size() > maxCues) {
            trimChars += displayedLengths.front();
            displayedLengths.pop_front();
        }
        if (trimChars > 0) {
            const auto linesBefore = SendMessage(edit, EM_GETLINECOUNT, 0, 0);
            SendMessage(edit, EM_SETSEL, 0, static_cast<LPARAM>(trimChars));
            SendMessage(edit, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>(L""));
            const auto linesAfter = SendMessage(edit, EM_GETLINECOUNT, 0, 0);
            const auto removedLines = (std::max)(LRESULT(0), linesBefore - linesAfter);
            const DWORD trim = static_cast<DWORD>((std::min)(trimChars, static_cast<size_t>((std::numeric_limits<DWORD>::max)())));
            start = start > trim ? start - trim : 0;
            end = end > trim ? end - trim : 0;
            SendMessage(edit, EM_SETSEL, start, end);
            if (bottom) {
                SendMessage(edit, WM_VSCROLL, SB_BOTTOM, 0);
            } else {
                const auto targetLine = (std::max)(LRESULT(0), first - removedLines);
                SendMessage(edit, EM_LINESCROLL, 0, targetLine - SendMessage(edit, EM_GETFIRSTVISIBLELINE, 0, 0));
            }
            SendMessage(edit, WM_SETREDRAW, TRUE, 0);
            RedrawWindow(edit, nullptr, nullptr, RDW_ERASE | RDW_FRAME | RDW_INVALIDATE | RDW_ALLCHILDREN);
            return;
        }
        SendMessage(edit, EM_SETSEL, start, end);
    }
    if (bottom)
        SendMessage(edit, WM_VSCROLL, SB_BOTTOM, 0);
    else if (!resetAll)
        SendMessage(edit, EM_LINESCROLL, 0, first - SendMessage(edit, EM_GETFIRSTVISIBLELINE, 0, 0));
    SendMessage(edit, WM_SETREDRAW, TRUE, 0);
    RedrawWindow(edit, nullptr, nullptr, RDW_ERASE | RDW_FRAME | RDW_INVALIDATE | RDW_ALLCHILDREN);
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
