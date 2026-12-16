#pragma once

#include <string>
#include <string_view>

namespace SubtitleFormat {
// Normalize line endings to CRLF and drop blank lines so that cue text cannot
// prematurely terminate a WebVTT or SRT cue block.
inline std::wstring NormalizeCueLines(std::wstring_view text, bool escapeWebVtt)
{
	std::wstring result;
	result.reserve(text.size());
	size_t i = 0;
	bool wroteLine = false;
	while (i < text.size()) {
		size_t end = i;
		while (end < text.size() && text[end] != L'\r' && text[end] != L'\n')
			++end;
		std::wstring_view line = text.substr(i, end - i);
		const size_t first = line.find_first_not_of(L" \t");
		if (first != std::wstring_view::npos) {
			const size_t last = line.find_last_not_of(L" \t");
			line = line.substr(first, last - first + 1);
			if (wroteLine)
				result += L"\r\n";
			for (size_t k = 0; k < line.size(); ++k) {
				const wchar_t c = line[k];
				if (escapeWebVtt) {
					switch (c) {
					case L'&': result += L"&amp;"; break;
					case L'<': result += L"&lt;"; break;
					case L'>': result += L"&gt;"; break;
					default: result += c; break;
					}
				} else {
					// Avoid literal "-->" inside SRT cue text confusing strict parsers.
					if (c == L'-' && k + 2 < line.size() && line[k + 1] == L'-' && line[k + 2] == L'>') {
						result += L"-- >";
						k += 2;
					} else {
						result += c;
					}
				}
			}
			wroteLine = true;
		}
		if (end < text.size()) {
			if (text[end] == L'\r' && end + 1 < text.size() && text[end + 1] == L'\n')
				i = end + 2;
			else
				i = end + 1;
		} else {
			break;
		}
	}
	return result;
}
} // namespace SubtitleFormat

// Captions are plain text, including anything that looks like a cue tag.
inline std::wstring EscapeWebVtt(std::wstring_view text)
{
	return SubtitleFormat::NormalizeCueLines(text, true);
}

inline std::wstring SanitizeSrtText(std::wstring_view text)
{
	return SubtitleFormat::NormalizeCueLines(text, false);
}
