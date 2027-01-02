// SPDX-License-Identifier: Apache-2.0
#include "vca_creation.h"
using namespace VcaCreation;

struct Host
{
	json rows = json::array ({{{"id", "trk_group"}, {"index", 1}, {"type", "group"}, {"name", "Group"}}});
	json sel = {{"tracks", rows},
	            {"parts", json::array ()},
	            {"notes", json::array ()},
	            {"selection_range", nullptr},
	            {"note_count", 0}};
	json rec = json::array ({{{"armed", false}, {"monitor", false}}});
	json mix = json::array ({{{"id", "trk_group"}, {"track", "Group"}, {"automation_write", false}}});
	std::string fault;
	int calls = 0, renames = 0;
	void guard (const std::string& id)
	{
		require (id == "prj_test" && fault != "running", "project or transport changed");
	}
	json tracks () { return rows; }
	json selection () { return sel; }
	json recording () { return rec; }
	json mixer () { return mix; }
	json command (bool check, const json& picked)
	{
		require (sel["tracks"] == picked, "selection changed");
		if (check)
		{
			if (fault == "drift")
				sel["tracks"] = json::array ();
			return {{"enabled", fault != "disabled"}};
		}
		++calls;
		if (fault != "missing")
		{
			rows.push_back ({{"id", "trk_vca"},
			                 {"index", rows.size () + 1},
			                 {"name", "VCA Link 1"},
			                 {"type", "vca"},
			                 {"parts", json::array ()}});
			mix.push_back ({{"id", "trk_vca"}, {"track", "VCA Link 1"}});
		}
		if (fault == "extra")
			rows.push_back ({{"id", "trk_extra"}});
		if (fault == "wrong")
			rows.back ()["type"] = "group";
		if (fault == "mixer")
			mix.front ()["volume_db"] = -1;
		return {{"executed", true}, {"code", 0}};
	}
	void rename (const std::string& id, const std::string& name)
	{
		require (id == "trk_vca", "unexpected rename");
		++renames;
		if (fault == "rename")
			return;
		rows.back ()["name"] = name;
		mix.back ()["track"] = name;
	}
};

int main ()
{
	json a = {{"group_ids", json::array ({"trk_group"})},
	          {"project_id", "prj_test"},
	          {"check_only", true},
	          {"vca_name", "Master"}};
	Host h;
	require (!create (a, h).at ("executed").get<bool> () && !h.calls && !h.renames, "preview mutated host");
	a["check_only"] = false;
	auto result = create (a, h);
	require (result.at ("new_vca_id") == "trk_vca" && h.calls == 1 && h.renames == 1 &&
	             !result.at ("membership_verified").get<bool> (),
	         "creation failed");
	auto reject = [] (Host test, json q, int calls = 0, int renames = 0)
	{
		bool failed = false;
		try
		{
			create (q, test);
		}
		catch (const std::exception&)
		{
			failed = true;
		}
		require (failed && test.calls == calls && test.renames == renames,
		         "unexpected VCA mutation or success");
	};
	for (auto fault : {"disabled", "drift", "running", "extra", "wrong", "mixer", "missing", "rename"})
	{
		Host t;
		t.fault = fault;
		reject (t, a, t.fault == "disabled" || t.fault == "drift" || t.fault == "running" ? 0 : 1,
		        t.fault == "rename");
	}
	for (auto k : {"armed", "monitor"})
	{
		Host t;
		t.rec[0][k] = true;
		reject (t, a);
	}
	{
		Host t;
		t.mix[0]["automation_write"] = true;
		reject (t, a);
	}
	{
		Host t;
		t.sel["parts"].push_back ("pt");
		reject (t, a);
	}
	for (auto name : {"group", "", "  ", "a\nb"})
	{
		auto q = a;
		q["vca_name"] = name;
		reject (Host (), q);
	}
	for (auto k : {"check_only", "project_id", "vca_name", "group_ids"})
	{
		auto q = a;
		q.erase (k);
		reject (Host (), q);
	}
	{
		auto q = a;
		q["project_id"] = "prj_other";
		reject (Host (), q);
	}
	{
		auto q = a;
		q["group_ids"][0] = "trk_other";
		reject (Host (), q);
	}
	{
		Host t;
		auto q = a;
		q["vca_name"] = "VCA Link 1";
		create (q, t);
		require (t.calls == 1 && !t.renames, "unnecessary rename");
	}
	{
		Host t;
		auto q = a;
		t.rows.push_back ({{"id", "trk_second"}, {"index", 2}, {"type", "group"}, {"name", "Second"}});
		t.mix.push_back ({{"id", "trk_second"}, {"track", "Second"}, {"automation_write", false}});
		t.sel["tracks"] = t.rows;
		reject (t, q); // Extra selected group.
		q["group_ids"].push_back ("trk_second");
		auto created = create (q, t);
		require (created.at ("executed") == true && t.calls == 1 && t.renames == 1, "two-group creation");
	}
}
