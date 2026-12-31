// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
#include "skills.h"

#include <cstddef>
#include <sstream>

using json = nlohmann::json;

namespace CubaseMcp::Skills {

struct SkillFile
{
	const char* path; // "cubase-listening/scripts/listen.py"
	const unsigned char* data;
	size_t size;
	const char* sha256;
};
#include "skills_data.h"

static constexpr long long kTtlMs = 300000; // they change only with a new build
static const std::string kScheme = "skill://", kMain = "/SKILL.md";

static std::string uriOf (const SkillFile& f) { return kScheme + f.path; }
static std::string text (const SkillFile& f) { return std::string (reinterpret_cast<const char*> (f.data), f.size); }
static std::string folderOf (const SkillFile& f) { return std::string (f.path).substr (0, std::string (f.path).find ('/')); }
static bool isMain (const SkillFile& f) { return folderOf (f) + kMain == f.path; }

static const SkillFile* find (const json& params)
{
	if (!params.contains ("uri") || !params["uri"].is_string ())
		return nullptr;
	const std::string uri = params["uri"];
	for (auto& f : kSkillFiles)
		if (uriOf (f) == uri)
			return &f;
	return nullptr;
}

/** The front matter as JSON. Ours are plain "key: value" lines, which scripts/precommit.sh enforces: no YAML parser. */
static json frontMatter (const SkillFile& f)
{
	json out = json::object ();
	std::istringstream in (text (f));
	std::string line;
	std::getline (in, line); // ---
	while (std::getline (in, line))
	{
		// Parse either checkout convention without changing resource bytes or digests.
		if (!line.empty () && line.back () == '\r') line.pop_back ();
		if (line == "---") break;
		if (auto colon = line.find (": "); colon != std::string::npos)
			out[line.substr (0, colon)] = line.substr (colon + 2);
	}
	return out;
}

static const char* mimeOf (const SkillFile& f)
{
	const std::string p = f.path;
	if (p.size () >= 5 && p.compare (p.size () - 5, 5, ".yaml") == 0) return "application/yaml";
	return p.size () > 3 && p.compare (p.size () - 3, 3, ".py") == 0 ? "text/x-python" : "text/markdown";
}

static json entry (const SkillFile& main)
{
	json files = json::array ();
	for (auto& f : kSkillFiles)
		if (folderOf (f) == folderOf (main))
			files.push_back ({{"uri", uriOf (f)}, {"digest", std::string ("sha256:") + f.sha256}, {"size", f.size}});
	return {{"uri", uriOf (main)}, {"frontmatter", frontMatter (main)}, {"resources", files}};
}

static json resource (const SkillFile& f)
{
	json r = {{"uri", uriOf (f)}, {"name", f.path}, {"mimeType", mimeOf (f)}, {"size", f.size}};
	if (isMain (f))
	{
		const json fm = frontMatter (f);
		r["name"] = fm.value ("name", "");
		r["description"] = fm.value ("description", "");
	}
	return r;
}

void declare (json& capabilities)
{
	capabilities["resources"] = json::object ();
	capabilities["extensions"][kExtension] = json::object ();
}

bool answer (const std::string& method, const json& params, bool modern, json& result, json& error)
{
	bool cached = true;
	if (method == "skills/list")
	{
		result = {{"skills", json::array ()}};
		for (auto& f : kSkillFiles)
			if (isMain (f))
				result["skills"].push_back (entry (f));
	}
	else if (method == "skills/get")
	{
		const SkillFile* f = find (params);
		if (!f || !isMain (*f))
			error = {{"code", -32602}, {"message", "no such skill: uri must be the SKILL.md of a skill in skills/list"}};
		else
			result = {{"skill", entry (*f)}};
		cached = false;
	}
	else if (method == "resources/list")
	{
		result = {{"resources", json::array ()}};
		for (auto& f : kSkillFiles)
			result["resources"].push_back (resource (f));
	}
	else if (method == "resources/templates/list")
		result = {{"resourceTemplates", json::array ()}};
	else if (method == "resources/read")
	{
		if (const SkillFile* f = find (params))
			result = {{"contents", json::array ({{{"uri", uriOf (*f)}, {"mimeType", mimeOf (*f)}, {"text", text (*f)}}})}};
		else
			error = {{"code", modern ? -32602 : -32002}, {"message", "resource not found"}};
	}
	else
		return false;
	if (modern && cached && error.is_null ())
	{
		result["ttlMs"] = kTtlMs;
		result["cacheScope"] = "public";
	}
	return true;
}

} // namespace CubaseMcp::Skills
