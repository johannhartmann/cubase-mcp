# SPDX-License-Identifier: Apache-2.0
"""Build the English guide from this checkout and verify the published download metadata."""
from datetime import date
from html import escape
from html.parser import HTMLParser
import json
import re
from pathlib import Path
import shutil

site = Path("site")
inputs = Path("build/guide")
public = Path("build/public")
public.mkdir(exist_ok=True, parents=True)
images = Path("docs/images")
repo = "https://github.com/johannhartmann/cubase-mcp"
release = json.loads((inputs / "release.json").read_text())
tag = release["tagName"]
if not re.fullmatch(r"v[0-9]+[.][0-9]+[.][0-9]+", tag) or release["isDraft"] or release["isPrerelease"]:
    raise ValueError("Check guide against the public release")
version = tag[1:]
docs = f"{repo}/blob/main/docs"
assets = {a["name"]: a for a in release["assets"]}
files = {"windows": "CubaseMCP-windows-x64-Setup.exe", "mac": "CubaseMCP-macos-arm64.pkg",
         "arm": "CubaseMCP-windows-arm64-Setup.exe"}
for file in files.values():
    asset = assets[file]
    if asset["url"] != f"{repo}/releases/download/v{version}/{file}" or asset["size"] < 1000:
        raise ValueError(f"Missing published download {file}")

for name in ("studio.webp", "style.css", "guide.js"):
    shutil.copy(site / name, public)
for name in ("project-editor", "companion-setup", "companion-assistants", "companion-diagnosis"):
    shutil.copy(images / f"{name}.png", public)
shutil.copy(images / "logo/E4.svg", public / "mark.svg")
shutil.copy(inputs / "diagnosis-windows-en.png", public)


def page(key):
    return key + ".html"


def prompt(en):
    return f'''<div class="prompt"><p>{escape(en)}</p><button hidden type="button" aria-live="polite">
    Copy prompt</button></div>'''


def shot(file, alt, label="", style=""):
    return f'''<figure class="{style}"><a href="{file}" target="_blank" rel="noopener">
    <img src="{file}" loading="lazy" alt="{escape(alt)}"></a><figcaption>{label}</figcaption></figure>'''


def link(key, label):
    target, _, fragment = key.partition("#")
    url = page(target) + ("#" + fragment if fragment else "")
    return f'<a class="next" href="{url}">{label} <span aria-hidden="true">→</span></a>'


def faq(question, body, name=""):
    ident = f' id="{name}"' if name else ""
    return f'<details{ident}><summary>{question}</summary><div>{body}</div></details>'


def heading(label, title, lead):
    return f'<div class="intro"><small>{label}</small><h1>{title}</h1><p>{lead}</p></div>'


def download(os):
    name = {"windows": "Windows 11", "mac": "Mac", "arm": "Windows 11 Arm"}[os]
    size = f'{assets[files[os]]["size"] / 1000000:.1f}'
    caption = {"windows": "Intel / AMD", "mac": "Apple silicon", "arm": "Arm64"}[os]
    icon = '<path d="M12 3v12m-5-5 5 5 5-5M4 16v4h16v-4"/>'
    return f'''<a href="{repo}/releases/latest/download/{files[os]}" class="download {os}" data-next="{page('mac' if os == 'mac' else 'windows')}">
    <svg width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2">{icon}</svg>
    <span>Get for {name}<em>{caption} · {size} MB</em></span></a>'''


def warning():
    return f'''<aside class="notice">
    <strong>Before installing</strong>
    MCP for Cubase calls undocumented interfaces in your installed copy of Cubase. Cubase updates can break features. Crashes are possible. Try an empty project first.
    <a href="{page('diagnosis')}#limits">Risks and known issues →</a></aside>'''


def diagnosis():
    top = heading("Troubleshooting", "Check your connection",
        "If an edit goes wrong, pause the assistant first. Check what actually changed in Cubase. An interrupted request may have completed some edits.")
    nav = [
        ('limits', 'Risks & updates'),
        ('check', 'Connection'),
        ('features', 'Feature report'),
        ('logs', 'Logs'),
    ]
    jumps = "".join(f'<a href="#{key}">{en}</a>' for key,en in nav)
    return f'''<div class="wrap short support">{top}<div class="jump">{jumps}</div>
    {link("report","Go to problem reports")}
    <section id="limits"><h2>What can change after an update</h2>
    <p>MCP for Cubase is an independent project. Steinberg does not develop or endorse it. The plug-in uses the public VST3 SDK and calls undocumented interfaces in Cubase to edit notes and read mixer levels.</p>
    <p>We studied how to call these interfaces so the plug-in can work with Cubase. Cubase itself performs the requested edits. Our <a href="{docs}/internals.md">technical notes</a> describe the live observations and binary analysis behind these calls.</p>
    <p>There is no guarantee these interfaces will stay the same after a Cubase update. Export may stop working while reading tracks still works. Even with checks in place, a fault can affect Cubase itself, including a crash and loss of unsaved work.</p>
    <ol><li>Keep a separate project backup before major changes. If possible, schedule updates after important recording sessions.</li>
    <li>After updating, start in an empty project with Read only. Then test the operation you rely on most, such as a short export, on a copy.</li>
    <li>If Cubase hangs or crashes, do not repeat the action in your original project. Disable the extension in the puzzle tab if Cubase responds. For startup problems, quit Cubase before uninstalling. <a href="{page('help')}#update">Uninstall guide</a></li></ol>
    <p><a href="{docs}/compatibility.md">Tested versions and edition limits</a> ·
    <a href="{docs}/internals.md">Technical background</a></p>
    <h3>Slow response in a large project?</h3>
    <p>Stop playback and use Pause AI in the editor. Note the track count, the size of the busiest part and whether the delay changes. Check for an open dialog before retrying. Include these observations in a <a href="{page('report')}">problem report</a>.</p></section>

    <section id="check"><h2>Can the setup utility reach Cubase?</h2>
    <p>Open an empty project and enable MCP for Cubase in the puzzle tab. Open Troubleshooting in the editor or the setup utility and choose Check connection. This reads the connection status without editing your project.</p>
    {faq("Windows · Troubleshooting",
         shot("diagnosis-windows-en.png", "Windows connection check and Copy diagnosis","Example before running the check"))}
    {faq("Mac · Troubleshooting",
         shot("companion-diagnosis.png", "Mac connection check and Copy diagnosis", "Cubase is reachable. Expand Technical details to see each check."))}
    <p>Ready means MCP for Cubase is running. Ask your assistant for the project name to verify its connection.</p>
    <h3>If the check fails</h3>
    <p>Make sure a project window is open. The Hub alone is not enough. After installing, quit Cubase completely and restart it. If the extension is missing, check your setup guide. <a href="{page('windows')}#step-2">Windows</a> · <a href="{page('mac')}#step-2">Mac</a></p>
    <h3>If the check passes but chat still fails</h3>
    <p>Find your desktop app in Assistants. Quit and reopen the assistant, then start a new conversation and check it with a read-only question.</p>
    {first_prompt()}
    <p>If this also fails, report the message and version numbers. A disconnected chat cannot produce a diagnostic report.</p></section>

    <section id="features"><h2>Just one feature failing?</h2>
    <p>If the connection works, check which features are available in your Cubase version. Copy this text into your AI app. No terminal or developer mode is needed.</p>
    {prompt("Only call the MCP for Cubase diagnostics tool. Explain which features are untested or unavailable and why. Then show the original diagnostic report separately. Do not edit or save anything.")}
    <dl><dt>verified</dt><dd>This Cubase build, edition and extension have a recorded test result. Your project can still behave differently.</dd>
    <dt>untested</dt><dd>The required interfaces were found, but this exact combination has no recorded verification. Try it on a copy.</dd>
    <dt>unavailable</dt><dd>A requirement is missing or a check failed. Read the reported reason. More permissions cannot repair a missing interface.</dd></dl>
    <p>If the message says observe or assist, check Permissions. Troubleshooting does not require full control.</p></section>

    <section id="logs"><h2>Find the log file</h2>
    <p>Optional if the extension fails to load or someone asks for the error. Note the time it happened first.</p>
    <p><b>Windows</b> · Press Windows key + R, enter <code>%TEMP%</code> and press Enter. Open <code>CubaseMCP.log</code> in Notepad.</p>
    <p><b>Mac</b> · In Finder choose Go → Go to Folder and enter <code>~/Library/Logs/</code>. Open <code>CubaseMCP.log</code> in TextEdit.</p>
    <p>If the file is absent, mention that in your report. Only share relevant, redacted lines from the time of the issue.</p>
    {link("report","Report a problem and protect private data")}</section></div>'''


def report():
    top = heading("Support","Report a problem",
                  "We track problems on GitHub as issues. You can read reports in a browser. To post one you’ll need a GitHub account.")
    links = [
        ('regression', 'Report a bug', 'Installation, connection, missing notes, delays or crashes.'),
        ('compatibility', 'Report compatibility', 'Something changed after a Cubase update or you want to confirm a working version.'),
        ('feature', 'Request a feature', 'Tell us what you want to do musically and which step is missing.'),
    ]
    routes = "".join(f'<li><a href="{repo}/issues/new?template={key}.yml">{en} ↗</a><p>{b}</p></li>'
                     for key,en,b in links)
    return f'''<div class="wrap short support">{top}
    <a class="next" href="{repo}/issues?q=is%3Aissue">Search existing issues ↗</a>
    <p>Search for the error or feature. If you find the same problem, add your version and observations there.</p>
    <aside class="notice"><strong>GitHub is public.</strong>
    Remove names, paths, project titles, access keys and private recordings before posting. On Windows, Copy diagnosis can include the project name. Keep MCP configuration and full logs private.
    <a href="#security">Security concern?</a></aside>
    <ul class="routes">{routes}</ul>
    <section><h2>What helps us investigate?</h2>
    <p>A short description in your own words is enough. For example, “In an empty project the cursor starts moving two seconds after I click Play.”</p>
    <ol><li>What were you trying to do? Include clicks or the question you asked, the last successful step and the exact error.</li>
    <li>Include the edition and every digit shown in About Cubase. Find the MCP for Cubase version under Updates in the setup utility. Add your OS, processor and AI app.</li>
    <li>Did it work before the update? Does it happen in an empty project too? Skip any test that could put your work at risk.</li></ol>
    <p>The Diagnostic report field is optional. Leave it empty if you cannot connect. If you can run <code>diagnostics</code>, review the original output before pasting. The setup utility’s connection check produces different text.</p>
    {link("diagnosis","Check your connection and find the report")}</section>
    <section id="security"><h2>Security concern?</h2>
    <p>Keep technical details private. Check the security policy for a private reporting channel. If GitHub’s private form is unavailable, open an issue asking only for a private contact. Do not describe the vulnerability there.</p>
    <a href="{repo}/security/policy">Read the security policy ↗</a></section></div>'''


def catalog():
    """Use the same tool and skill inventory as the code being documented."""
    reference = Path("docs/tools.md").read_text(encoding="utf-8")
    titles = dict(re.findall(r"^## (\w+)\n\n\*\*(.*?)\*\*", reference, re.M))
    skill_names = {p.parent.name for p in Path(".agents/skills").glob("cubase-*/SKILL.md")}
    extra = {"debug_windows", "debug_event", "debug_runloop", "debug_inspect", "raw_request"}
    if not skill_names or not extra <= titles.keys():
        raise ValueError("Check the tool reference and bundled skills")
    public_names = titles.keys() - extra
    groups = []
    seen = set()
    for line in (site / "catalog.txt").read_text(encoding="utf-8").splitlines():
        if line.startswith("@"):
            groups.append((line[1:], []))
            continue
        name, _, en = line.partition(" ")
        if name in seen:
            raise ValueError(f"Duplicate catalog item {name}")
        seen.add(name)
        kind = "skill" if name in skill_names else "debug" if name in extra else "tool"
        if kind == "skill":
            href = f"{repo}/blob/main/.agents/skills/{name}/SKILL.md"
            if not en:
                raise ValueError(f"Missing skill translation {name}")
        else:
            href = f"{docs}/tools.md#{name}"
            en = titles[name]
        description = escape(en)
        groups[-1][1].append((kind, f'<li id="{name}"><a href="{href}"><code>{name}</code></a><span>{description}</span></li>'))
    expected = set(titles) | skill_names
    if seen != expected:
        raise ValueError(f"Review catalog differences {seen ^ expected}")
    labels_by_kind = {"tool": "Tools", "skill": "Skills", "debug": "Debug"}
    sections = []
    for group, rows in groups:
        kind = rows[0][0]
        if {k for k,_ in rows} != {kind}:
            raise ValueError(group)
        warning_text = ""
        if kind == "debug":
            warning_text = '<p>' + "These five extra tools are disabled by default. You do not need them to report a problem." + '</p>'
        sections.append(f'<section data-kind="{kind}"><h2>{escape(group)}</h2>{warning_text}<ul>{"".join(row for _,row in rows)}</ul></section>')
    intro = heading("MCP for Cubase", "Tools and skills",
                    f"Search {len(public_names)} tools and {len(skill_names)} skills. A tool performs a task in Cubase. A skill guides the assistant through a musical decision.")
    example = 'Try “Which tracks feed my vocal group?” Start with <a href="#find_tracks">find_tracks</a>, then follow each channel with <a href="#trace_signal">trace_signal</a>.'
    options = "".join(f'<option value="{k}">{v}</option>' for k,v in labels_by_kind.items())
    return f'''<div class="wrap catalog">{intro}<p>{example}</p>
    <p>Names link to the documentation. Edition, installed instruments, permissions and Cubase version affect availability. Expression Maps require Pro. The server offers singing only when it detects Omnivocal.</p>
    {link("ideas#workflows","Project and mixer examples")} {link("diagnosis#features","What works on my system?")}
    <form hidden role="search" id="filter"><label>Search<input type="search" placeholder="e.g. bass, MIDI, export"></label>
    <label>Show<select><option value="">All</option>{options}</select></label>
    <button type="reset">Reset</button><output aria-live="polite"></output></form>
    {"".join(sections)}</div>'''


def home():
    return f'''<section class="hero"><div class="wrap">
    <small>Windows &amp; macOS &nbsp; · &nbsp; Free &amp; Open Source</small>
    <h1>Control Cubase<br><i>from a chat.</i></h1>
    <p>Find the right tracks, write a part or trace a quiet vocal through the mix. Your desktop AI assistant works in the open Cubase 16 project. You control access and review changes inside Cubase.</p>
    {warning()}
    <div class="downloads">{download("windows")}{download("mac")}</div>
    <div class="links"><a href="#systems">Windows on Arm & requirements</a>
    <a href="#setup">Already installed?</a>
    <a href="{page('changelog')}">What’s new</a></div>
    <div id="follow" hidden role="status"><a></a></div></div></section>
    <div class="wrap">
    <section class="line" id="systems"><div><small>Before you start</small>
    <h2>Will it work in your studio?</h2></div>
    <div><p><b>Cubase 16</b> Pro, Artist or Elements and a desktop AI app such as ChatGPT or Claude on the same computer. A browser or phone cannot connect. Your AI app may have its own fees.</p>
    {faq("Windows 11 or Windows on Arm?", "Open Settings → System → About. For x64, use the Windows download above. For native Arm Cubase on an Arm PC, use this installer." + download("arm"), "arm")}
    {faq("Which Mac do I need?","macOS 15 or newer and a Mac with Apple silicon. Look for Chip under Apple menu → About This Mac. Intel Macs and running Cubase with Rosetta are unsupported.")}
    {faq("Which versions of Cubase work?","Use Cubase 16. Your edition’s limits still apply. Expression Maps require Pro." + f' <a href="{docs}/compatibility.md">Details</a>')}
    </div></section>
    <section id="setup" class="line"><div><small>Setup</small>
    <h2>From download to first chat</h2>
    <p>Save your work and quit Cubase. Choose your computer to get started.</p>
    {link("windows","Set up Windows")} {link("mac","Set up Mac")}</div>
    <div class="studio-panel"><img src="project-editor.png" alt="MCP for Cubase editor with pause, access and project controls" loading="lazy"></div></section>
    <section class="line"><div><small>Project and mixer</small><h2>Work on the right tracks</h2>
    <p>Find parts in a chorus, select the backing vocals and lower them together. Compare insert settings before transferring them.</p>
    {link("ideas#workflows","Try a session workflow")}</div>
    <div>{prompt("Trace the bass to its output. Check mute, solo, automation and inserts along the way. Leave everything unchanged.")}</div></section>
    <section class="line"><div><small>Try it</small><h2>Ask your project.</h2>
    {link("ideas","Musical examples")}</div>
    <div>{first_prompt()}<p>Check the answer against your project name and the tempo at bar 1.</p></div></section>
    <section class="line" id="about"><div><small>A note from the developer</small>
    <h2>Why I built MCP for Cubase</h2></div>
    <div><p>I’ve used Cubase for years, and I’m a big fan. I built this extension for one reason — I wanted to work with an AI assistant right inside the music software I love.</p>
    <p>This is a temporary project. <strong>As soon as Cubase supports MCP natively, I’ll retire MCP for Cubase.</strong></p>
    <p>— Johann-Peter Hartmann</p></div></section></div>'''


def first_prompt():
    return prompt("Check Cubase for the name of the open project and its starting tempo. Leave everything unchanged.")


def step(number, title, body, picture):
    return f'<section class="line" id="step-{number}"><div><small>{number:02} / 04</small><h2>{title}</h2>{body}</div>{picture}</section>'


def setup(mac):
    system = "macOS" if mac else "Windows"
    other = "windows" if mac else "mac"
    opening = heading(system,"Set up MCP for Cubase",
                      "Save your work and quit Cubase completely.")
    installer = ("Open the signed package. Choose Customize to review the setup utility and assistant connections."
                 if mac else "Run the installer signed by Mayflower GmbH. Select the setup utility, your assistants and the bundled skills.")
    options = download("mac" if mac else "windows") + ("" if mac else download("arm"))
    first = shot("companion-setup.png", "Setup checklist for the project extension", "macOS") if mac else """<div class="choice">
    <h3>Which installer?</h3>
    <p>Open Settings → System → About. Pick Windows x64 for Intel or AMD and Windows on Arm for native Arm Cubase.</p></div>"""
    puzzle = "Start Cubase, open an empty project and show the right zone from the toolbar. Choose the <b>puzzle icon</b>, then <b>+ Add Extension</b> and <b>MCP for Cubase</b>. Leave it enabled if it is already listed."
    shots = """<figure class="zone-guide"><div>
    <div>Right zone <svg width="26" height="22" viewBox="0 0 26 22" aria-hidden="true">
    <rect x="1" y="1" width="24" height="20" rx="3" fill="none" stroke="currentColor"/>
    <path d="M17 3h6v16h-6z" fill="#ffbc54"/></svg></div>
    <div>Extensions <span aria-hidden="true">🧩</span></div>
    <div><strong>＋ Add Extension</strong></div><div>↳ MCP for Cubase</div></div>
    <figcaption>Where to find MCP for Cubase in the Project window</figcaption></figure>"""
    editor = f"""<section class="line" id="editor"><div><small>03 / 04</small>
    <h2>Choose access in Cubase</h2>
    <p>Open <b>Permissions</b> in the right zone. Start with <b>Read only</b> and check individual assistant permissions. Use the arrow beside MCP for Cubase to open a floating window.</p>
    <p><b>Pause AI</b> suspends access across projects. Status and diagnostics remain available. Change <b>Language</b> in the editor and reopen it to use the new language.</p>
    <p>For assistant connections choose <b>Settings</b>. For connection checks choose <b>Troubleshooting</b>.</p></div>
    {shot("project-editor.png", "Pause AI, default access, project controls and permissions", "Editor controls on Mac · Scroll for more settings", "live-editor")}</section>"""
    connect = ("Open MCP for Cubase in Applications. Under <b>Assistants</b> click <b>Connect</b> next to the app you want."
               if mac else "If you skipped connections during setup, open MCP for Cubase from Start. Under <b>Assistants</b> review detected apps before choosing <b>Connect all</b>.")
    verify = "Quit and reopen your desktop AI app. Start a <b>new chat</b> and paste the question. If the project name and starting tempo match, you’re connected. An empty project works too."
    return f'''<div class="wrap">{opening}<a href="{page(other)}">Switch to {other.title()} →</a>
    {warning()}
    {step(1,"Install", f'<p>{installer}</p>' + options, first)}
    {step(2,"Enable in Cubase", f'<p>{puzzle}</p>' + link("help#activate","Missing the icon?"), shots)}
    {editor}
    {step(4,"Connect your assistant", f'<p>{connect}</p><p>{verify}</p>' + link("ideas","Try some ideas"), "<div>"+first_prompt()+link("help#connect","No connection?")+"</div>")}
    </div>'''

def ideas():
    tasks = [
        ("Explore your arrangement",
         "Open a song with markers. Read access is enough. Compare the answer with the marker track.",
         prompt("Which sections have markers? List their names and starting bars. Leave everything unchanged.")),
        ("Check levels",
         "Use a song with audio in bars 9 through 16. Read access is enough. You’ll get a measurement of the exported section.",
         prompt("Render bars 9 through 16 and check the result for clipping. Leave the mix unchanged.")),
        ("Try a melody",
         "Use a test project. Load a piano sound on an empty instrument track called Piano. Allow changes with a way back. Play the part, then use the second prompt to clean up.",
         prompt("Write a two-bar melody in C major on the Piano track starting at bar 1. Leave everything else alone.") +
         prompt("Take back just the melody you added."))]
    intro = heading("Try it","Ideas for your session",
                    "Copy a prompt into a new chat. Save your song before allowing edits.")
    blocks = "".join(f'<section class="line"><div><small>0{i}</small><h2>{a}</h2><p>{b}</p></div><div>{c}</div></section>'
                     for i, (a, b, c) in enumerate(tasks, 1))
    return f'''<div class="wrap">{intro}{blocks}
    <section id="workflows" class="line"><div><small>Project</small><h2>Find and select a passage</h2>
    <p>Search by track name, folder or output. Find parts and notes inside a cycle marker. Check the matches before selecting, zooming or moving tracks.</p>
    <p>Selection and project commands require command access. To disable tracks together, select audio, MIDI or instrument tracks in the same activation state. Confirm the result before toggling again.</p>
    {link("catalog#find_tracks","Search and selection tools")}</div>
    <div>{prompt("Find the backing vocal tracks and list their audio events in the Chorus cycle marker. Show me the matches before selecting anything.")}
    {prompt("Select only the tracks I approved and zoom to the selection. Leave the mix unchanged.")}</div></section>
    <section class="line"><div><small>Mix</small><h2>Keep the balance</h2>
    <p>A relative level change keeps the difference between faders. Check for volume automation first. If a batch stops, inspect the completed changes before retrying.</p>
    {link("catalog#adjust_levels","Level and routing tools")}</div>
    <div>{prompt("Trace the Lead and Double channels to the output. Show me sends separately. Flag muted paths and volume automation without changing anything.")}
    {prompt("Lower Lead and Double by 2 dB each. Leave all other channels alone and report the resulting levels.")}</div></section>
    <section class="line"><div><small>Inserts</small><h2>Compare before copying</h2>
    <p>Preview the destination before a copy, move or swap. Only exposed writable parameters and bypass transfer. Save a project copy before replacing anything. Private settings, side-chain routing and automation can be lost.</p>
    <a href="{docs}/capabilities.md#project-and-mixer-workflows">Project and mixer guide →</a></div>
    <div>{prompt("Compare the first insert on Lead and Double. Preview copying the settings from Lead to Double. Tell me what would be replaced and wait for approval.")}</div></section>
    <section class="line"><div><small>A / B</small><h2>Which sounds better?</h2>
    <p>Ask your assistant for a blind comparison. Open <b>Blind comparison</b> in the Cubase editor. Switch between level-matched takes and choose your favorite. Use <b>Latest changes</b> to review edits.</p>
    {link('help#undo',"Taking back edits")}</div>
    <div>{prompt("Prepare a blind comparison of these two chorus renders. Keep the labels hidden until I choose in Cubase.")}</div></section></div>'''


def help_page():
    sections = [
        ("connect", "My assistant can’t see the project",
         "Open a Cubase project and check that the project extension is active. Open Assistants in the setup utility. Use the connection button if disconnected. Quit and reopen your desktop assistant, then start a new chat. You can read this guide on a phone, but the assistant needs to run on your computer." +
         shot("companion-assistants.png", "Assistant connections on Mac", "macOS") +
         f'<a href="{docs}/clients.md">App-specific guides</a>'),
        ("activate", "I can’t find the puzzle icon",
         "Open the project window and show the right zone from the toolbar at the upper right. The puzzle is the last tab on the right. Look in the project window, outside the insert effects list." +
         link("windows#step-2","Windows") + link("mac#step-2","Mac")),
        ("selection","The wrong tracks are selected",
         "Check for duplicate names and ask for the matched tracks again. For explicit selection, restart Cubase after installing the Project Logical Editor preset. Check command permissions in the editor." +
         f' <a href="{docs}/install.md#selection-preset">Check the selection preset</a>'),
        ("missing","MCP for Cubase is missing from the list",
         "Quit Cubase completely and restart. Is the extension already active? Otherwise check you installed the right package for Cubase 16. On Mac, run Cubase without Rosetta."),
        ("audio","I see notes but hear nothing",
         "Check that an instrument and sound are loaded. MIDI needs a sound source. Check mute and let the samples finish loading."),
        ("wait","The assistant stalls or can’t edit",
         "Check for a Cubase dialog behind a plug-in window. Then check Pause and Permissions. Read access is enough for reading. If every tool appears twice, check for duplicate connections."),
        ("undo","How do I take an edit back?",
         "Open <b>Latest changes</b> in the Cubase editor. Choose <b>Take back…</b> and inspect the recovery plan before confirming. Save a project copy before large changes. Overwritten files and settings of removed plug-ins can be lost."),
        ("privacy", "Who can access my music?",
         "The connection to Cubase runs on your computer. New installations start in assist mode. Updates keep your existing permissions. Start with read-only permissions. Pause stops editing, while diagnostics remain available. What your AI app sends to its provider depends on that app and your settings. Check before using other people’s recordings." + f' <a href="{docs}/permissions.md">Details</a>'),
        ("update", "How do I update or uninstall?",
         "Quit Cubase and install the new package to update. Your settings are retained. To uninstall on Windows go to Settings → Apps → Installed apps → MCP for Cubase. Removing the Mac package requires a Terminal command." + f' <a href="{docs}/install.md#update-and-uninstall">Instructions</a>')]
    head = heading("Help", "What’s going wrong?",
                   "Choose what you see or open Troubleshooting in the setup utility.")
    return f'''<div class="wrap short">{head}{link("diagnosis","Diagnostics and known issues")}{link("report","Report a problem on GitHub")}{"".join(faq(a,b,k) for k,a,b in sections)}
    <section><h2>Still stuck?</h2>
    <p>Include your system, Cubase version, assistant and last working step. GitHub is public. Omit private names and project data.</p>
    {link("report","Find the right form")}</section></div>'''


def changelog():
    """Add plain-language entries to site/changelog.json before tagging. Show published versions only."""
    entries = json.loads((site / "changelog.json").read_text(encoding="utf-8"))

    def number(v):
        return tuple(map(int, v.split(".")))

    links, sections = [], []
    for v in sorted(entries, key=number, reverse=True):
        if not re.fullmatch(r"[0-9]+[.][0-9]+[.][0-9]+", v):
            raise ValueError(f"Invalid changelog version {v}")
        if number(v) > number(version):
            continue
        entry = entries[v]
        day = date.fromisoformat(entry["date"])
        links.append(f'<a href="#v{v}">Version {v}</a>')
        groups = []
        for key, label in (("new", "New and changed"), ("fixed", "Fixed")):
            if entry.get(key):
                items = "".join(f"<li>{escape(text)}</li>" for text in entry[key])
                groups.append(f"<h3>{label}</h3><ul>{items}</ul>")
        sections.append(f'''<section class="line" id="v{v}"><div>
        <small>Version {v} · <time datetime="{day}">{day:%d %b %Y}</time></small>
        <h2>{escape(entry["title"])}</h2></div><div>{"".join(groups)}</div></section>''')
    return f'''<div class="wrap changelog">
    {heading("Changelog", "What’s new", "See what you can try in Cubase and which problems each update fixes.")}
    <div class="links">{"".join(links)}</div>
    {"".join(sections)}
    <div class="links"><a href="index.html">Download the latest version</a>
    <a href="{repo}/blob/main/CHANGELOG.md">Full technical changelog ↗</a></div></div>'''


def render(key, title, content):
    links = "".join(f'<a href="{page(k)}" ' + ('aria-current="page"' if k == key else '') + f'>{v}</a>'
                    for k,v in labels.items() if k not in ("windows", "mac", "report"))
    links = links.replace("</a>", '</a><a href="' + page("index") + '#setup">' + "Setup" + '</a>', 1)
    return f'''<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>{title} · MCP for Cubase</title>
<meta name="description" content="Free download, setup and musical ideas with your desktop AI assistant in Cubase 16 on Windows and Mac.">
<link rel="icon" href="mark.svg"><link rel="stylesheet" href="style.css">
<script src="guide.js" defer></script></head>
<body><a class="skip" href="#content">Skip to content</a>
<header><div class="wrap bar"><a class="brand" href="{page('index')}"><img src="mark.svg" width="36" height="36" alt="">MCP for Cubase</a>
<nav>{links}</nav><a class="report" href="{page('report')}">{labels['report']} ↗</a></div></header>
<main id="content">{content}</main><footer><div class="wrap">
<p>MCP for Cubase is an independent open-source project. Steinberg does not develop or endorse it.<br>Cubase is a trademark of Steinberg Media Technologies GmbH.</p>
<a href="{page("diagnosis")}">{labels["diagnosis"]}</a><a href="{page("report")}">{labels["report"]}</a>
<a href="{page("help")}#privacy">Access & privacy</a>
<a href="{page('changelog')}">Changelog</a>
<a href="{repo}/releases/tag/v{version}">Version {version}</a><a href="{repo}">GitHub ↗</a>
</div></footer></body></html>'''


def moved(target):
    """Keep links to the former localized addresses working, including their section."""
    return f'''<!doctype html>
<html lang="en"><head><meta charset="utf-8"><title>MCP for Cubase</title>
<link rel="canonical" href="{target}">
<script>location.replace("{target}" + location.hash)</script>
<noscript><meta http-equiv="refresh" content="0; url={target}"></noscript></head>
<body><a href="{target}">Continue to the guide</a></body></html>'''


class Links(HTMLParser):
    def __init__(self):
        super().__init__()
        self.destinations = []
        self.ids = set()

    def handle_starttag(self, tag, attributes):
        attrs = dict(attributes)
        if "id" in attrs:
            assert attrs["id"] not in self.ids
            self.ids.add(attrs["id"])
        if tag == "img":
            assert "alt" in attrs
        for key in ("href", "src"):
            if key in attrs:
                self.destinations.append(attrs[key])


pages = {}
labels = {"index": "Download", "windows": "Windows", "mac": "Mac",
          "ideas": "Ideas", "catalog": "Tools & Skills",
          "help": "Help", "diagnosis": "Diagnostics",
          "changelog": "What’s new", "report": "Report a bug"}
for slug, body in zip(labels, (home(), setup(False), setup(True), ideas(), catalog(), help_page(), diagnosis(), changelog(), report()), strict=True):
    html = render(slug, labels[slug], body)
    filename = page(slug)
    (public / filename).write_text(html, encoding="utf-8")
    pages[filename] = Links()
    pages[filename].feed(html)
    for legacy in ("de", "en"):
        (public / f"{slug}-{legacy}.html").write_text(moved(filename), encoding="utf-8")
for filename, tree in pages.items():
    for url in tree.destinations:
        if url == repo or url.startswith(repo + "/"):
            continue
        path, _, fragment = url.partition("#")
        path = path or filename
        if not (public / path).is_file() or (fragment and fragment not in pages[path].ids):
            raise ValueError(f"{filename} contains a broken link to {url}")
print(f"Verified {len(pages)} pages with complete catalogs and {len(files)} published installers")
