// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// Automation curves without Cubase (issues #57, #58): the value of a curve at a time, splicing a new shape into an
// existing curve so that everything outside the edited interval stays exactly as it was (guard points at the edges),
// and production gestures (delay throw, reverb swell, filter rise or fall, dip) as points on top of the curve that
// is already there. Times are in any monotone unit (the caller uses seconds or beats); values are normalized 0..1,
// as Cubase stores automation. Cubase plays a curve linearly between two points, holds the first value before the
// first point and the last value after the last; a mute lane (step) holds each value until the next point.
#pragma once

#include <algorithm>
#include <cmath>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace CubaseMcp::Automation {

struct Point
{
	double t = 0, v = 0;
	bool guard = false; // added to keep the curve outside the edited interval as it was
};

/** The curve's value at t: linear between points (step: the previous point's value), the first value before the
 *  first point, the last after the last. Points must be sorted by t. Two points at the same time are a jump: at that
 *  time the later one counts. Nothing for an empty curve. */
inline std::optional<double> valueAt (const std::vector<Point>& pts, double t, bool step = false)
{
	if (pts.empty ())
		return std::nullopt;
	if (t < pts.front ().t)
		return pts.front ().v;
	size_t i = 0;
	while (i + 1 < pts.size () && pts[i + 1].t <= t)
		++i;
	if (i + 1 >= pts.size () || step)
		return pts[i].v;
	const Point &a = pts[i], &b = pts[i + 1];
	if (b.t - a.t <= 0)
		return b.v;
	return a.v + (b.v - a.v) * (t - a.t) / (b.t - a.t);
}

/** What writing a shape into [from, to] does to a lane. */
struct Splice
{
	std::vector<Point> remove; // existing points inside the interval
	std::vector<Point> add;    // the shape and the guard points (sorted)
	double from = 0, to = 0;   // the whole stretch that changes (guards included)
};

/** Replace the curve on [a, b] (b excluded when halfOpen) with 'shape', keeping the curve outside exactly as it was:
 *  where the old curve's value at an edge differs from the shape's, a guard point holds the old value right at the
 *  edge (or one 'deltaLeft' before / 'deltaRight' after it when the shape itself has a point there). Without existing
 *  points there is no old curve to keep and no guard is added. */
inline Splice splice (const std::vector<Point>& existing, std::vector<Point> shape, double a, double b, double deltaLeft, double deltaRight,
                      bool step = false, bool halfOpen = false)
{
	constexpr double eps = 1e-9, sameValue = 1e-6;
	if (!(b >= a))
		throw std::runtime_error ("the end of the interval is before its start");
	std::sort (shape.begin (), shape.end (), [] (const Point& x, const Point& y) { return x.t < y.t; });
	Splice s;
	s.from = a;
	s.to = b;
	std::vector<Point> kept;
	for (auto& p : existing)
	{
		bool inside = p.t >= a - eps && (halfOpen ? p.t < b - eps : p.t <= b + eps);
		(inside ? s.remove : kept).push_back (p);
	}
	s.add = shape;
	if (!existing.empty ())
	{
		auto keptNear = [&] (double t0, double t1) {
			for (auto& p : kept)
				if (p.t >= t0 - eps && p.t <= t1 + eps)
					return true;
			return false;
		};
		// without a shape (clearing a range) the old values are held at both edges, so the curve outside stays
		double vL = *valueAt (existing, a, step);
		{
			bool firstAtEdge = !shape.empty () && std::fabs (shape.front ().t - a) <= eps;
			if (!(firstAtEdge && std::fabs (shape.front ().v - vL) <= sameValue))
			{
				double at = firstAtEdge ? a - deltaLeft : a;
				if (!keptNear (at, a - eps))
					s.add.push_back ({at, *valueAt (existing, at, step), true}), s.from = std::min (s.from, at);
			}
		}
		// the old value at the right edge: just before b when b itself is not replaced (half-open, an old point there)
		double vR = *valueAt (existing, b, step);
		bool oldPointAtB = halfOpen && keptNear (b, b);
		if (!oldPointAtB)
		{
			bool lastAtEdge = !shape.empty () && std::fabs (shape.back ().t - b) <= eps;
			if (!(lastAtEdge && std::fabs (shape.back ().v - vR) <= sameValue))
			{
				double at = lastAtEdge ? b + deltaRight : b;
				if (!keptNear (b + eps, at))
					s.add.push_back ({at, *valueAt (existing, at, step), true}), s.to = std::max (s.to, at);
			}
		}
	}
	std::stable_sort (s.add.begin (), s.add.end (), [] (const Point& x, const Point& y) { return x.t < y.t; });
	return s;
}

/** The lane after the splice (for previews and the read-back check). */
inline std::vector<Point> applied (const std::vector<Point>& existing, const Splice& s)
{
	std::vector<Point> out;
	for (auto& p : existing)
	{
		bool removed = false;
		for (auto& r : s.remove)
			removed = removed || (std::fabs (r.t - p.t) <= 1e-9 && std::fabs (r.v - p.v) <= 1e-12);
		if (!removed)
			out.push_back (p);
	}
	for (auto& p : s.add)
		out.push_back (p);
	std::stable_sort (out.begin (), out.end (), [] (const Point& x, const Point& y) { return x.t < y.t; });
	return out;
}

//------------------------------------------------------------------------
// Gestures
//------------------------------------------------------------------------
/** A curve shape 0..1 over x in 0..1. */
inline double shaped (const std::string& curve, double x)
{
	x = std::clamp (x, 0.0, 1.0);
	if (curve == "exponential")
		return x * x;
	if (curve == "logarithmic")
		return std::sqrt (x);
	if (curve == "sine")
		return 0.5 - 0.5 * std::cos (M_PI * x);
	if (curve == "linear" || curve.empty ())
		return x;
	throw std::runtime_error ("curve must be linear, exponential, logarithmic or sine");
}

struct Gesture
{
	std::string kind;          // throw | swell | rise | fall | dip
	double from = 0, to = 0;   // beats: the selected word, event or range
	double attack = -1;        // beats; -1: the kind's default
	double release = -1;       // beats; -1: the kind's default
	double holdUntil = -1;     // rise/fall: hold the reached value until here (beats), then return; -1: return at 'to'
	std::string curve;         // ramp shape; "": the kind's default
	double resolution = 0.25;  // beats between ramp points
	// the level during the gesture: either absolute (normalized target) or relative (an offset in the target's
	// own unit, such as dB, through the converters below)
	std::optional<double> targetNorm;
	std::optional<double> offset;
};

/** Value-domain converters of a target (normalized <-> dB for a fader, identity for a plain parameter). */
struct Converter
{
	std::function<double (double)> toValue = [] (double n) { return n; };
	std::function<double (double)> toNorm = [] (double v) { return v; };
};

/** The envelope of a gesture: corner points (beats, 0..1) and which segments are ramps. */
struct Envelope
{
	struct Corner { double t, e; bool ramp; }; // ramp: shaped from the previous corner to this one
	std::vector<Corner> corners;
	double from = 0, to = 0;
	std::string curve;
};

inline Envelope envelope (const Gesture& g)
{
	if (!(g.to > g.from))
		throw std::runtime_error ("a gesture needs a range: 'to' after 'from'");
	Envelope e;
	const double len = g.to - g.from;
	auto dflt = [] (double v, double d) { return v >= 0 ? v : d; };
	if (g.kind == "throw")
	{ // the send opens at the word, stays open over it and closes right after: the echoes keep ringing
		double att = std::min (dflt (g.attack, 1.0 / 32), len / 2), rel = dflt (g.release, 1.0 / 16);
		e.curve = g.curve.empty () ? "linear" : g.curve;
		e.corners = {{g.from, 0, false}, {g.from + att, 1, true}, {g.to, 1, false}, {g.to + rel, 0, true}};
	}
	else if (g.kind == "swell")
	{ // rises over the range and drops back right after it
		double rel = dflt (g.release, 1.0 / 8);
		e.curve = g.curve.empty () ? "exponential" : g.curve;
		e.corners = {{g.from, 0, false}, {g.to, 1, true}, {g.to + rel, 0, true}};
	}
	else if (g.kind == "rise" || g.kind == "fall")
	{ // ramps to the target over the range, holds it, and returns to the existing curve
		double hold = std::max (g.holdUntil >= 0 ? g.holdUntil : g.to, g.to);
		double rel = dflt (g.release, 1.0 / 480);
		e.curve = g.curve.empty () ? (g.kind == "rise" ? "exponential" : "logarithmic") : g.curve;
		e.corners = {{g.from, 0, false}, {g.to, 1, true}};
		if (hold > g.to)
			e.corners.push_back ({hold, 1, false});
		e.corners.push_back ({hold + rel, 0, true});
	}
	else if (g.kind == "dip")
	{ // a level change for a passage: short ramps in and out so it does not click
		double att = std::min (dflt (g.attack, 1.0 / 8), len / 2), rel = std::min (dflt (g.release, 1.0 / 8), len / 2);
		e.curve = g.curve.empty () ? "sine" : g.curve;
		e.corners = {{g.from, 0, false}, {g.from + att, 1, true}, {g.to - rel, 1, false}, {g.to, 0, true}};
	}
	else
		throw std::runtime_error ("gesture must be throw, swell, rise, fall or dip");
	(void)shaped (e.curve, 0); // checks the name
	e.from = e.corners.front ().t;
	e.to = e.corners.back ().t;
	return e;
}

/** The envelope's value at t (0 outside). */
inline double envelopeAt (const Envelope& e, double t)
{
	if (t <= e.from || t >= e.to)
		return t == e.from ? e.corners.front ().e : t == e.to ? e.corners.back ().e : 0.0;
	for (size_t i = 1; i < e.corners.size (); ++i)
	{
		auto &a = e.corners[i - 1], &b = e.corners[i];
		if (t <= b.t)
		{
			if (b.t - a.t <= 0)
				return b.e;
			double x = (t - a.t) / (b.t - a.t);
			return a.e + (b.e - a.e) * (b.ramp ? shaped (e.curve, x) : x);
		}
	}
	return 0;
}

/** Points of a gesture on top of the curve already there ('under', normalized, t in beats; empty: the static value
 *  'baseNorm'). Sampled at every corner, every 'resolution' beats inside ramps and at every existing point inside
 *  the gesture, so a curve that already moves keeps moving under it. */
inline std::vector<Point> gesturePoints (const Gesture& g, const std::vector<Point>& under, double baseNorm, const Converter& c = {})
{
	if (g.targetNorm.has_value () == g.offset.has_value ())
		throw std::runtime_error ("give either the level during the gesture or an offset from the current curve");
	if (!(g.resolution > 0))
		throw std::runtime_error ("resolution must be > 0");
	Envelope e = envelope (g);
	std::vector<double> ts;
	for (size_t i = 0; i < e.corners.size (); ++i)
	{
		ts.push_back (e.corners[i].t);
		if (i > 0 && e.corners[i].ramp)
		{
			double a = e.corners[i - 1].t, b = e.corners[i].t;
			int n = (int)std::ceil ((b - a) / g.resolution - 1e-9);
			if (n > 4096)
				throw std::runtime_error ("a gesture ramp has at most 4096 steps: use a coarser resolution");
			for (int k = 1; k < n; ++k)
				ts.push_back (a + (b - a) * k / n);
		}
	}
	for (auto& p : under)
		if (p.t > e.from && p.t < e.to)
			ts.push_back (p.t);
	std::sort (ts.begin (), ts.end ());
	ts.erase (std::unique (ts.begin (), ts.end (), [] (double x, double y) { return std::fabs (x - y) < 1e-9; }), ts.end ());
	std::vector<Point> out;
	for (double t : ts)
	{
		double u = under.empty () ? baseNorm : *valueAt (under, t);
		double env = envelopeAt (e, t);
		double v;
		if (g.targetNorm)
			v = u + (*g.targetNorm - u) * env;
		else
		{
			double uv = c.toValue (u);
			if (!std::isfinite (uv) && env > 0)
				throw std::runtime_error ("the current level is -inf here, so an offset cannot be added: give the level during the gesture instead");
			v = env > 0 ? c.toNorm (uv + *g.offset * env) : u;
		}
		out.push_back ({t, std::clamp (v, 0.0, 1.0)});
	}
	return out;
}

} // namespace CubaseMcp::Automation
