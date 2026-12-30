#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Johann-Peter Hartmann
"""Builds the plugin package: the Agent Skills and the MCP server entry for assistants that install plugins.

    scripts/build_plugin.py OUT_DIR

OUT_DIR must not exist or be empty. The package is what github.com/johannhartmann/cubase-mcp-plugin holds
(scripts/publish_plugin.sh) and what a release ships as cubase-mcp-plugin.zip. One folder serves all clients, because
Gemini CLI and Antigravity expect the manifest at the root of the repository:

    plugin.json                          Agent Plugins 1.0.0 (agent-plugins.org): Codex, ChatGPT, Antigravity. No
                                         mcp.json: Codex shows a plugin's tools only up to 64 KB in all (23 of ours),
                                         so Codex gets the server as its own entry (the .pkg, the menu bar app's
                                         Connect, or codex mcp add) and the plugin only the skills
    mcp_config.json                      Antigravity: the server
    .claude-plugin/plugin.json, .mcp.json    Claude Code
    .claude-plugin/marketplace.json, .agents/plugins/marketplace.json    catalogs with this one plugin
    gemini-extension.json                Gemini CLI
    assets/                              Shared product logo and dark-theme variant
    skills/                              .agents/skills, unchanged
"""
import json
import os
import re
import shutil
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SKILLS = os.path.join(ROOT, ".agents", "skills")
NAME = "cubase-mcp"
LOGO = "./assets/logo.png"
LOGO_DARK = "./assets/logo-dark.svg"
URL = "http://127.0.0.1:7720/mcp"
MAIN = "https://github.com/johannhartmann/cubase-mcp"
REPO = "https://github.com/johannhartmann/cubase-mcp-plugin"
SCHEMA = "https://agent-plugins.org/schemas/1.0.0/"
DESCRIPTION = ("Work in the open Cubase 16 project: edit MIDI, tracks and the mix, render and listen, and take back what "
               "got worse. Requires the MCP for Cubase extension on Windows x64 or macOS with Apple silicon.")


def version():
    with open(os.path.join(ROOT, "CMakeLists.txt"), encoding="utf-8") as f:
        return re.search(r"^project\(CubaseMCP VERSION ([0-9.]+)", f.read(), re.M).group(1)


def front_matter(path):
    """the fields of a SKILL.md; ours are plain 'key: value' lines (scripts/precommit.sh checks that)"""
    with open(path, encoding="utf-8") as f:
        block = re.match(r"---\n(.*?)\n---\n", f.read(), re.S).group(1)
    return dict(line.split(": ", 1) for line in block.splitlines())


def skill_names():
    return sorted(d for d in os.listdir(SKILLS) if os.path.isfile(os.path.join(SKILLS, d, "SKILL.md")))


def files(v):
    """the generated JSON files: path -> content"""
    author = {"name": "Johann-Peter Hartmann", "url": "https://github.com/johannhartmann"}
    common = {"name": NAME, "version": v, "description": DESCRIPTION, "author": author, "homepage": MAIN,
              "repository": REPO, "license": "Apache-2.0", "keywords": ["cubase", "music", "daw", "midi", "mixing"]}
    return {
        "plugin.json": {"$schema": SCHEMA + "plugin.schema.json", **common,
                        "extensions": {"com.openai": {"interface": {
                            "displayName": "MCP for Cubase", "shortDescription": "Work in the open Cubase project",
                            "longDescription": DESCRIPTION, "developerName": author["name"],
                            "logo": LOGO, "logoDark": LOGO_DARK,
                            "composerIcon": LOGO, "composerIconDark": LOGO_DARK,
                            "category": "Productivity", "capabilities": ["Read", "Write"], "websiteURL": MAIN}}}},
        "mcp_config.json": {"mcpServers": {NAME: {"serverUrl": URL}}},
        ".claude-plugin/plugin.json": {"displayName": "MCP for Cubase", "icon": LOGO, **common},
        ".mcp.json": {"mcpServers": {NAME: {"type": "http", "url": URL}}},
        ".claude-plugin/marketplace.json": {
            "name": NAME, "owner": {"name": author["name"]}, "description": "Connect AI assistants to Cubase with MCP for Cubase",
            "plugins": [{"name": NAME, "source": "./", "description": DESCRIPTION}]},
        ".agents/plugins/marketplace.json": {
            "name": NAME, "interface": {"displayName": "MCP for Cubase"},
            "plugins": [{"name": NAME, "source": {"source": "local", "path": "./"},
                         "policy": {"installation": "AVAILABLE", "authentication": "ON_INSTALL"},
                         "category": "Productivity"}]},
        "gemini-extension.json": {"name": NAME, "version": v, "description": DESCRIPTION,
                                  "mcpServers": {NAME: {"httpUrl": URL}}},
    }


def build(out):
    if os.path.exists(out) and os.listdir(out):
        sys.exit(f"{out} is not empty")
    v = version()
    for path, content in files(v).items():
        p = os.path.join(out, path)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "w", encoding="utf-8") as f:
            f.write(json.dumps(content, indent=2, ensure_ascii=False) + "\n")
    os.makedirs(os.path.join(out, "assets"), exist_ok=True)
    shutil.copyfile(os.path.join(ROOT, "packaging", "icons", "icon.png"), os.path.join(out, LOGO))
    shutil.copyfile(os.path.join(ROOT, "docs", "images", "logo", "E4-white.svg"), os.path.join(out, LOGO_DARK))
    names = skill_names()
    for n in names:
        shutil.copytree(os.path.join(SKILLS, n), os.path.join(out, "skills", n),
                        ignore=shutil.ignore_patterns("__pycache__", ".*"))
    for f in ("LICENSE", "NOTICE"):
        shutil.copy(os.path.join(ROOT, f), os.path.join(out, f))
    rows = ["| Skill | Use it to |", "|---|---|"]
    for n in names:
        d = front_matter(os.path.join(SKILLS, n, "SKILL.md"))["description"]
        rows.append(f"| [{n}](skills/{n}/SKILL.md) | {re.split(r'(?<=[.]) ', d)[0]} |")
    with open(os.path.join(ROOT, "packaging", "plugin", "README.md.in"), encoding="utf-8") as f:
        text = f.read()
    for k, value in {"VERSION": v, "SKILL_COUNT": str(len(names)), "SKILL_TABLE": "\n".join(rows)}.items():
        text = text.replace(f"@{k}@", value)
    with open(os.path.join(out, "README.md"), "w", encoding="utf-8") as f:
        f.write(text)
    print(f"{out}: plugin {NAME} {v}, {len(names)} skills")


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    build(sys.argv[1])
