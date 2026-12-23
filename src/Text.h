#pragma once

#include <windows.h>
#include <string>

// UTF-8, as whisper.cpp takes and gives text, and UTF-16.
inline std::wstring Widen(const char *utf8)
{
	if (!utf8)
		return {};
	const int length = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, nullptr, 0);
	if (length <= 1)
		return {};
	std::wstring text(length - 1, L'\0');
	MultiByteToWideChar(CP_UTF8, 0, utf8, -1, text.data(), length);
	return text;
}

inline std::string Narrow(const std::wstring &text)
{
	const int length = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, nullptr, 0, nullptr, nullptr);
	if (length <= 1)
		return {};
	std::string bytes(length - 1, '\0');
	WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, bytes.data(), length, nullptr, nullptr);
	return bytes;
}

// Control characters become spaces, and the spaces around the text go.
inline std::wstring Trim(std::wstring text)
{
	for (auto &c : text)
		if (c < 32)
			c = L' ';
	const auto first = text.find_first_not_of(L' ');
	if (first == std::wstring::npos)
		return {};
	return text.substr(first, text.find_last_not_of(L' ') - first + 1);
}
