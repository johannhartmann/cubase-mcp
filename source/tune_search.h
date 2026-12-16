// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// A bounded search for one gain-like control (issue #60): which value to try next so that a measurement (loudness in
// LUFS, a band level in dB) reaches a target within a tolerance, and when to stop. No Cubase, no audio: the caller
// writes the value, renders, measures and hands each result back. Every trial costs a render, so the search
// extrapolates from what it has (a first slope guess: 1 LU per dB for a fader), brackets the target as soon as it
// can and interpolates inside the bracket, and stops on convergence, an exhausted budget, a target outside what the
// control can reach (the range limit was tried, or the measurement stopped following: saturation), or a response
// that is not monotone (another process, a limiter or a random plug-in).
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace CubaseMcp::Tune {

struct Trial
{
	double value = 0;    // the control as read back after the write
	double measured = 0; // the measurement at that value (finite: silence ends the search before)
};

struct Spec
{
	double target = 0;       // the measurement to reach
	double tolerance = 0.5;  // |measured - target| that counts as reached
	double lo = 0, hi = 1;   // the permitted range of the control
	int maxTrials = 4;       // renders after the baseline
	double slopeGuess = 0;   // expected d measured / d value before two trials exist (0: unknown, probe instead)
	double probeStep = 0.1;  // the first step when the slope is unknown
	double noise = 0;        // render-to-render spread of the measurement (0: not known)
};

enum class Stop { None, Converged, Budget, Unreachable, NonMonotone };

struct Next
{
	Stop stop = Stop::None;
	double value = 0;   // the value to try next (stop == None)
	std::string why;    // for a stop: in words
};

inline const char* stopName (Stop s)
{
	switch (s)
	{
		case Stop::Converged: return "converged";
		case Stop::Budget: return "budget";
		case Stop::Unreachable: return "unreachable";
		case Stop::NonMonotone: return "non_monotone";
		default: return "running";
	}
}

/** the trial closest to the target */
inline const Trial& best (const std::vector<Trial>& t, double target)
{
	size_t b = 0;
	for (size_t i = 1; i < t.size (); ++i)
		if (std::fabs (t[i].measured - target) < std::fabs (t[b].measured - target))
			b = i;
	return t[b];
}

inline std::string fmt1 (double v)
{
	char b[32];
	snprintf (b, sizeof b, "%.1f", v);
	return b;
}

/** What to do after these trials (trials[0] is the baseline: the value before the search, measured). */
inline Next next (const Spec& s, const std::vector<Trial>& trials)
{
	Next n;
	if (trials.empty ())
	{
		n.stop = Stop::Budget;
		n.why = "no baseline";
		return n;
	}
	const double tol = std::max (s.tolerance, 0.0);
	const Trial& b = best (trials, s.target);
	if (std::fabs (b.measured - s.target) <= tol)
	{
		n.stop = Stop::Converged;
		n.why = "reached " + fmt1 (b.measured) + " (target " + fmt1 (s.target) + " ± " + fmt1 (tol) + ")";
		return n;
	}
	// monotone: sorted by value, the measurement moves one way only (beyond the render spread)
	std::vector<Trial> byValue = trials;
	std::sort (byValue.begin (), byValue.end (), [] (const Trial& x, const Trial& y) { return x.value < y.value; });
	const double slack = std::max (s.noise, tol * 0.25);
	if (byValue.size () >= 3)
	{
		int dir = 0;
		bool broken = false;
		for (size_t i = 1; i < byValue.size (); ++i)
		{
			double d = byValue[i].measured - byValue[i - 1].measured;
			if (byValue[i].value - byValue[i - 1].value <= 1e-12 || std::fabs (d) <= slack)
				continue;
			int sgn = d > 0 ? 1 : -1;
			if (dir && sgn != dir)
				broken = true;
			dir = dir ? dir : sgn;
		}
		if (broken)
		{
			n.stop = Stop::NonMonotone;
			n.why = "the measurement does not follow the control in one direction (another change, a limiter or a plug-in with random "
			        "output): stopped rather than guess";
			return n;
		}
	}
	if ((int)trials.size () - 1 >= s.maxTrials)
	{
		n.stop = Stop::Budget;
		n.why = "the render budget is used up; closest: " + fmt1 (b.measured) + " (target " + fmt1 (s.target) + ")";
		return n;
	}
	auto tried = [&] (double v) {
		for (auto& t : trials)
			if (std::fabs (t.value - v) <= 1e-6 * std::max (1.0, std::fabs (s.hi - s.lo)))
				return true;
		return false;
	};
	// a bracket: the closest trials below and above the target
	const Trial *below = nullptr, *above = nullptr;
	for (auto& t : trials)
	{
		if (t.measured < s.target && (!below || t.measured > below->measured))
			below = &t;
		if (t.measured > s.target && (!above || t.measured < above->measured))
			above = &t;
	}
	double v;
	if (below && above)
	{
		double span = above->measured - below->measured;
		double x = span > 0 ? (s.target - below->measured) / span : 0.5;
		v = below->value + (above->value - below->value) * x;
		double l = std::min (below->value, above->value), h = std::max (below->value, above->value);
		if (tried (v) || v <= l || v >= h)
			v = (l + h) / 2; // bisection when interpolation gets stuck
	}
	else
	{
		// all on one side: extrapolate with the slope between the two trials closest to the target, or the guess
		double slope = s.slopeGuess;
		if (trials.size () >= 2)
		{
			std::vector<Trial> near = trials;
			std::sort (near.begin (), near.end (), [&] (const Trial& x, const Trial& y) {
				return std::fabs (x.measured - s.target) < std::fabs (y.measured - s.target);
			});
			double dv = near[0].value - near[1].value;
			if (std::fabs (dv) > 1e-12)
			{
				double measuredSlope = (near[0].measured - near[1].measured) / dv;
				// the measurement no longer follows the control (a limiter holds the level): the target is out of reach
				if (std::fabs (near[0].measured - near[1].measured) <= slack && std::fabs (dv) > 1e-9)
				{
					n.stop = Stop::Unreachable;
					n.why = "the measurement stopped following the control (" + fmt1 (near[1].measured) + " -> " + fmt1 (near[0].measured) +
					        "): saturation, the target " + fmt1 (s.target) + " is out of reach";
					return n;
				}
				slope = measuredSlope;
			}
		}
		if (slope == 0)
			v = b.value + (b.value + s.probeStep <= s.hi ? s.probeStep : -s.probeStep);
		else
			v = b.value + (s.target - b.measured) / slope;
	}
	double clamped = std::clamp (v, s.lo, s.hi);
	if (clamped != v && tried (clamped))
	{
		n.stop = Stop::Unreachable;
		n.why = "the target " + fmt1 (s.target) + " lies beyond the permitted range (the limit " + fmt1 (clamped) + " gave " + fmt1 (b.measured) + ")";
		return n;
	}
	if (tried (clamped))
	{
		n.stop = Stop::Unreachable;
		n.why = "no new value left to try between the trials (closest " + fmt1 (b.measured) + ")";
		return n;
	}
	n.value = clamped;
	return n;
}

/** How the render spread of the measurement is known (issue #54 baselines), decided before the first render so the
 *  budget is honest. mode: "auto" (a stored baseline that matches, else one repeat render when the budget still
 *  leaves kMinTrials trials), "stored" (only a stored one, never an extra render), "measure" (always one repeat
 *  render, even with a stored one), "off". 'fixed': the renders already planned besides the trials (the baseline,
 *  the mix before and after). */
constexpr int kMinTrials = 3;
struct SpreadPlan
{
	bool useStored = false; // take the spread from the stored baseline
	int renders = 0;        // repeat renders of the baseline (0 or 1)
	std::string why;        // when neither: in words
	std::string error;      // the plan cannot be kept (mode "measure" without room): nothing may be changed
};
inline SpreadPlan planSpread (const std::string& mode, bool storedMatches, int budget, int fixed)
{
	SpreadPlan p;
	if (mode == "off")
	{
		p.why = "not measured (render_spread: off)";
		return p;
	}
	if (storedMatches && mode != "measure")
	{
		p.useStored = true;
		return p;
	}
	if (mode == "stored")
	{
		p.why = "no stored baseline of this passage matches the project now (render_spread: stored renders nothing extra)";
		return p;
	}
	if (mode == "measure")
	{
		if (budget < fixed + 2)
			p.error = "max_renders " + std::to_string (budget) + " leaves no trial after the baseline, its repeat for the render spread" +
			          (fixed > 1 ? " and the mix before and after" : "") + " (" + std::to_string (fixed + 1) + " renders). Nothing was changed.";
		else
			p.renders = 1;
		return p;
	}
	// auto
	if (budget - fixed - 1 >= kMinTrials)
		p.renders = 1;
	else
		p.why = "not measured: no stored baseline matches, and a repeat render would leave fewer than " + std::to_string (kMinTrials) +
		        " trials of max_renders " + std::to_string (budget) + " (measure_render_variation on this passage first, or raise max_renders to " +
		        std::to_string (fixed + 1 + kMinTrials) + ")";
	return p;
}

/** What the spread means for this tolerance: "" when the tolerance is well above it. 'below' is set when the
 *  tolerance is smaller than the spread: a single render inside the tolerance cannot verify the target then. */
inline std::string spreadNote (double spread, double tolerance, bool* below = nullptr)
{
	auto fmt2 = [] (double v) {
		char b[32];
		snprintf (b, sizeof b, "%.2f", v);
		return std::string (b);
	};
	if (below)
		*below = spread > tolerance;
	if (spread > tolerance)
		return "the tolerance (" + fmt2 (tolerance) + ") is smaller than the normal render variation (" + fmt2 (spread) +
		       "): unchanged renders already differ by more, so a render inside the tolerance can be chance and the target is not "
		       "verified to that precision. Use a tolerance of at least the spread, or a steadier passage.";
	if (spread > tolerance / 2)
		return "unchanged renders differ by more than half the tolerance: the output varies (random modulation, a sampler's round "
		       "robin); a measured change this small is weak evidence";
	return "";
}

} // namespace CubaseMcp::Tune
