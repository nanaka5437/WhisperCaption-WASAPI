#pragma once

#include <windows.h>
#include "Recognizer.h"

void AppendHistory(HWND edit, const std::vector<Transcript::Cue>& cues);
bool SaveTranscript(HWND owner, std::vector<Transcript::Cue> cues);
void LayoutLog(HWND window);
