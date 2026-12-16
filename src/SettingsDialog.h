#pragma once

#include "AppPicker.h"
#include "AppSettings.h"

std::wstring ReadWindowText(HWND window);
std::wstring ChooseExistingFile(HWND owner, const std::wstring& initial, const wchar_t* filter,
    const std::filesystem::path& modelDirectory = {});
void FillLanguageSelection(HWND combo);
void SelectLanguage(HWND combo, const std::string& language);
std::string SelectedLanguage(HWND combo);
void RefreshOutputSelection(HWND combo, std::vector<OutputDevice>& outputs, const std::wstring& selected);
std::wstring SelectedOutput(HWND combo, const std::vector<OutputDevice>& outputs);
std::wstring AudioSourceLabel(const AppSettings& settings, const AudioApp& target);
const wchar_t* TranslationSettingsError(const TranslationSettings& settings, bool requireFiles = true);
bool EditAppSettings(HWND owner, HINSTANCE instance, const std::filesystem::path& path,
    AppSettings& settings, AudioApp& target, bool processLoopback);
