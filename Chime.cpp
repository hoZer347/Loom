#include "Chime.h"

#include <utility>

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <mmsystem.h>


namespace Loom
{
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

	bool PlayWaveResource(int id)
	{
		constexpr DWORD flags = SND_RESOURCE | SND_ASYNC | SND_NODEFAULT | SND_SYSTEM;

		return PlaySoundW(MAKEINTRESOURCEW(id), GetModuleHandleW(nullptr), flags) != FALSE;
	};
};
