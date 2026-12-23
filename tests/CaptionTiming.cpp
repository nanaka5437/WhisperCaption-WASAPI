#undef NDEBUG // The checks below are the test: keep them in Release builds.
#include "../src/CaptionTiming.h"
#include <cassert>

int main()
{
	using CaptionTiming::EndMilliseconds;
	assert(EndMilliseconds(0, 0) == 1);
	assert(EndMilliseconds(3599999, 3599999) == 3600000);
	assert(EndMilliseconds(1200, 1100) == 1201);
	assert(EndMilliseconds(1200, 1550) == 1550);

	// Captions committed together are shown one after another.
	CaptionTiming::Display display;
	assert(!display.Advance(0, 1000, 1800));
	assert(display.Advance(3, 1000, 1800) && display.Next == 1);
	assert(!display.Advance(3, 2799, 1800));
	assert(display.Advance(3, 2800, 1800) && display.Next == 2);
	assert(display.Advance(3, 4600, 1800) && display.Next == 3);
	assert(!display.Advance(3, 9000, 1800));
	// Behind by more than four: skip ahead. No minimum: the newest at once.
	assert(display.Advance(9, 9000, 1800) && display.Next == 6);
	assert(display.Advance(9, 10800, 0) && display.Next == 9);
}
