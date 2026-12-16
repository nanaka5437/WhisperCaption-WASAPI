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
}
