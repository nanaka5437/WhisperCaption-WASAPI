#pragma once

#include <windows.h>
#include "Recognizer.h"

std::wstring ReadWindowText(HWND window);
std::wstring ChooseExistingFile(HWND owner, const std::wstring& initial, const wchar_t* filter);
TranslationSettings LoadTranslationSettings(const std::wstring& path);
bool SaveTranslationSettings(const std::wstring& path, const TranslationSettings& settings);
const wchar_t* TranslationSettingsError(const TranslationSettings& settings);
bool EditTranslationSettings(HWND owner, HINSTANCE instance, TranslationSettings& settings);
