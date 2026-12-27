// SPDX-License-Identifier: Apache-2.0
#include "time_map.h"
#include <cmath>
#include <cstdio>
#include <limits>
#include <stdexcept>
using json = nlohmann::json;
using CubaseMcp::ProjectApi::TimeMap;
static int failures = 0;
static void check (const char* name, bool pass) { printf ("%s %s\n", pass ? "ok" : "FAIL", name); failures += !pass; }
static json response (json events) { return {{"response", {{"track", json::array ({{{"events", events}}})}}}}; }
static bool refuses (const json& tempo, const json& signature)
{
	try { TimeMap::fromCubase (tempo, signature); return false; }
	catch (const std::exception&) { return true; }
}
int main ()
{
	auto tempo = response (json::array ({{{"start_time", 0}, {"tempo", 90}}}));
	auto signature = response (json::array ({{{"start_time", 0}, {"numerator", 7}, {"denominator", 8}}}));
	auto map = TimeMap::fromCubase (tempo, signature);
	auto range = map.selectionRange (0., 7. / 3.);
	check ("selection: seconds and bars in 7/8 at 90 BPM",
	       range.at ("start") == "1.1.1.0" && range.at ("end") == "2.1.1.0" &&
	       range.at ("start_s") == 0. && range.at ("end_s") == 7. / 3.);
	check ("selection: collapsed native range is empty", map.selectionRange (4., 4.).is_null ());
	check ("selection: preserve sub-tick precision", map.selectionRange (1., 1.00001).at ("end_s") == 1.00001);
	for (double end : {0., std::numeric_limits<double>::quiet_NaN (), std::numeric_limits<double>::infinity (), 1e7})
	{
		bool invalid = false;
		try { map.selectionRange (1., end); }
		catch (const std::runtime_error&) { invalid = true; }
		check ("selection: malformed endpoints are not an empty range", invalid);
	}
	check ("actual 90 BPM and 7/8 retained", std::fabs (map.parsePosition (2) - 7.0 / 3) < 1e-8);
	for (auto bad : {"5x", "1.1.1.0.3", "1.2x", "5xs", "1 2", "1e999s"})
	{
		bool rejected = false;
		try { map.parsePosition (bad); } catch (const std::exception&) { rejected = true; }
		check (bad, rejected);
	}
	check ("bar conversion roundtrip", map.format (map.parsePosition ("3.4.1.0")) == "3.4.1.0");
	check ("missing tempo is an error", refuses (json::object (), signature));
	check ("missing signature is an error", refuses (tempo, json::object ()));
	check ("empty valid response is not a fabricated tempo", refuses (response (json::array ()), signature));
	check ("empty valid response is not fabricated 4/4", refuses (tempo, response (json::array ())));
	check ("transport error is not timing data", refuses ({{"error", "host unavailable"}}, signature));
	check ("missing BPM is rejected", refuses (response (json::array ({{{"start_time", 0}}})), signature));
	check ("malformed BPM is rejected", refuses (response (json::array ({{{"start_time", 0}, {"tempo", "90oops"}}})), signature));
	check ("zero BPM is rejected", refuses (response (json::array ({{{"start_time", 0}, {"tempo", 0}}})), signature));
	check ("missing signature value is rejected", refuses (tempo, response (json::array ({{{"start_time", 0}, {"numerator", 7}}}))));
	check ("unknown initial tempo is rejected", refuses (response (json::array ({{{"start_time", 5}, {"tempo", 90}}})), signature));
	check ("unknown initial signature is rejected", refuses (tempo, response (json::array ({{{"start_time", 5}, {"numerator", 7}, {"denominator", 8}}}))));
	auto ramp = response (json::array ({{{"start_time", 0}, {"tempo", 90}}, {{"start_time", 4}, {"tempo", 150}, {"ramp", true}}}));
	auto rampMap = TimeMap::fromCubase (ramp, signature);
	check ("tempo ramp roundtrip", std::fabs (rampMap.beatsToSeconds (rampMap.secondsToBeats (2)) - 2) < 1e-8);
	return failures ? 1 : 0;
}
