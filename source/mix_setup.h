// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// Mix setups (issue #61): a versioned, local recipe of selected channels (levels, pan, output, inserts in order with
// their exposed parameters, bypass, channel EQ, strip modules, sends) without audio or MIDI content, and the plan to
// reproduce it on other channels: per step what would change (from -> to), what is the same, and what is skipped or
// conflicts (a missing plug-in or destination, an occupied slot, side-chain routing that depends on other tracks).
// No Cubase here: channel snapshots come in as JSON in the shape the read tools return; the plan says which setter
// does each step. Parameter equality is not sonic equality: a plug-in's hidden state is not in its parameters.
#pragma once

#include "nlohmann/json.hpp"

#include <algorithm>
#include <cctype>
#include <stdexcept>
#include <cmath>
#include <set>
#include <string>
#include <vector>

namespace CubaseMcp::MixSetup {

using json = nlohmann::json;

constexpr int kVersion = 1;
constexpr const char* kFormat = "cubase-mcp/mix-setup";

/** What a recipe never holds, and what it cannot promise. */
inline json limits ()
{
	return json::array ({"no audio, MIDI or automation: only channel settings",
	                     "plug-ins by their VST3 class ID (and name) and their exposed parameters (with the plug-in's parameter ids); "
	                     "hidden state (loaded samples, impulse responses, analysis, a plug-in version) is not captured, so equal parameters are not "
	                     "proof of equal sound",
	                     "side-chain routing and send destinations depend on other tracks: listed, applied only where the "
	                     "destination exists by name",
	                     "instrument sounds are not part of a mix setup"});
}

inline std::string lower (std::string s)
{
	for (auto& c : s)
		c = (char)std::tolower ((unsigned char)c);
	return s;
}

inline double num (const json& v, double dflt = NAN)
{
	if (v.is_number ())
		return v.get<double> ();
	if (v.is_string () && lower (v.get<std::string> ()).find ("-inf") == 0)
		return -INFINITY;
	return dflt;
}

/** Plug-ins and send destinations that exist where the recipe goes. Empty plug-in list: not checked. */
struct Env
{
	std::set<std::string> plugins;      // lower-case plug-in names available (list_plugins)
	std::vector<std::string> returns;   // FX channel and group track names in the destination project
	std::vector<std::string> outputs;   // output buses and groups a channel can be routed to (empty: not checked)
};

struct Options
{
	std::set<std::string> include = {"mixer", "inserts", "eq", "strip", "sends"};
	bool replaceOccupied = false; // with discard: replace another plug-in or strip module in the same place
};

/** the destination track that a send destination of the recipe names here (by track name inside it), or "" */
inline std::string matchReturn (const std::string& dest, const Env& env)
{
	std::string best, l = lower (dest);
	for (auto& r : env.returns)
		if (!r.empty () && l.find (lower (r)) != std::string::npos && r.size () > best.size ())
			best = r;
	return best;
}

inline const json* bySlot (const json& list, const char* key, const json& v)
{
	if (list.is_array ())
		for (auto& e : list)
			if (e.is_object () && e.contains (key) && e[key] == v)
				return &e;
	return nullptr;
}

/** parameters of 'want' that differ from 'have' (same plug-in), as [{index, normalized}] for set_plugin_params, and
 *  the diff for the plan; matched by the plug-in's parameter id where both have one, else by index and name */
inline json paramChanges (const json& want, const json& have, json& diff, size_t& unmatched)
{
	json changes = json::array ();
	unmatched = 0;
	for (auto& p : want)
	{
		const json* h = nullptr;
		if (have.is_array ())
			for (auto& q : have)
			{
				bool idMatch = p.contains ("param_id") && q.contains ("param_id") ? p["param_id"] == q["param_id"]
				                                                                   : q.value ("index", -1) == p.value ("index", -2) &&
				                                                                         lower (q.value ("name", std::string ())) == lower (p.value ("name", std::string ()));
				if (idMatch)
				{
					h = &q;
					break;
				}
			}
		if (have.is_array () && !h)
		{
			++unmatched;
			continue;
		}
		double w = num (p.value ("normalized", json ())), got = h ? num (h->value ("normalized", json ())) : NAN;
		if (!std::isfinite (w))
			continue;
		if (h && std::fabs (w - got) <= 1e-4)
			continue;
		changes.push_back ({{"index", h ? (*h)["index"] : p["index"]}, {"normalized", w}});
		if (diff.size () < 24)
			diff.push_back ({{"param", p.value ("name", std::string ())}, {"from", h ? h->value ("value", json ()) : json (nullptr)}, {"to", p.value ("value", json ())}});
	}
	return changes;
}

/** The plan for one channel: the recipe's channel 'src' onto the destination channel as it is now ('dst', the same
 *  shape as a captured channel). Steps: {area, slot?, status (apply | same | skip | conflict), what, why?, diff?,
 *  tool?, arguments?}. 'track' is the destination track reference the arguments use. */
inline json planChannel (const json& src, const json& dst, const json& track, const Options& o, const Env& env)
{
	json steps = json::array ();
	// copies that live as long as the pointers into them
	const json dstInserts = dst.value ("inserts", json::array ()), dstStrip = dst.value ("strip", json::array ()),
	           dstSends = dst.value ("sends", json::array ()), dstBands = dst.value ("eq", json::object ()).value ("bands", json::array ());
	auto add = [&] (json s) { steps.push_back (std::move (s)); };
	auto inc = [&] (const char* a) { return o.include.count (a) > 0; };
	// --- mixer: level, pan, output (mute and solo are a listening state, not a setup) --------------------------
	if (inc ("mixer") && src.contains ("mixer"))
	{
		const json &m = src["mixer"], &d = dst.value ("mixer", json::object ());
		json args = {{"track", track}}, diff = json::array ();
		double wv = num (m.value ("volume_db", json ())), hv = num (d.value ("volume_db", json ()));
		if ((std::isfinite (wv) || std::isfinite (hv)) && !(std::isfinite (wv) && std::isfinite (hv) && std::fabs (wv - hv) <= 0.05) && !(std::isinf (wv) && std::isinf (hv)))
			args["volume_db"] = m["volume_db"], diff.push_back ({{"volume_db", {d.value ("volume_db", json ()), m["volume_db"]}}});
		if (m.contains ("pan") && m["pan"].is_number () && std::fabs (num (m["pan"]) - num (d.value ("pan", json ()), 1e9)) > 0.5)
			args["pan"] = m["pan"], diff.push_back ({{"pan", {d.value ("pan", json ()), m["pan"]}}});
		if (m.contains ("output") && m["output"] != d.value ("output", json ()))
		{
			std::string out = m["output"].is_string () ? m["output"].get<std::string> () : "";
			// a captured output may read "<kind> - <name>"; the choices are names
			std::string name = out.find (" - ") == std::string::npos ? out : out.substr (out.find (" - ") + 3);
			bool known = out.empty () || env.outputs.empty () ||
			             std::any_of (env.outputs.begin (), env.outputs.end (), [&] (const std::string& x) {
				             return lower (x) == lower (out) || lower (x) == lower (name);
			             });
			if (known)
				args["output"] = m["output"], diff.push_back ({{"output", {d.value ("output", json ()), m["output"]}}});
			else
				add ({{"area", "mixer"}, {"status", "skip"}, {"what", "output to '" + out + "'"}, {"why", "no such output or group here"}});
		}
		if (args.size () > 1)
			add ({{"area", "mixer"}, {"status", "apply"}, {"what", "level, pan, output"}, {"diff", diff}, {"tool", "set_mixer"}, {"arguments", args}});
		else
			add ({{"area", "mixer"}, {"status", "same"}, {"what", "level, pan, output"}});
	}
	// --- inserts, by slot (the order is the slots) ---------------------------------------------------------
	if (inc ("inserts"))
		for (auto& ins : src.value ("inserts", json::array ()))
		{
			const json slot = ins["slot"];
			std::string plugin = ins.value ("plugin", std::string ());
			std::string what = "insert " + slot.dump () + ": " + plugin;
			const json* d = bySlot (dstInserts, "slot", slot);
			if (!env.plugins.empty () && !env.plugins.count (lower (plugin)))
			{
				add ({{"area", "insert"}, {"slot", slot}, {"status", "skip"}, {"what", what}, {"why", "missing plug-in: '" + plugin + "' is not installed here"}});
				continue;
			}
			// the same plug-in: by its class ID where both sides have one (issue #61), else by name; a plug-in of the
			// same name from another vendor or another generation is not the same
			const std::string cid = ins.value ("class_id", std::string ()), dcid = d ? d->value ("class_id", std::string ()) : std::string ();
			const bool sameName = d && lower (d->value ("plugin", std::string ())) == lower (plugin);
			bool same = sameName && (cid.empty () || dcid.empty () || cid == dcid);
			if (d && !same && !o.replaceOccupied)
			{
				add ({{"area", "insert"}, {"slot", slot}, {"status", "conflict"}, {"what", what},
				      {"why", sameName ? "the slot holds a different plug-in of the same name '" + plugin + "' (class " + dcid + ", the setup's is " + cid +
				                             "): not replaced (replace_occupied and discard would replace it)"
				                       : "the slot holds '" + d->value ("plugin", std::string ()) + "': not replaced (replace_occupied and discard would replace it)"}});
				continue;
			}
			if (!same)
			{
				json args = {{"track", track}, {"slot", slot}, {"plugin", plugin}};
				if (d)
					args["discard"] = true;
				add ({{"area", "insert"}, {"slot", slot}, {"status", "apply"}, {"what", "load " + plugin + " into insert " + slot.dump ()},
				      {"diff", {{"plugin", {d ? d->value ("plugin", json ()) : json (nullptr), plugin}}}}, {"tool", "set_insert"}, {"arguments", args}});
			}
			json diff = json::array ();
			size_t unmatched = 0;
			json changes = paramChanges (ins.value ("params", json::array ()), same ? d->value ("params", json::array ()) : json (), diff, unmatched);
			if (!changes.empty ())
				add ({{"area", "insert"}, {"slot", slot}, {"status", "apply"}, {"what", std::to_string (changes.size ()) + " parameters of " + plugin},
				      {"diff", diff}, {"tool", "set_plugin_params"}, {"arguments", {{"track", track}, {"slot", slot}, {"params", changes}}}});
			else if (same)
				add ({{"area", "insert"}, {"slot", slot}, {"status", "same"}, {"what", "parameters of " + plugin}});
			if (unmatched)
				add ({{"area", "insert"}, {"slot", slot}, {"status", "skip"}, {"what", std::to_string (unmatched) + " parameters of " + plugin},
				      {"why", "not found in the plug-in here (another version?)"}});
			bool bypass = ins.value ("bypass", false);
			if (bypass != (same ? d->value ("bypass", false) : false))
				add ({{"area", "insert"}, {"slot", slot}, {"status", "apply"}, {"what", std::string ("bypass ") + (bypass ? "on" : "off")},
				      {"tool", "set_insert"}, {"arguments", {{"track", track}, {"slot", slot}, {"bypass", bypass}}}});
			if (ins.contains ("sidechain") && ins["sidechain"].value ("active", false))
				add ({{"area", "sidechain"}, {"slot", slot}, {"status", "skip"}, {"what", "side-chain of " + plugin},
				      {"why", "fed by other tracks of the source project: not reproduced (set_sidechain on the destination)"}});
		}
	// --- channel EQ ---------------------------------------------------------------------------------------
	if (inc ("eq") && src.contains ("eq"))
	{
		auto bandKey = [] (const json& b) {
			return json {b.value ("on", false), b.value ("type", json ()), b.value ("freq_hz", json ()), b.value ("gain_db", json ()), b.value ("q", json ()),
			             b.value ("inverted", false)};
		};
		json bands = json::array (), diff = json::array ();
		for (auto& b : src["eq"].value ("bands", json::array ()))
		{
			const json* h = bySlot (dstBands, "band", b["band"]);
			if (!h || bandKey (*h) != bandKey (b))
			{
				bands.push_back (b);
				diff.push_back ({{"band", b["band"]}, {"from", h ? bandKey (*h) : json (nullptr)}, {"to", bandKey (b)}});
			}
		}
		json args = {{"track", track}};
		if (!bands.empty ())
			args["bands"] = bands;
		bool wantBypass = src["eq"].value ("bypass", false);
		if (wantBypass != dst.value ("eq", json::object ()).value ("bypass", false))
			args["bypass"] = wantBypass;
		if (args.size () > 1)
			add ({{"area", "eq"}, {"status", "apply"}, {"what", "channel EQ (" + std::to_string (bands.size ()) + " bands)"}, {"diff", diff}, {"tool", "set_channel_eq"},
			      {"arguments", args}});
		else
			add ({{"area", "eq"}, {"status", "same"}, {"what", "channel EQ"}});
	}
	// --- strip modules, by kind ------------------------------------------------------------------------------
	if (inc ("strip"))
		for (auto& m : src.value ("strip", json::array ()))
		{
			if (!m.value ("module", json ()).is_string ())
				continue; // an empty strip slot in the recipe: nothing to load there (an occupied one here stays)
			std::string kind = m.value ("kind", std::string ()), module = m["module"].get<std::string> ();
			const json* d = bySlot (dstStrip, "kind", json (kind));
			std::string have = d && d->value ("module", json ()).is_string () ? (*d)["module"].get<std::string> () : "";
			bool same = lower (have) == lower (module);
			if (!have.empty () && !same && !o.replaceOccupied)
			{
				add ({{"area", "strip"}, {"status", "conflict"}, {"what", kind + ": " + module},
				      {"why", "the strip has '" + have + "' there: not replaced (replace_occupied and discard would replace it)"}});
				continue;
			}
			json args = {{"track", track}, {"module", kind}};
			json diff = json::array ();
			if (!same)
			{
				args["load"] = module;
				if (!have.empty ())
					args["discard"] = true;
				diff.push_back ({{"module", {have.empty () ? json (nullptr) : json (have), module}}});
			}
			size_t unmatched = 0;
			json changes = paramChanges (m.value ("params", json::array ()), same && d ? d->value ("params", json::array ()) : json (), diff, unmatched);
			if (!changes.empty ())
				args["params"] = changes;
			if (m.value ("bypass", false) != (same && d ? d->value ("bypass", false) : false))
				args["bypass"] = m.value ("bypass", false);
			if (args.size () > 2)
				add ({{"area", "strip"}, {"status", "apply"}, {"what", kind + ": " + module}, {"diff", diff}, {"tool", "set_channel_strip"}, {"arguments", args}});
			else
				add ({{"area", "strip"}, {"status", "same"}, {"what", kind + ": " + module}});
		}
	// --- sends: only into returns that exist here by name; never re-routed over another destination ----------
	if (inc ("sends"))
		for (auto& s : src.value ("sends", json::array ()))
		{
			const json slot = s["slot"];
			std::string dest = s.value ("destination", json ()).is_string () ? s["destination"].get<std::string> () : "";
			std::string what = "send " + slot.dump () + " to " + dest;
			std::string ret = matchReturn (dest, env);
			if (ret.empty ())
			{
				add ({{"area", "send"}, {"slot", slot}, {"status", "skip"}, {"what", what},
				      {"why", "no FX channel or group named in '" + dest + "' here (a shared return is not created)"}});
				continue;
			}
			const json* d = bySlot (dstSends, "slot", slot);
			std::string haveDest = d && d->value ("destination", json ()).is_string () ? (*d)["destination"].get<std::string> () : "";
			if (!haveDest.empty () && lower (matchReturn (haveDest, env)) != lower (ret))
			{
				add ({{"area", "send"}, {"slot", slot}, {"status", "conflict"}, {"what", what}, {"why", "send " + slot.dump () + " already goes to '" + haveDest + "'"}});
				continue;
			}
			json args = {{"track", track}, {"slot", slot}}, diff = json::array ();
			if (haveDest.empty ())
				args["destination"] = ret, diff.push_back ({{"destination", {nullptr, ret}}});
			for (const char* k : {"volume_db", "on", "pre_fader"})
				if (s.contains (k))
				{
					json h = d ? d->value (k, json ()) : json ();
					bool differs = std::string (k) == "volume_db" ? !(std::isfinite (num (h)) && std::isfinite (num (s[k])) && std::fabs (num (h) - num (s[k])) <= 0.05) &&
					                                                    !(std::isinf (num (h)) && std::isinf (num (s[k])))
					                                              : h != s[k];
					if (differs)
						args[k] = s[k], diff.push_back ({{k, {h, s[k]}}});
				}
			if (args.size () > 2)
				add ({{"area", "send"}, {"slot", slot}, {"status", "apply"}, {"what", what}, {"diff", diff}, {"tool", "set_send"}, {"arguments", args}});
			else
				add ({{"area", "send"}, {"slot", slot}, {"status", "same"}, {"what", what}});
		}
	if (src.value ("instrument", json ()).is_string ())
		add ({{"area", "instrument"}, {"status", "skip"}, {"what", "instrument " + src["instrument"].get<std::string> ()}, {"why", "instruments are not part of a mix setup"}});
	return steps;
}

/** counts of a plan's steps by status */
inline json summary (const json& steps)
{
	json c = {{"apply", 0}, {"same", 0}, {"skip", 0}, {"conflict", 0}};
	for (auto& s : steps)
		c[s.value ("status", std::string ("skip"))] = c.value (s.value ("status", std::string ("skip")), 0) + 1;
	return c;
}

/** A recipe from a JSON object: format and version checked, channels present. Throws with what is wrong. */
inline const json& checkRecipe (const json& r)
{
	if (!r.is_object () || r.value ("format", std::string ()) != kFormat)
		throw std::runtime_error (std::string ("not a mix setup (format must be \"") + kFormat + "\")");
	if (!r.contains ("version") || !r["version"].is_number_integer () || r["version"].get<int> () > kVersion)
		throw std::runtime_error ("mix setup version " + r.value ("version", json ()).dump () + " is newer than this cubase-mcp reads (" + std::to_string (kVersion) + ")");
	if (!r.contains ("channels") || !r["channels"].is_array () || r["channels"].empty ())
		throw std::runtime_error ("the mix setup has no channels");
	return r;
}

/** a file name for a recipe name: letters, digits, space, - and _ kept, the rest replaced; never empty, no path */
inline std::string fileName (const std::string& name)
{
	std::string f;
	for (unsigned char c : name)
		f += (std::isalnum (c) || c == '-' || c == '_' || c == ' ') ? (char)c : '_';
	while (!f.empty () && f.front () == ' ')
		f.erase (f.begin ());
	if (f.empty () || f.size () > 80)
		throw std::runtime_error ("name: 1 to 80 characters (letters, digits, space, - and _)");
	return f + ".json";
}

} // namespace CubaseMcp::MixSetup
