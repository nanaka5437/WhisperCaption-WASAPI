#pragma once

#include <algorithm>
#include <cstddef>
#include <vector>

// Bounded mono PCM queue. All counts are 48 kHz frames until decimation.
class AudioBuffer {
	std::vector<short> m_Data;
	size_t m_Head = 0, m_Count = 0;
	long long m_Dropped = 0;
	bool m_Discontinuous = false;

public:
	explicit AudioBuffer(size_t capacity) : m_Data(capacity) {}
	size_t Size() const { return m_Count; }
	long long Dropped() const { return m_Dropped; }
	bool Discontinuous() const { return m_Discontinuous; }

	void MarkDiscontinuity()
	{
		// Read() feeds one continuous recognition window. Account for queued
		// frames on the old side of the gap without splicing them into it.
		m_Dropped += static_cast<long long>(m_Count);
		m_Head = m_Count = 0;
		m_Discontinuous = true;
	}

	void Clear()
	{
		m_Head = m_Count = 0;
		m_Dropped = 0;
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
		}
		const size_t tail = (m_Head + m_Count) % capacity;
		const size_t first = (std::min)(count, capacity - tail);
		std::copy_n(samples, first, m_Data.begin() + tail);
		if (count > first)
			std::copy_n(samples + first, count - first, m_Data.begin());
		m_Count += count;
	}

	void Read(std::vector<short> &input)
	{
		if (m_Data.size() < 3) {
			input.clear();
			return;
		}
		const size_t ready = m_Count - m_Count % 3;
		input.resize(ready);
		if (!ready)
			return;
		const size_t capacity = m_Data.size();
		const size_t first = (std::min)(ready, capacity - m_Head);
		std::copy_n(m_Data.begin() + m_Head, first, input.begin());
		if (ready > first)
			std::copy_n(m_Data.begin(), ready - first, input.begin() + first);
		m_Head = (m_Head + ready) % capacity;
		m_Count -= ready;
		m_Dropped = 0;
		m_Discontinuous = false;
	}
};
