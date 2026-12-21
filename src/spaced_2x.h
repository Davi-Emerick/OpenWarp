#pragma once
#include <cstdint>

// Only used after the player selects Spaced. The marker is a game
// frame number, not an ID for each individual picture in a 2x pair.
namespace spaced_2x
{
constexpr int unknown = -2;
struct Picture
{
	bool active = false;
	uint32_t marker = 0;
	// Relative to marker: -1 previous real, 0 midpoint, 1 real, 2 next midpoint.
	int step = unknown, fallback = unknown;
};

struct Phase
{
	int step = unknown;
	unsigned pairs = 0;

	void advance(bool new_frame, unsigned previous_count, unsigned confirm)
	{
		if (step != unknown)
		{
			step += new_frame ? -1 : 1;
			if (step < -1 || step > 2) step = unknown;
		}
		if (!new_frame) return;
		pairs = previous_count == 2 ? (pairs < 6 ? pairs + 1 : 6) : 0;
		if (pairs >= 2 && (step == unknown || pairs >= confirm)) step = 0;
	}
};

struct Tracker
{
	Phase short_run, continuous;
	uint64_t last_us = 0, gap = 0;
	uint32_t marker = 0;
	unsigned seen = 0;

	Picture observe(uint32_t index, uint64_t us)
	{
		const uint32_t advance = index - marker;
		const uint64_t dt = us - last_us;
		if (!seen || us <= last_us || dt > 60000 || advance > 1)
		{
			*this = {};
			seen = 1;
			marker = index;
			last_us = us;
			return {true, index};
		}

		// A time discontinuity resets the camera phase, never the user's mode.
		const bool even = gap && dt >= gap * 2 / 3 && dt <= gap * 3 / 2;

		// A 1,2,2,3 marker sequence still represents four pairs. While
		// delivery is even, keep stepping until six full pairs disagree.
		// Reacquire sooner on a timing break or an impossible camera step.
		short_run.advance(advance != 0, seen, 2);
		continuous.advance(advance != 0, seen, 6);
		if (!even || continuous.step == unknown) continuous = short_run;

		seen = advance ? 1 : (seen < 4 ? seen + 1 : 4);
		gap = even ? (gap * 7 + dt) / 8 : (dt >= 3000 && dt <= 30000 ? dt : 0);
		marker = index;
		last_us = us;
		return {true, index, continuous.step, short_run.step};
	}
};
}
