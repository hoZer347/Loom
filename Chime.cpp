#include "Chime.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <utility>

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <mmsystem.h>


namespace Loom
{
	namespace
	{
		constexpr size_t riff_header = 12;
		constexpr size_t chunk_header = 8;
		constexpr size_t format_tag_at = 0;
		constexpr size_t bits_at = 14;
		constexpr size_t format_size = 16;
		constexpr uint16_t pcm_format = 1;
		constexpr uint16_t sample_bits = 16;
		constexpr const char* riff_tag = "RIFF";
		constexpr const char* wave_tag = "WAVE";
		constexpr const char* format_chunk = "fmt ";
		constexpr const char* data_chunk = "data";
		constexpr size_t tag_size = 4;

		template<typename Value>
		Value Read(
			const std::string& wave,
			const size_t at)
		{
			Value value{ };
			std::memcpy(&value, wave.data() + at, sizeof(Value));

			return value;
		};

		bool Tagged(
			const std::string& wave,
			const size_t at,
			const char* tag)
		{
			return wave.compare(at, tag_size, tag) == 0;
		};

		// The wave last started, kept whole while PlaySoundW reads it from memory.
		std::string& Playing()
		{
			static std::string playing;

			return playing;
		};
	};

	Chime::Chime(
		Play play,
		Clock::duration gap) :
		m_play(std::move(play)),
		m_gap(gap)
	{
	};

	bool Chime::Ring(Clock::time_point now)
	{
		if (m_last && now - *m_last < m_gap)
			return false;

		m_last = now;

		if (m_play)
			m_play();

		return true;
	};

	std::string ScaleWave(
		std::string wave,
		const float volume)
	{
		if (wave.size() < riff_header
			|| !Tagged(wave, 0, riff_tag)
			|| !Tagged(wave, tag_size + sizeof(uint32_t), wave_tag))
			return wave;

		const float gain = std::clamp(volume, 0.0f, 1.0f);
		bool pcm16 = false;

		for (size_t at = riff_header; at + chunk_header <= wave.size();)
		{
			const size_t size = Read<uint32_t>(wave, at + tag_size);
			const size_t body = at + chunk_header;
			const size_t end = std::min(body + size, wave.size());

			if (Tagged(wave, at, format_chunk)
				&& end - body >= format_size)
				pcm16 = Read<uint16_t>(wave, body + format_tag_at) == pcm_format
					&& Read<uint16_t>(wave, body + bits_at) == sample_bits;

			if (Tagged(wave, at, data_chunk))
			{
				if (!pcm16)
					return wave;

				for (size_t sample = body; sample + sizeof(int16_t) <= end; sample += sizeof(int16_t))
				{
					const int16_t scaled = (int16_t)std::lround(Read<int16_t>(wave, sample) * gain);
					std::memcpy(wave.data() + sample, &scaled, sizeof(int16_t));
				}

				return wave;
			}

			at = body + size + (size & 1);
		}

		return wave;
	};

	bool PlayWaveResource(
		const int id,
		const float volume)
	{
		constexpr DWORD flags = SND_MEMORY | SND_ASYNC | SND_NODEFAULT | SND_SYSTEM;
		constexpr const wchar_t* wave_type = L"WAVE";

		const HMODULE module = GetModuleHandleW(nullptr);
		const HRSRC found = FindResourceW(module, MAKEINTRESOURCEW(id), wave_type);
		const HGLOBAL loaded = found != nullptr ? LoadResource(module, found) : nullptr;
		const char* bytes = loaded != nullptr ? (const char*)LockResource(loaded) : nullptr;

		if (bytes == nullptr)
			return false;

		PlaySoundW(nullptr, nullptr, 0);
		Playing() = ScaleWave(std::string(bytes, SizeofResource(module, found)), volume);

		return PlaySoundW((LPCWSTR)Playing().data(), nullptr, flags) != FALSE;
	};
};
