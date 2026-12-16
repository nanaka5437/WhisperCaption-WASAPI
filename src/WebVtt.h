#pragma once

#include <string>
#include <string_view>

// Captions are plain text, including anything that looks like a cue tag.
inline std::wstring EscapeWebVtt(std::wstring_view text)
{
	std::wstring result;
	result.reserve(text.size());
	for (wchar_t c : text) {
		switch (c) {
		case L'&': result += L"&amp;"; break;
		case L'<': result += L"&lt;"; break;
		case L'>': result += L"&gt;"; break;
		default: result += c; break;
		}
	}
	return result;
}
