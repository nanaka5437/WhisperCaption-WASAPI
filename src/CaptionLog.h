#pragma once

#include <windows.h>
#include <deque>
#include <vector>
#include "Recognizer.h"

constexpr size_t MaxVisibleHistoryCues = 5000;

void AppendHistory(HWND edit, const std::vector<Transcript::Cue>& cues,
    std::deque<size_t>& displayedLengths, size_t maxCues = MaxVisibleHistoryCues);
bool SaveTranscript(HWND owner, std::vector<Transcript::Cue> cues);
void LayoutLog(HWND window);
