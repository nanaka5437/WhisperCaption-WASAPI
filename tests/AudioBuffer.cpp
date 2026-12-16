#include "../src/AudioBuffer.h"
#include <cassert>

int main()
{
	AudioBuffer buffer(6);
	const short samples[] = {1, 2, 3, 4, 5, 6, 7};
	buffer.Push(samples, 7);
	buffer.MarkDiscontinuity();
	buffer.Push(samples, 2);
	buffer.MarkDiscontinuity();
	buffer.MarkDiscontinuity();
	assert(buffer.Size() == 0 && buffer.Dropped() == 9);
	std::vector<short> input;
	buffer.Read(input);
	assert(input.empty() && buffer.Discontinuous());
	buffer.Push(samples + 3, 4);
	buffer.Read(input);
	assert((input == std::vector<short>{4, 5, 6}));
	assert(buffer.Size() == 1 && !buffer.Discontinuous() && buffer.Dropped() == 0);
}
