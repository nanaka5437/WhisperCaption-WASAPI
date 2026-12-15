#pragma once

#include <cstddef>
#include <vector>

// Bounded mono PCM queue. All counts are 48 kHz frames until decimation.
class AudioBuffer {
	std::vector<short> m_Data;
	size_t m_Head = 0, m_Count = 0;
	long long m_Dropped = 0;

public:
	explicit AudioBuffer(size_t capacity) : m_Data(capacity) {}
	size_t Size() const { return m_Count; }
	long long Dropped() const { return m_Dropped; }

	void Clear()
	{
		m_Head = m_Count = 0;
		m_Dropped = 0;
	}

	void Push(short sample)
	{
		m_Data[(m_Head + m_Count) % m_Data.size()] = sample;
		if (m_Count == m_Data.size()) {
			m_Head = (m_Head + 1) % m_Data.size();
			++m_Dropped;
		} else {
			++m_Count;
		}
	}

	void Read(std::vector<short> &input)
	{
		input.resize(m_Count - m_Count % 3);
		for (auto &sample : input) {
			sample = m_Data[m_Head];
			m_Head = (m_Head + 1) % m_Data.size();
		}
		m_Count -= input.size();
		m_Dropped = 0;
	}
};
