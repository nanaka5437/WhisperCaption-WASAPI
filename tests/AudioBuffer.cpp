#undef NDEBUG // The checks below are the test: keep them in Release builds.
#include "../src/AudioBuffer.h"
#include <cassert>

int main()
{
	const short samples[] = {1, 2, 3, 4, 5, 6, 7, 8, 9};
	std::vector<short> input;

	// Read() stops at the gap, so the audio before it can still be recognized.
	// Overflow takes frames off the front, including the frames before the gap.
	AudioBuffer buffer(6);
	buffer.Push(samples, 7); // 2..7, one dropped
	buffer.MarkDiscontinuity();
	assert(buffer.GapPending() && buffer.Size() == 6);
	buffer.Push(samples, 2); // 4..7 | 1 2, two more dropped
	assert(buffer.Read(input));
	assert((input == std::vector<short>{4, 5, 6}));
	// 7 cannot make a whole 16 kHz sample and is dropped at the gap.
	assert(buffer.Discontinuous() && buffer.Dropped() == 1 && !buffer.GapPending());
	assert(buffer.Size() == 2);
	buffer.Push(samples + 2, 1);
	assert(!buffer.Read(input));
	assert((input == std::vector<short>{1, 2, 3}));
	assert(!buffer.Discontinuous() && buffer.Dropped() == 0);

	// A second gap before the first is read drops the frames between them.
	AudioBuffer twice(12);
	twice.Push(samples, 3);
	twice.MarkDiscontinuity();
	twice.Push(samples + 3, 2);
	twice.MarkDiscontinuity();
	twice.Push(samples + 5, 3);
	assert(twice.Read(input));
	assert((input == std::vector<short>{1, 2, 3}) && twice.Dropped() == 2);
	assert(!twice.Read(input));
	assert((input == std::vector<short>{6, 7, 8}) && !twice.Discontinuous());

	// A gap with nothing queued before it still ends the window.
	AudioBuffer empty(6);
	empty.MarkDiscontinuity();
	empty.Push(samples, 3);
	assert(empty.Read(input) && input.empty() && empty.Discontinuous());
	assert(!empty.Read(input) && input.size() == 3);

	// A packet larger than the buffer replaces every frame from before the gap.
	AudioBuffer replaced(6);
	replaced.Push(samples, 2);
	replaced.MarkDiscontinuity();
	replaced.Push(samples, 9);
	assert(replaced.Dropped() == 5 && replaced.Size() == 6);
	assert(replaced.Read(input) && input.empty());
	assert(!replaced.Read(input) && (input == std::vector<short>{4, 5, 6, 7, 8, 9}));

	// Clear() forgets a pending gap.
	AudioBuffer cleared(6);
	cleared.Push(samples, 3);
	cleared.MarkDiscontinuity();
	cleared.Clear();
	cleared.Push(samples, 3);
	assert(!cleared.GapPending() && !cleared.Read(input) && input.size() == 3);
}
