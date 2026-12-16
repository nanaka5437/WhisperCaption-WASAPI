#pragma once

#include <cstddef>
#include <string_view>

namespace CaptionTiming {
// Clipping a segment or advancing its start can collapse both timestamps
// onto the same millisecond. SRT and WebVTT need a positive duration.
inline long long EndMilliseconds(long long startMs, long long endMs)
{
	return endMs > startMs ? endMs : startMs + 1;
}

// Only the first segment can replay the end of the preceding window.
inline bool Replayed(std::wstring_view previous, std::wstring_view current,
		bool first, long long offset, size_t overlap)
{
	return first && offset >= 0 && static_cast<size_t>(offset) < overlap && previous == current;
}

// An ellipsis often marks the point where Whisper ran out of audio.
inline bool SentenceEnd(std::wstring_view text)
{
	const auto end = text.find_last_not_of(L" \t\"'”’」』)");
	if (end == text.npos)
		return false;
	if (text[end] == L'.')
		return !end || text[end - 1] != L'.';
	return std::wstring_view(L"?!。？！").find(text[end]) != text.npos;
}

// Only the overlay waits. History and exports always use the original cues.
struct Display {
	size_t Next = 0;
	unsigned long long Earliest = 0;

	bool Advance(size_t count, unsigned long long now, int minimumMs)
	{
		if (Next >= count || now < Earliest)
			return false;
		// Bound lag in a burst without dropping anything from the transcript.
		if (minimumMs <= 0) {
			Next = count;
			Earliest = now;
			return true;
		}
		if (count - Next > 4)
			Next = count - 3;
		else
			++Next;
		Earliest = now + static_cast<unsigned long long>(minimumMs);
		return true;
	}
};
}
