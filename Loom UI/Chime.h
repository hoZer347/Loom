#pragma once

#include <chrono>
#include <functional>
#include <optional>
#include <string>


namespace Loom
{
	/**
	* Loom::Chime
	* - A short sound for something that waits on the user, played at most once a gap however often it is rung
	* - Plays through a function it is given, so a test or a silent host can ring it without a sound
	*/
	class Chime final
	{
	public:
		using Clock = std::chrono::steady_clock;
		using Play = std::function<void()>;

		static constexpr Clock::duration default_gap = std::chrono::seconds(1);

		explicit Chime(
			Play play = { },
			Clock::duration gap = default_gap);

		// Plays unless it played within the gap. Returns whether it played.
		bool Ring(Clock::time_point now = Clock::now());

	private:
		Play m_play;
		Clock::duration m_gap;
		std::optional<Clock::time_point> m_last{ };
	};

	// The wave with its 16-bit PCM samples scaled by volume, from 0 for silence to 1 for as recorded.
	// Any other format comes back as it was.
	std::string ScaleWave(
		std::string wave,
		float volume);

	// Starts the running module's WAVE resource scaled by volume, within the system sounds' volume, and returns at once.
	// False when it cannot.
	bool PlayWaveResource(
		int id,
		float volume = 1.0f);
};
