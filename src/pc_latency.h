#pragma once

#include <cstdint>

// Timestamp the mouse reports that first reach a picture. The late warp can
// pick a different report for every generated picture, and can even go back
// to an older report. Never charge a report twice for that.
namespace pc_latency
{
struct Reading
{
	uint32_t us = 0;
	bool flip = false;
};

struct Window
{
	uint64_t consumed = 0, sum = 0, last = 0;
	unsigned reports = 0, pictures = 0;

	template <class Motion>
	void add(uint64_t report, uint64_t end, Motion motion)
	{
		if (report <= consumed)
			return;
		const uint64_t before = consumed;
		consumed = report;
		if (report - before > 1024)
			return;
		const unsigned prior = reports;
		for (uint64_t i = before + 1; i <= report; ++i)
		{
			const uint64_t arrival = motion(i);
			if (arrival && end > arrival && end - arrival < 500000)
			{
				sum += end - arrival;
				++reports;
			}
		}
		if (prior != reports)
		{
			last = end;
			++pictures;
		}
	}

	uint32_t take(uint64_t now)
	{
		const uint32_t us = pictures >= 2 && now - last < 500000 ? static_cast<uint32_t>(sum / reports) : 0;
		reports = pictures = 0;
		sum = 0;
		return us;
	}
};

struct Tracker
{
	struct Pending
	{
		uint64_t submitted = 0, signal = 0, game_report = 0;
		uint32_t id = 0;
		bool gpu_done = false;
	};
	Pending pending[32] = {};
	unsigned next = 0;
	uint64_t game_report = 0, submitted = 0, since = 0;
	Window flips, gpu;

	void reset(uint64_t newest, uint64_t now)
	{
		*this = {};
		flips.consumed = gpu.consumed = newest;
		since = now;
	}

	// Without a warp the real frame is the final picture of the previous
	// token. A successful warp overrides it with the report used by the GPU.
	void present(bool first, uint64_t current, uint64_t signal, uint32_t id, uint64_t now)
	{
		if (submitted && signal)
			pending[next++ % 32] = {submitted, signal, first ? game_report : 0, id};
		if (first)
			game_report = current;
		submitted = now;
	}

	template <class Report, class Completed, class Motion>
	void observe(uint32_t id, uint64_t flip, uint64_t now, Report report, Completed completed, Motion motion)
	{
		// Process completions in submission order, including across ring wrap.
		for (unsigned i = 0; i < 32; ++i)
		{
			auto &p = pending[(next + i) % 32];
			if (!p.signal || now - p.submitted >= 500000)
				continue;
			const bool match = id && p.id == id && flip >= p.submitted && flip <= now;
			const uint64_t done = p.gpu_done ? 0 : completed(p.signal);
			const bool ready = done >= p.submitted && done <= now;
			if (!match && !ready)
				continue;
			const uint64_t used = report(p.signal);
			const uint64_t through = used ? used : p.game_report;
			if (match)
			{
				flips.add(through, flip, motion);
				p.id = 0;
			}
			if (ready)
			{
				gpu.add(through, done, motion);
				p.gpu_done = true;
			}
		}
	}

	Reading sample(uint64_t now)
	{
		since = now;
		const uint32_t display = flips.take(now), completion = gpu.take(now);
		return {display ? display : completion, display != 0};
	}
};
}
