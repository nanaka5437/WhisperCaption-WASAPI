#pragma once

#include <algorithm>
#include <cstddef>
#include <vector>

// Bounded mono PCM queue. All counts are 48 kHz frames until decimation.
class AudioBuffer {
	static constexpr size_t NoGap = static_cast<size_t>(-1);
	std::vector<short> m_Data;
	size_t m_Head = 0, m_Count = 0;
	size_t m_Gap = NoGap;      // Frames queued before a gap not yet read
	long long m_Dropped = 0;
	long long m_GapDropped = 0; // Dropped after that gap, reported once it is read
	bool m_Discontinuous = false;

	// Frames dropped from the front also come off the frames before a gap.
	void DropFront(size_t frames)
	{
		if (m_Gap != NoGap)
			m_Gap -= (std::min)(m_Gap, frames);
	}

public:
	explicit AudioBuffer(size_t capacity) : m_Data(capacity) {}
	size_t Size() const { return m_Count; }
	long long Dropped() const { return m_Dropped; }
	// The audio from the next Read() does not continue the audio read before.
	bool Discontinuous() const { return m_Discontinuous; }
	bool GapPending() const { return m_Gap != NoGap; }

	// The frames pushed from now on do not continue the queued ones. Read()
	// stops at the gap, so the reader can finish recognizing the audio before it.
	void MarkDiscontinuity()
	{
		if (m_Gap == NoGap) {
			m_Gap = m_Count;
			return;
		}
		// A second gap before the first was read: drop the frames between them.
		m_GapDropped += static_cast<long long>(m_Count - m_Gap);
		m_Count = m_Gap;
	}

	void Clear()
	{
		m_Head = m_Count = 0;
		m_Gap = NoGap;
		m_Dropped = m_GapDropped = 0;
		m_Discontinuous = false;
	}

	void Push(short sample)
	{
		if (m_Data.empty()) {
			++m_Dropped;
			return;
		}
		m_Data[(m_Head + m_Count) % m_Data.size()] = sample;
		if (m_Count == m_Data.size()) {
			m_Head = (m_Head + 1) % m_Data.size();
			++m_Dropped;
			DropFront(1);
		} else {
			++m_Count;
		}
	}

	void Push(const short *samples, size_t count)
	{
		if (!samples || count == 0)
			return;
		if (m_Data.empty()) {
			m_Dropped += static_cast<long long>(count);
			return;
		}
		const size_t capacity = m_Data.size();
		if (count >= capacity) {
			const size_t skip = count - capacity;
			m_Dropped += static_cast<long long>(m_Count + skip);
			DropFront(m_Count);
			std::copy_n(samples + skip, capacity, m_Data.begin());
			m_Head = 0;
			m_Count = capacity;
			return;
		}
		const size_t overflow = (m_Count + count > capacity) ? (m_Count + count - capacity) : 0;
		if (overflow) {
			m_Head = (m_Head + overflow) % capacity;
			m_Count -= overflow;
			m_Dropped += static_cast<long long>(overflow);
			DropFront(overflow);
		}
		const size_t tail = (m_Head + m_Count) % capacity;
		const size_t first = (std::min)(count, capacity - tail);
		std::copy_n(samples, first, m_Data.begin() + tail);
		if (count > first)
			std::copy_n(samples + first, count - first, m_Data.begin());
		m_Count += count;
	}

	// Reads whole groups of three frames, up to a pending gap. Returns true when
	// it reached the gap: the next Read() starts after it, as Discontinuous() says.
	bool Read(std::vector<short> &input)
	{
		if (m_Data.size() < 3) {
			input.clear();
			return false;
		}
		const bool gap = m_Gap != NoGap;
		const size_t available = gap ? m_Gap : m_Count;
		const size_t ready = available - available % 3;
		input.resize(ready);
		const size_t capacity = m_Data.size();
		const size_t first = (std::min)(ready, capacity - m_Head);
		std::copy_n(m_Data.begin() + m_Head, first, input.begin());
		if (ready > first)
			std::copy_n(m_Data.begin(), ready - first, input.begin() + first);
		m_Head = (m_Head + ready) % capacity;
		m_Count -= ready;
		m_Dropped = 0;
		m_Discontinuous = false;
		if (!gap)
			return false;
		// The frames left before the gap cannot make a whole 16 kHz sample.
		const size_t rest = available - ready;
		m_Head = (m_Head + rest) % capacity;
		m_Count -= rest;
		m_Dropped = static_cast<long long>(rest) + m_GapDropped;
		m_GapDropped = 0;
		m_Gap = NoGap;
		m_Discontinuous = true;
		return true;
	}
};
