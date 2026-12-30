# SPDX-License-Identifier: Apache-2.0
"""Build a self-contained bilingual guide from a reviewed release and its UI captures."""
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
released = Path("build/published-guide")
images = Path("docs/images")
repo = "https://github.com/johannhartmann/cubase-mcp"
release = json.loads((inputs / "release.json").read_text())
tag = release["tagName"]
if not re.fullmatch(r"v[0-9]+[.][0-9]+[.][0-9]+", tag) or release["isDraft"] or release["isPrerelease"]:
    raise ValueError("Check guide against the public release")
version = tag[1:]
docs = f"{repo}/blob/{tag}/docs"
assets = {a["name"]: a for a in release["assets"]}
files = {"windows": "CubaseMCP-windows-x64-Setup.exe", "mac": "CubaseMCP-macos-arm64.pkg",
         "arm": "CubaseMCP-windows-arm64-Setup.exe"}
for file in files.values():
    asset = assets[file]
    if asset["url"] != f"{repo}/releases/download/v{version}/{file}" or asset["size"] < 1000:
        raise ValueError(f"Missing published download {file}")

for name in ("studio.webp", "style.css", "guide.js", "project.jpg", "extensions.jpg", "permissions-mac-de.png"):
    shutil.copy(site / name, public)
for name in ("setup", "assistants", "listen", "menu-dark", "permissions", "revert"):
    shutil.copy(images / f"companion-{name}.png", public / f"{name}.png")
    if name != "permissions":
        shutil.copy(images / f"companion-{name}-de.png", public / f"{name}-de.png")
for name in ("cubase-editor.jpg", "cubase-zone.jpg"):
    shutil.copy(images / name, public)
shutil.copy(images / "logo/E4.svg", public / "mark.svg")
for lang in ("de", "en"):
    shutil.copy(inputs / f"permissions-windows-{lang}.png", public)
    shutil.copy(inputs / f"diagnosis-windows-{lang}.png", public)
    shutil.copy(site / f"diagnosis-mac-{lang}.png", public)


def t(de, en):
    return de if language == "de" else en


def page(key, other=False):
    en = (language == "en") != other
    return key + ("" if en else "-de") + ".html"


def prompt(de, en):
    return f'''<div class="prompt"><p>{escape(t(de, en))}</p><button hidden type="button" aria-live="polite">
    {t("Text kopieren", "Copy prompt")}</button></div>'''


def companion_image(name):
    return name + t("-de.png", ".png")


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
    caption = {"windows": "Intel / AMD", "mac": t("Apple-Chip", "Apple silicon"), "arm": "Arm64"}[os]
    icon = '<path d="M12 3v12m-5-5 5 5 5-5M4 16v4h16v-4"/>'
    return f'''<a href="{repo}/releases/latest/download/{files[os]}" class="download {os}" data-next="{page('mac' if os == 'mac' else 'windows')}">
    <svg width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2">{icon}</svg>
    <span>{t("Für", "Get for")} {name}<em>{caption} · {t(size.replace(".", ","), size)} MB</em></span></a>'''


def warning():
    return f'''<aside class="notice">
    <strong>{t("Vor der Installation", "Before installing")}</strong>
    {t("Cubase MCP nutzt undokumentierte Cubase-Schnittstellen, die durch Reverse Engineering erschlossen wurden. Ein Cubase-Update kann Funktionen außer Betrieb setzen. Auch Abstürze sind möglich. Teste zuerst in einem leeren Projekt.",
       "Cubase MCP relies on undocumented Cubase interfaces discovered through reverse engineering. Cubase updates can break features. Crashes are possible. Try an empty project first.")}
    <a href="{page('diagnosis')}#limits">{t("Risiken und bekannte Probleme", "Risks and known issues")} →</a></aside>'''


def diagnosis():
    top = heading(t("Fehlersuche", "Troubleshooting"), t("Was funktioniert noch?", "What still works?"),
        t("Pausiere bei unerwarteten Änderungen zuerst den KI-Zugriff. Prüfe in Cubase, was schon passiert ist. Ein abgebrochener Auftrag kann teilweise ausgeführt worden sein.",
          "If an edit goes wrong, pause the assistant first. Check what actually changed in Cubase. An interrupted request may have completed some edits."))
    nav = [("limits","Risiken & Updates","Risks & updates"),("check","Verbindung","Connection"),
           ("features","Diagnosebericht","Feature report"),("logs","Protokolle","Logs")]
    jumps = "".join(f'<a href="#{key}">{t(de,en)}</a>' for key,de,en in nav)
    return f'''<div class="wrap short support">{top}<div class="jump">{jumps}</div>
    {link("report",t("Direkt zum Fehlerbericht","Go to problem reports"))}
    <section id="limits"><h2>{t("Was ein Update verändern kann", "What can change after an update")}</h2>
    <p>{t("Cubase MCP ist ein unabhängiges Projekt. Steinberg entwickelt und unterstützt es nicht. Die Erweiterung läuft in Cubase selbst. Um beispielsweise Noten zu ändern oder Mixerwerte zu lesen, verwendet sie auch interne Funktionen, die Steinberg nicht öffentlich dokumentiert. Das Projekt hat deren Arbeitsweise durch <b>Reverse Engineering</b> ermittelt.",
          "Cubase MCP is an independent project. Steinberg does not develop or endorse it. The extension runs inside Cubase. For operations like editing notes and reading mixer levels, it also uses internal functions that Steinberg does not document publicly. The project identified how they work through <b>reverse engineering</b>.")}</p>
    <p>{t("Es gibt keine Garantie, dass diese Schnittstellen beim nächsten Cubase-Update gleich bleiben. Fehlt eine benötigte Funktion, kann etwa der Export ausfallen, obwohl sich Spuren noch lesen lassen. Trotz Prüfungen können sich Fehler auf Cubase selbst auswirken, bis hin zu einem Absturz und dem Verlust ungesicherter Arbeit.",
          "There is no guarantee these interfaces will stay the same after a Cubase update. Export may stop working while reading tracks still works. Even with checks in place, a fault can affect Cubase itself, including a crash and loss of unsaved work.")}</p>
    <ol><li>{t("Sichere vor größeren Änderungen eine separate Projektkopie. Verschiebe Updates möglichst bis nach wichtigen Aufnahmen.","Keep a separate project backup before major changes. If possible, schedule updates after important recording sessions.")}</li>
    <li>{t("Teste nach einem Update erst ein leeres Projekt mit Leserechten. Prüfe anschließend deinen wichtigsten Arbeitsschritt an einer Kopie, etwa einen kurzen Export.","After updating, start in an empty project with Only listen. Then test the operation you rely on most, such as a short export, on a copy.")}</li>
    <li>{t("Wenn Cubase hängt oder abstürzt, wiederhole den Auftrag nicht am Original. Deaktiviere die Erweiterung im Puzzle-Reiter, sofern Cubase reagiert. Bei Startproblemen schließe Cubase vor einer Deinstallation.",
          "If Cubase hangs or crashes, do not repeat the action in your original project. Disable the extension in the puzzle tab if Cubase responds. For startup problems, quit Cubase before uninstalling.")} <a href="{page('help')}#update">{t("Deinstallation","Uninstall guide")}</a></li></ol>
    <p><a href="{docs}/compatibility.md">{t("Geprüfte Cubase-Versionen und Editionsgrenzen","Tested versions and edition limits")}</a> ·
    <a href="{docs}/internals.md">{t("Technischer Hintergrund","Technical background")}</a></p>
    <h3>{t("Meldungen aus der Praxis zu 1.0.4","Reports relevant to 1.0.4")}</h3>
    <p>{t("Das sind einzelne Beobachtungen. Folge dem jeweiligen Link für den aktuellen Stand.", "These are individual reports. Follow each link for its latest status.")}</p>
    <ul>
    <li><a href="{repo}/issues/100">Windows x64 · #100</a> — {t("Unter Cubase Pro 16.0.5.174 konnte Version 1.0.2 das Projekt nicht lesen. 1.0.4 ändert diesen Zugriff. Für genau diesen Cubase-Build ist die Behebung im Thread noch nicht bestätigt.",
      "Version 1.0.2 could not read a project on Cubase Pro 16.0.5.174. Version 1.0.4 changes how reading works. A fix for this exact build has not yet been confirmed in the thread.")}</li>
    <li><a href="{repo}/issues/99">macOS · #99</a> — {t("Bei großen Projekten stockte die Oberfläche in 1.0.3. 1.0.4 fragt den Mixer seltener ab. Notiere bei Verzögerungen die Spurzahl und ob „Pause“ hilft.",
      "The interface stalled in large projects with 1.0.3. Version 1.0.4 reduces mixer polling. Note the track count and whether Pause helps.")}</li>
    <li><a href="{repo}/issues/98">Windows · #98</a> — {t("Nach Verzögerungen bei Start und Stopp unter 1.0.3 meldete ein Nutzer eine Besserung mit 1.0.4 in zwei Projekten.",
      "After playback delays in 1.0.3, a user reported improvement with 1.0.4 in two projects.")}</li></ul></section>

    <section id="check"><h2>{t("Erreicht die App Cubase?", "Can the companion reach Cubase?")}</h2>
    <p>{t("Öffne ein leeres Projekt und aktiviere Cubase MCP im Puzzle-Reiter. Wähle in der Begleit-App „Verbindung prüfen“. Das liest nur den Status. Den Demo-Song musst du dafür nicht anlegen.",
    "Open an empty project and enable Cubase MCP in the puzzle tab. Use Check connection in the companion. This only reads status. There is no need to build the demo song.")}</p>
    {faq(t("Windows · Einstellungen → Fehlerdiagnose", "Windows · Settings → Troubleshooting"),
         shot(f"diagnosis-windows-{language}.png", t("Windows mit Verbindung prüfen und Diagnose kopieren","Windows connection check and Copy diagnosis"),t("Beispielansicht vor der Prüfung","Example before running the check")))}
    {faq(t("Mac · Einstellungen → Fehlersuche", "Mac · Settings → Troubleshooting"),
         shot(f"diagnosis-mac-{language}.png", t("Mac mit Verbindung prüfen und Diagnose kopieren","Mac connection check and Copy diagnosis"), t("Die Verbindung zu Cubase funktioniert. Unter „Technische Details“ findest du die einzelnen Prüfergebnisse.","Cubase is reachable. Expand Technical details to see each check.")))}
    <p>{t("Auf dem Mac öffnet „Fehlersuche …“ im Cubase-Editor denselben Test wie die Begleit-App. „Server bereit“ sagt dir, dass Cubase MCP läuft. Ob deine KI-App verbunden ist, prüfst du mit einer Frage nach dem Projektnamen.",
          "On Mac, Troubleshooting in the Cubase editor opens the same check as the companion. Server ready means Cubase MCP is running. Ask your assistant for the project name to verify its connection.")}</p>
    <h3>{t("Wenn die Prüfung scheitert", "If the check fails")}</h3>
    <p>{t("Kontrolliere, ob ein Projektfenster offen ist. Der Hub allein reicht nicht. Beende Cubase nach einer Installation vollständig und starte es erneut. Wenn die Erweiterung fehlt, prüfe die passende Anleitung.",
       "Make sure a project window is open. The Hub alone is not enough. After installing, quit Cubase completely and restart it. If the extension is missing, check your setup guide.")} <a href="{page('windows')}#step-3">Windows</a> · <a href="{page('mac')}#step-3">Mac</a></p>
    <h3>{t("Wenn die Prüfung klappt, der Chat aber nichts findet", "If the check passes but chat still fails")}</h3>
    <p>{t("Prüfe in Einstellungen → Assistenten die gewünschte Desktop-App. Starte die KI-App vollständig neu und öffne einen neuen Chat. Verwende eine neutrale Frage zur Kontrolle.", "Find your desktop app in Settings → Assistants. Quit and reopen the assistant, then start a new conversation and check it with a read-only question.")}</p>
    {first_prompt()}
    <p>{t("Klappt auch das nicht, reichen die Fehlermeldung und die Versionsnummern zum Melden. Ein Bericht aus dem Chat ist bei fehlender Verbindung nicht möglich.",
       "If this also fails, report the message and version numbers. A disconnected chat cannot produce a diagnostic report.")}</p></section>

    <section id="features"><h2>{t("Nur eine Funktion fällt aus?", "Just one feature failing?")}</h2>
    <p>{t("Bei funktionierender Verbindung kannst du gezielt prüfen, welche Funktionen deine Cubase-Version bereitstellt. Kopiere dafür diesen Text in deine KI-App. Du brauchst weder ein Terminal noch den Entwicklermodus.",
    "If the connection works, check which features are available in your Cubase version. Copy this text into your AI app. No terminal or developer mode is needed.")}</p>
    {prompt("Rufe ausschließlich das Cubase-MCP-Werkzeug diagnostics auf. Erkläre mir, welche Funktionen ungetestet oder nicht verfügbar sind und warum. Zeige mir danach den unveränderten Diagnosebericht separat. Ändere und speichere nichts.",
    "Only call the Cubase MCP diagnostics tool. Explain which features are untested or unavailable and why. Then show the original diagnostic report separately. Do not edit or save anything.")}
    <dl><dt>verified</dt><dd>{t("Für diese Kombination aus Cubase-Build, Edition und Erweiterung liegt ein Testnachweis vor. Dein konkretes Projekt kann sich trotzdem anders verhalten.", "This Cubase build, edition and extension have a recorded test result. Your project can still behave differently.")}</dd>
    <dt>untested</dt><dd>{t("Die benötigten Schnittstellen wurden gefunden. Für genau diese Kombination fehlt der Testnachweis. Probiere den Schritt an einer Kopie aus.", "The required interfaces were found, but this exact combination has no recorded verification. Try it on a copy.")}</dd>
    <dt>unavailable</dt><dd>{t("Eine Voraussetzung fehlt oder eine Prüfung ist fehlgeschlagen. Lies den angegebenen Grund. Mehr Zugriffsrechte reparieren eine fehlende Schnittstelle nicht.", "A requirement is missing or a check failed. Read the reported reason. More permissions cannot repair a missing interface.")}</dd></dl>
    <p>{t("Steht in der Meldung dagegen „observe“ oder „assist“, prüfe die Berechtigungen. Du musst für die Fehlersuche keinen Vollzugriff gewähren.", "If the message says observe or assist, check Permissions. Troubleshooting does not require full control.")}</p></section>

    <section id="logs"><h2>{t("Protokoll finden", "Find the log file")}</h2>
    <p>{t("Optional, falls die Erweiterung nicht lädt oder du nach einer Fehlermeldung gefragt wirst. Notiere zuerst die Uhrzeit des Problems.",
       "Optional if the extension fails to load or someone asks for the error. Note the time it happened first.")}</p>
    <p><b>Windows</b> · {t("Drücke Windows-Taste + R, gib <code>%TEMP%</code> ein und drücke die Eingabetaste. Öffne <code>CubaseMCP.log</code> mit dem Editor.",
    "Press Windows key + R, enter <code>%TEMP%</code> and press Enter. Open <code>CubaseMCP.log</code> in Notepad.")}</p>
    <p><b>Mac</b> · {t("Wähle im Finder „Gehe zu → Gehe zum Ordner“ und gib <code>~/Library/Logs/</code> ein. Öffne <code>CubaseMCP.log</code> mit TextEdit.",
    "In Finder choose Go → Go to Folder and enter <code>~/Library/Logs/</code>. Open <code>CubaseMCP.log</code> in TextEdit.")}</p>
    <p>{t("Fehlt die Datei, sag das einfach im Bericht. Teile nur relevante, bereinigte Zeilen aus dem betroffenen Zeitraum.", "If the file is absent, mention that in your report. Only share relevant, redacted lines from the time of the issue.")}</p>
    {link("report",t("Fehler melden und private Daten schützen","Report a problem and protect private data"))}</section></div>'''


def report():
    top = heading(t("Support","Support"),t("Ein Problem melden","Report a problem"),
                  t("Wir sammeln Fehler auf GitHub. Eine Meldung heißt dort „Issue“. Du brauchst ein GitHub-Konto zum Schreiben. Zum Lesen der Berichte genügt ein Browser.", "We track problems on GitHub as issues. You can read reports in a browser. To post one you’ll need a GitHub account."))
    links = [
        ("regression", "Fehler melden", "Report a bug", "Installation, Verbindung, fehlende Noten, Verzögerungen oder Abstürze.", "Installation, connection, missing notes, delays or crashes."),
        ("compatibility", "Cubase-Version melden", "Report compatibility", "Etwas hat sich nach einem Cubase-Update geändert oder du möchtest einen funktionierenden Build bestätigen.", "Something changed after a Cubase update or you want to confirm a working version."),
        ("feature", "Funktion vorschlagen", "Request a feature", "Erzähl uns, was du musikalisch erreichen möchtest und an welcher Stelle dir etwas fehlt.", "Tell us what you want to do musically and which step is missing.")]
    routes = "".join(f'<li><a href="{repo}/issues/new?template={key}.yml">{t(de,en)} ↗</a><p>{t(a,b)}</p></li>'
                     for key,de,en,a,b in links)
    return f'''<div class="wrap short support">{top}
    <a class="next" href="{repo}/issues?q=is%3Aissue">{t("Vorhandene Meldungen durchsuchen", "Search existing issues")} ↗</a>
    <p>{t("Suche nach der Fehlermeldung oder der betroffenen Funktion. Wenn es schon ein passendes Issue gibt, ergänze dort deine Version und Beobachtung.", "Search for the error or feature. If you find the same problem, add your version and observations there.")}</p>
    <aside class="notice"><strong>{t("GitHub ist öffentlich.", "GitHub is public.")}</strong>
    {t("Entferne vor dem Posten Namen, Dateipfade, Projekttitel, Zugangsschlüssel und private Aufnahmen. Unter Windows kann „Diagnose kopieren“ den Projektnamen enthalten. Veröffentliche keine MCP-Konfiguration und keine vollständigen Protokolle.",
       "Remove names, paths, project titles, access keys and private recordings before posting. On Windows, Copy diagnosis can include the project name. Keep MCP configuration and full logs private.")}
    <a href="#security">{t("Sicherheitsproblem?", "Security concern?")}</a></aside>
    <ul class="routes">{routes}</ul>
    <section><h2>{t("Was hilft bei der Fehlersuche?", "What helps us investigate?")}</h2>
    <p>{t("Eine kurze Beschreibung in deinen eigenen Worten genügt. Die GitHub-Formulare sind auf Englisch. Du kannst die Antworten auf Deutsch schreiben. Ein Beispiel für eine Meldung wäre „Nach Klick auf Wiedergabe dauert es im leeren Projekt zwei Sekunden, bis der Cursor läuft.“",
    "A short description in your own words is enough. For example, “In an empty project the cursor starts moving two seconds after I click Play.”")}</p>
    <ol><li>{t("Was wolltest du tun? Beschreibe die Klicks oder deine Frage an die KI, den letzten erfolgreichen Schritt und die genaue Fehlermeldung.", "What were you trying to do? Include clicks or the question you asked, the last successful step and the exact error.")}</li>
    <li>{t("Nenne die Cubase-Edition und alle Ziffern unter „Über Cubase“. Die Version von Cubase MCP findest du in der Begleit-App unter Updates. Ergänze System, Prozessortyp und KI-App.", "Include the edition and every digit shown in About Cubase. Find the Cubase MCP version under Updates in the companion. Add your OS, processor and AI app.")}</li>
    <li>{t("Ging es vor dem letzten Update? Tritt der Fehler auch im leeren Projekt auf? Falls ein Test deine Arbeit gefährdet, lass ihn aus.", "Did it work before the update? Does it happen in an empty project too? Skip any test that could put your work at risk.")}</li></ol>
    <p>{t("Das Feld „Diagnostic report“ ist optional. Wenn die Verbindung fehlt, lass es leer. Wenn du <code>diagnostics</code> verwenden kannst, prüfe den Originalbericht vor dem Einfügen. Die separate Verbindungsprüfung der Begleit-App liefert einen anderen Text.", "The Diagnostic report field is optional. Leave it empty if you cannot connect. If you can run <code>diagnostics</code>, review the original output before pasting. The companion connection check produces different text.")}</p>
    {link("diagnosis",t("Verbindung prüfen und Bericht finden","Check your connection and find the report"))}</section>
    <section id="security"><h2>{t("Sicherheitsproblem?", "Security concern?")}</h2>
    <p>{t("Veröffentliche keine technischen Details. Prüfe den privaten Meldeweg in den Sicherheitsrichtlinien. Ist das private Formular nicht verfügbar, bitte in einem Issue ausschließlich um einen vertraulichen Kontakt. Beschreibe dort keine Schwachstelle.",
       "Keep technical details private. Check the security policy for a private reporting channel. If GitHub’s private form is unavailable, open an issue asking only for a private contact. Do not describe the vulnerability there.")}</p>
    <a href="{repo}/security/policy">{t("Sicherheitsrichtlinien ansehen", "Read the security policy")} ↗</a></section></div>'''


def catalog():
    """Validate labels against both the released reference and the public MCP snapshot."""
    reference = (released / "docs/tools.md").read_text(encoding="utf-8")
    titles = dict(re.findall(r"^## (\w+)\n\n\*\*(.*?)\*\*", reference, re.M))
    # Patch releases can share an API baseline. Use the newest snapshot shipped with the tag.
    snapshots = (released / "tests/contracts").glob("v*.json")
    baseline = max(snapshots, key=lambda p: tuple(map(int, p.stem[1:].split("."))))
    public_names = set(json.loads(baseline.read_text()))
    skill_names = {p.parent.name for p in (released / ".agents/skills").glob("cubase-*/SKILL.md")}
    extra = {"debug_windows", "debug_event", "debug_runloop", "debug_inspect", "raw_request"}
    if not skill_names or set(titles) != public_names | extra or extra & public_names:
        raise ValueError("Check published tool and skill lists")
    groups = []
    seen = set()
    for line in (site / "catalog.txt").read_text(encoding="utf-8").splitlines():
        if line.startswith("@"):
            groups.append((t(*line[1:].split("|")), []))
            continue
        name, text = line.split(" ", 1)
        if name in seen:
            raise ValueError(f"Duplicate catalog item {name}")
        seen.add(name)
        de, _, en = text.partition("|")
        kind = "skill" if name in skill_names else "debug" if name in extra else "tool"
        if kind == "skill":
            href = f"{repo}/blob/v{version}/.agents/skills/{name}/SKILL.md"
            if not en:
                raise ValueError(f"Missing skill translation {name}")
        else:
            href = f"{docs}/tools.md#{name}"
            en = titles[name]
        description = escape(t(de, en))
        groups[-1][1].append((kind, f'<li id="{name}"><a href="{href}"><code>{name}</code></a><span>{description}</span></li>'))
    if seen != set(titles) | skill_names:
        raise ValueError(f"Review catalog differences {seen ^ (set(titles) | skill_names)}")
    labels_by_kind = {"tool": t("Werkzeuge", "Tools"), "skill": "Skills", "debug": "Debug"}
    sections = []
    for group, rows in groups:
        kind = rows[0][0]
        if {k for k,_ in rows} != {kind}:
            raise ValueError(group)
        warning_text = ""
        if kind == "debug":
            warning_text = '<p>' + t("Diese fünf zusätzlichen Werkzeuge sind standardmäßig deaktiviert. Für einen Fehlerbericht brauchst du keines davon.", "These five extra tools are disabled by default. You do not need them to report a problem.") + '</p>'
        sections.append(f'<section data-kind="{kind}"><h2>{escape(group)}</h2>{warning_text}<ul>{"".join(row for _,row in rows)}</ul></section>')
    intro = heading(f"Cubase MCP {version}",t("Werkzeuge und Skills","Tools and skills"),
                    t(f"{len(public_names)} Werkzeuge führen einzelne Aufgaben aus. Die {len(skill_names)} Skills sind Arbeitsanleitungen für deine KI-App. Ob sie verwendet werden, hängt von der App und ihrer Einrichtung ab.",
                      f"{len(public_names)} tools perform individual tasks. The {len(skill_names)} skills are working instructions for your AI assistant. Their use depends on the app and its setup."))
    example = t("Frag zum Beispiel „Probier zwei Basslinien zum Refrain aus.“ Der Skill <a href='#cubase-rhythm-section'>Rhythmusgruppe</a> beschreibt das Vorgehen. Mit <a href='#write_notes'>write_notes</a> kann die KI die Noten ins Projekt schreiben.",
                "Try asking “Can we try two bass lines under the chorus?” The <a href='#cubase-rhythm-section'>rhythm section skill</a> describes the process. The <a href='#write_notes'>write_notes</a> tool can put the notes into your project.")
    options = "".join(f'<option value="{k}">{v}</option>' for k,v in labels_by_kind.items())
    return f'''<div class="wrap catalog">{intro}<p>{example}</p>
    <p>{t("Die Namen führen zur englischen Dokumentation. Verfügbarkeit und Wirkung hängen von Edition, installierten Instrumenten, Berechtigungen und Cubase-Version ab. Expression Maps brauchen Pro. Omnivocal wird für das Gesangswerkzeug benötigt und ist unter Windows auf Arm in dieser Version nicht verfügbar.",
          "Names link to the documentation. Edition, installed instruments, permissions and Cubase version affect availability. Expression Maps require Pro. The singing tool needs Omnivocal, which is unavailable on Windows on Arm in this release.")}</p>
    {link("diagnosis#features",t("Was funktioniert bei mir?","What works on my system?"))}
    <form hidden role="search" id="filter"><label>{t("Suche","Search")}<input type="search" placeholder="{t("z. B. Bass, MIDI, Export", "e.g. bass, MIDI, export")}"></label>
    <label>{t("Bereich","Show")}<select><option value="">{t("Alle","All")}</option>{options}</select></label>
    <button type="reset">{t("Zurücksetzen","Reset")}</button><output aria-live="polite"></output></form>
    {"".join(sections)}</div>'''


def home():
    return f'''<section class="hero"><div class="wrap">
    <small>V{version} &nbsp; · &nbsp; {t("Kostenlos","Free")} &amp; Open Source</small>
    <h1>{t("Cubase per Chat<br><i>bedienen.</i>","Control Cubase<br><i>from a chat.</i>")}</h1>
    <p>{t("Eine Erweiterung für Cubase 16. Eine KI-App auf deinem Rechner kann Spuren lesen, Noten schreiben und den Mix verändern. Du entscheidest, welche Änderungen erlaubt sind.",
    "An extension for Cubase 16. A desktop AI app can read tracks, write notes and adjust your mix. You choose which changes to allow.")}</p>
    {warning()}
    <div class="downloads">{download("windows")}{download("mac")}</div>
    <div class="links"><a href="#systems">{t("Windows für Arm und Systemcheck","Windows on Arm & requirements")}</a>
    <a href="#setup">{t("Schon installiert?","Already installed?")}</a></div>
    <div id="follow" hidden role="status"><a></a></div></div></section>
    <div class="wrap">
    <section class="line" id="systems"><div><small>{t("Vor dem Start","Before you start")}</small>
    <h2>{t("Passt es zu deinem Studio?","Will it work in your studio?")}</h2></div>
    <div><p>{t("<b>Cubase 16</b> Pro, Artist oder Elements und eine KI-App wie ChatGPT Desktop oder Claude Desktop auf demselben Computer. Im Browser oder auf dem Handy funktioniert die Verbindung nicht. Für die KI-App können eigene Kosten anfallen.",
    "<b>Cubase 16</b> Pro, Artist or Elements and a desktop AI app such as ChatGPT or Claude on the same computer. A browser or phone cannot connect. Your AI app may have its own fees.")}</p>
    {faq(t("Windows 11 oder Windows auf Arm?","Windows 11 or Windows on Arm?"), t("Öffne Einstellungen → System → Info. Steht bei Systemtyp „x64“, nimm den Windows-Download oben. Für die native Arm-Version von Cubase auf einem Arm-PC nimm dieses Paket.", "Open Settings → System → About. For x64, use the Windows download above. For native Arm Cubase on an Arm PC, use this installer.") + download("arm"), "arm")}
    {faq(t("Welchen Mac brauche ich?","Which Mac do I need?"),t("macOS 15 oder neuer und einen Mac mit Apple-Chip. Prüfe im Apple-Menü unter „Über diesen Mac“ das Feld „Chip“. Intel-Macs und Cubase unter Rosetta werden nicht unterstützt.", "macOS 15 or newer and a Mac with Apple silicon. Look for Chip under Apple menu → About This Mac. Intel Macs and running Cubase with Rosetta are unsupported."))}
    {faq(t("Welche Cubase-Versionen gehen?","Which versions of Cubase work?"),t("Cubase 16 ist die empfohlene Version. Es gelten die Grenzen deiner Edition. Expression Maps brauchen Pro. Cubase 15 ist experimentell und wird vom Windows-Setup übersprungen.", "Use Cubase 16. Your edition’s limits still apply. Expression Maps require Pro. Cubase 15 support is experimental and the Windows installer skips it.") + f' <a href="{docs}/compatibility.md">{t("Details","Details")}</a>')}
    </div></section>
    <section id="setup" class="line"><div><small>{t("Einrichten","Setup")}</small>
    <h2>{t("Vom Download zum ersten Chat","From download to first chat")}</h2>
    <p>{t("Speichere deine Arbeit und beende Cubase. Wähle die Anleitung für deinen Rechner.", "Save your work and quit Cubase. Choose your computer to get started.")}</p>
    {link("windows",t("Windows einrichten","Set up Windows"))} {link("mac",t("Mac einrichten","Set up Mac"))}</div>
    <div class="studio-panel"><img src="{companion_image('menu-dark')}" alt="{t('Menü mit Pause und letzten Änderungen', 'Menu with pause and recent edits')}" loading="lazy"></div></section>
    <section class="line"><div><small>{t("Ausprobieren","Try it")}</small><h2>{t("Frag dein Projekt.","Ask your project.")}</h2>
    {link("ideas",t("Musikalische Beispiele","Musical examples"))}</div>
    <div>{first_prompt()}<p>{t("Vergleiche die Antwort mit dem Projektnamen und der Tempoanzeige bei Takt 1.", "Check the answer against your project name and the tempo at bar 1.")}</p></div></section></div>'''


def first_prompt():
    return prompt("Lies in Cubase nach, welches Projekt geöffnet ist und welches Tempo am Anfang eingestellt ist. Ändere nichts.",
                  "Check Cubase for the name of the open project and its starting tempo. Leave everything unchanged.")


def step(number, title, body, picture):
    return f'<section class="line" id="step-{number}"><div><small>{number:02} / 04</small><h2>{title}</h2>{body}</div>{picture}</section>'


def setup(mac):
    system = "macOS" if mac else "Windows"
    other = "windows" if mac else "mac"
    opening = heading(system,t("Cubase MCP einrichten","Set up Cubase MCP"),
                      t("Speichere deine Arbeit und beende Cubase vollständig.", "Save your work and quit Cubase completely."))
    installer = t(
        "Öffne das Paket und bestätige die Administratorfreigabe. Behalte die Begleit-App. Wenn du nur eine KI-App verbinden möchtest, lass unter „Anpassen“ die Option für alle Assistenten aus. Öffne anschließend „Cubase MCP“ im Ordner Programme.",
        "Open the package and approve the administrator prompt. Keep the companion. To connect just one AI app, leave the option for all assistants unchecked under Customize. Open Cubase MCP in Applications.") if mac else t(
                  "Starte die heruntergeladene Setup-Datei. Der Herausgeber ist Mayflower GmbH. Wähle deine erkannte KI-App und die Begleit-App aus. Starte Cubase MCP über das Startmenü. Das Symbol findest du unten bei der Uhr, eventuell hinter dem kleinen Pfeil.",
                  "Run the downloaded installer. The publisher is Mayflower GmbH. Select your detected AI app and the companion. Open Cubase MCP from Start and find its icon near the clock, possibly under the small arrow.")
    options = download("mac" if mac else "windows") + ("" if mac else download("arm"))
    first = shot(companion_image("setup"),t("Einrichtung der Mac-App", "Mac setup window"),"macOS") if mac else f'''<div class="choice">
    <h3>{t("Welches Paket?","Which installer?")}</h3>
    <p>{t("Unter Einstellungen → System → Info steht der Systemtyp. Für Intel und AMD nimm Windows 11. Die Arm-Version ist für natives Cubase auf Arm.", "Find System type in Settings → System → About. Pick Windows 11 for Intel or AMD. Use the Arm installer for native Cubase on Arm.")}</p>{options}</div>'''
    privacy = t("Öffne in der Begleit-App <b>Einstellungen → Berechtigungen</b>. Wähle für den ersten Test <b>Nur zuhören</b>. Mit „Pause“ stoppst du den Zugriff. Prüfe auch die Rechte einzelner Assistenten.",
                "In the companion open <b>Settings → Permissions</b>. Select <b>Only listen</b> for the first check. Use Pause to stop access. Check individual assistant permissions too.")
    if mac:
        privacy = t("Wähle unter <b>Einstellungen → Berechtigungen</b> zuerst <b>Nur lesen</b>. Prüfe auch die Einzelrechte. Klicke unter <b>Assistenten</b> neben deiner App auf <b>Verbinden</b>. Codex und ChatGPT teilen sich eine Verbindung.",
                    "Under <b>Settings → Permissions</b> start with <b>Read only</b>. Check individual rights too. Under <b>Assistants</b> click <b>Connect</b> next to your app. Codex and ChatGPT share a connection.")
    perm = t("permissions-mac-de.png", "permissions.png") if mac else f"permissions-windows-{language}.png"
    puzzle = t("Starte Cubase und öffne ein leeres Projekt. Blende oben rechts die rechte Zone ein. Klicke dort ganz rechts auf das <b>Puzzle-Symbol</b> und dann auf <b>+ Erweiterung hinzufügen</b>. Wähle <b>Cubase MCP</b>. Ist es schon aktiv, geht es direkt weiter.",
               "Start Cubase and open an empty project. Show the right zone using the top right toolbar. Select the <b>puzzle icon</b> on the far right, then <b>+ Add Extension</b> and <b>Cubase MCP</b>. Skip this if already active.")
    shots = '<div class="zones">' + ''.join(shot(f + ".jpg", alt, label, f) for f, alt, label in [
        ("project", t("Puzzle-Symbol am rechten Rand", "Puzzle icon on the far right"),t("1 · Rechte Zone und Puzzle-Symbol","1 · Right zone and puzzle icon")),
        ("extensions", t("Pluszeichen bei Erweiterung hinzufügen","Plus button next to Add Extension"),t("2 · Erweiterung hinzufügen","2 · Add Extension (German interface)"))]) + '</div>'
    editor = ""
    if mac:
        editor = f"""<section class="line" id="editor"><div><small>macOS · Cubase MCP</small>
        <h2>{t("Die KI direkt in Cubase steuern","Control AI access inside Cubase")}</h2>
        <p>{t("In der rechten Zone siehst du den Projektnamen und den zuletzt aktiven Assistenten. Der Pfeil neben Cubase MCP öffnet ein eigenes Fenster. Schließe es, um zur rechten Zone zurückzukehren.",
              "The right zone shows the project name and the last active assistant. Use the arrow next to Cubase MCP to open a separate window. Close it to return to the right zone.")}</p>
        <p>{t("Mit <b>KI pausieren</b> stoppst du die Arbeit aller Assistenten in allen Projekten. Bereits gemachte Änderungen bleiben erhalten. Unter <b>Standardzugriff</b> legst du die allgemeinen Rechte fest. Einzelrechte können abweichen.",
              "<b>Pause AI</b> stops assistants across all projects. Previous edits stay in place. <b>Default access</b> sets the general permissions. Individual permissions can differ.")}</p>
        <p>{t("Über <b>Einstellungen …</b> erreichst du die Assistenten, über <b>Fehlersuche …</b> den Verbindungstest. Du kannst beides auch über die Begleit-App in der Menüleiste öffnen.",
              "<b>Settings…</b> opens the assistant list and <b>Troubleshooting…</b> opens the connection checks. You can also reach both from the menu bar companion.")}</p>
        <a href="cubase-zone.jpg" target="_blank" rel="noopener">{t("Ganzes Projektfenster ansehen","View the full project window")} ↗</a></div>
        {shot("cubase-editor.jpg", t("Cubase MCP mit Serverstatus, Projekt, KI-Pause und Standardzugriff","Floating Cubase MCP editor showing server status, project, pause and default permissions"),
              t("Cubase Pro auf dem Mac · Vollzugriff ist hier ein Beispiel. Starte mit „Nur lesen“.","Cubase Pro on Mac in German · Full access is shown as an example. Start with Read only."), "live-editor")}</section>"""
    verify = t("Beende deine KI-App vollständig, öffne sie wieder und beginne einen <b>neuen Chat</b>. Füge den Text ein. Stimmen Name und Anfangstempo? Dann steht die Verbindung. Auch ein leeres Projekt funktioniert.",
               "Quit and reopen your desktop AI app. Start a <b>new chat</b> and paste the question. If the project name and starting tempo match, you’re connected. An empty project works too.")
    return f'''<div class="wrap">{opening}<a href="{page(other)}">{t("Zur Anleitung für","Switch to")} {other.title()} →</a>
    {warning()}
    {step(1,t("Installieren","Install"), f'<p>{installer}</p>' + (options if mac else ""), first)}
    {step(2,t("Zugriff wählen","Choose access"), f'<p>{privacy}</p>', shot(perm, t("Die Zugriffsmodi in der Begleit-App", "Companion app permission modes"),system + t(" · Beispielansicht", " · Example settings")))}
    {step(3,t("In Cubase aktivieren","Enable in Cubase"), f'<p>{puzzle}</p>' + link("help#activate",t("Das Symbol fehlt","Missing the icon?")),shots)}
    {editor}
    {step(4,t("Verbindung prüfen","Check the connection"), f'<p>{verify}</p>' + link("ideas",t("Erste Ideen testen","Try some ideas")), "<div>"+first_prompt()+link("help#connect",t("Keine Verbindung?","No connection?"))+"</div>")}
    </div>'''

def ideas():
    tasks = [
        (t("Arrangement lesen", "Explore your arrangement"),
         t("Öffne einen Song mit Markern. Leserechte reichen. Vergleiche die Antwort mit der Markerspur.", "Open a song with markers. Read access is enough. Compare the answer with the marker track."),
         prompt("Welche Songteile sind markiert? Gib mir ihre Namen und Starttakte. Ändere nichts.", "Which sections have markers? List their names and starting bars. Leave everything unchanged.")),
        (t("Pegel prüfen","Check levels"),
         t("Wähle einen Song mit Musik in Takt 9 bis 16. Auch das geht mit Leserechten. Du erhältst eine Messung des Exports.", "Use a song with audio in bars 9 through 16. Read access is enough. You’ll get a measurement of the exported section."),
         prompt("Rendere Takt 9 bis einschließlich 16 und prüfe auf Übersteuerung. Lass den Mix unverändert.", "Render bars 9 through 16 and check the result for clipping. Leave the mix unchanged.")),
        (t("Eine Melodie ausprobieren", "Try a melody"),
         t("Nimm ein Testprojekt. Lade einen Klavierklang auf eine leere Instrumentenspur „Piano“. Wähle in den Berechtigungen den Modus zum Mitarbeiten. Spiele den neuen Part ab. Zum Aufräumen verwende den zweiten Text.", "Use a test project. Load a piano sound on an empty instrument track called Piano. Allow changes with a way back. Play the part, then use the second prompt to clean up."),
         prompt("Schreibe ab Takt 1 zwei Takte mit einer kleinen Melodie in C-Dur auf die Spur Piano. Ändere sonst nichts.", "Write a two-bar melody in C major on the Piano track starting at bar 1. Leave everything else alone.") +
         prompt("Nimm nur die gerade eingefügte Melodie zurück.", "Take back just the melody you added."))]
    intro = heading(t("Ausprobieren","Try it"),t("Drei Ideen für deine Session","Three ideas for your session"),
                    t("Kopiere den passenden Text in einen neuen Chat. Speichere deinen Song, bevor du Änderungen erlaubst.", "Copy a prompt into a new chat. Save your song before allowing edits."))
    blocks = "".join(f'<section class="line"><div><small>0{i}</small><h2>{a}</h2><p>{b}</p></div><div>{c}</div></section>'
                     for i, (a, b, c) in enumerate(tasks, 1))
    return f'''<div class="wrap">{intro}{blocks}
    <section class="line"><div><small>A / B</small><h2>{t("Was klingt besser?","Which sounds better?")}</h2>
    <p>{t("Bitte deine KI um einen Blindvergleich. Öffne die bereitgestellten Takes in der Begleit-App, wechsle beim Hören und wähle deinen Favoriten.", "Ask your assistant for a blind comparison. Open the takes in the companion, switch between them and choose your favorite.")}</p>
    {link('help#undo',t("Änderungen zurücknehmen","Taking back edits"))}</div>
    {shot(companion_image("listen"), t("Hörvergleich in der Begleit-App", "Listening comparison in the companion"), "macOS")}</section></div>'''


def help_page():
    sections = [
        ("connect", t("Die KI kennt mein Projekt nicht","My assistant can’t see the project"),
         t("Öffne ein Projekt in Cubase. Prüfe, ob das Projekt-Plug-in aktiv ist. Öffne in der Begleit-App Einstellungen → Assistenten. Nutze dort die Schaltfläche zum Verbinden, falls die Verbindung fehlt. Beende die KI-App, öffne sie neu und beginne einen neuen Chat. Unterwegs im Handy-Browser funktioniert nur diese Anleitung.",
           "Open a Cubase project and check that the project extension is active. Open Settings → Assistants in the companion. Use the connection button if disconnected. Quit and reopen your desktop assistant, then start a new chat. You can read this guide on a phone, but the assistant needs to run on your computer.") +
         shot(companion_image("assistants"), t("Verbindungen der Assistenten am Mac", "Assistant connections on Mac"), "macOS") +
         f'<a href="{docs}/clients.md">{t("Anleitungen für einzelne Apps", "App-specific guides")}</a>'),
        ("activate", t("Ich finde das Puzzle-Symbol nicht","I can’t find the puzzle icon"),
         t("Öffne das Projektfenster und blende die rechte Zone oben rechts ein. Ganz rechts neben den anderen Reitern liegt das Puzzle-Symbol. Die Erweiterung gehört ins Projektfenster. In der Liste der Insert-Effekte taucht sie nicht auf.", "Open the project window and show the right zone from the toolbar at the upper right. The puzzle is the last tab on the right. Look in the project window, outside the insert effects list.") +
         link("windows#step-3","Windows") + link("mac#step-3","Mac")),
        ("old-name", t("Warum steht dort noch „Flow MCP Bridge“?", "Why do I still see “Flow MCP Bridge”?"),
         t("Cubase kann den früheren Namen gespeichert haben. Beende Cubase vollständig. Öffne auf dem Mac in der Begleit-App <b>Einstellungen → Fehlersuche → Anzeigenamen prüfen</b>. Starte Cubase erneut. Alternativ führe den Installer bei geschlossenem Cubase noch einmal aus. Die Korrektur legt vor jeder Änderung eine Sicherung an.",
           "Cubase may have remembered the old name. Quit Cubase. On Mac open <b>Settings → Troubleshooting → Check display name</b> in the companion and restart Cubase. You can also rerun the installer with Cubase closed. The repair saves a backup before each change.")),
        ("missing",t("Cubase MCP fehlt in der Liste","Cubase MCP is missing from the list"),
         t("Beende Cubase vollständig und starte es erneut. Ist die Erweiterung bereits aktiv? Prüfe sonst, ob du das passende Paket für Cubase 16 installiert hast. Am Mac muss Cubase ohne Rosetta laufen.", "Quit Cubase completely and restart. Is the extension already active? Otherwise check you installed the right package for Cubase 16. On Mac, run Cubase without Rosetta.")),
        ("audio",t("Ich sehe Noten, höre aber nichts","I see notes but hear nothing"),
         t("Prüfe, ob ein Instrument mit einem Klang geladen ist. Eine MIDI-Spur allein erzeugt keinen Ton. Hebe eine versehentliche Stummschaltung auf und warte, bis die Samples geladen sind.", "Check that an instrument and sound are loaded. MIDI needs a sound source. Check mute and let the samples finish loading.")),
        ("wait",t("Der Assistent wartet oder darf nichts ändern","The assistant stalls or can’t edit"),
         t("Sieh nach, ob Cubase auf einen Dialog hinter einem Plug-in wartet. Prüfe dann Pause und Berechtigungen. Für reine Abfragen reichen Leserechte. Bei doppelten Werkzeugen prüfe, ob die App zweimal verbunden wurde.", "Check for a Cubase dialog behind a plug-in window. Then check Pause and Permissions. Read access is enough for reading. If every tool appears twice, check for duplicate connections.")),
        ("undo",t("Wie nehme ich eine Änderung zurück?","How do I take an edit back?"),
         t("Öffne die letzten Änderungen in der Begleit-App. Wähle den passenden Eintrag und prüfe die Vorschau zum Zurücknehmen. Speichere vor größeren Eingriffen eine Projektkopie. Überschriebene Dateien oder Einstellungen entfernter Plug-ins lassen sich unter Umständen nicht retten.", "Open recent changes in the companion. Select an edit and review the recovery preview. Save a project copy before large changes. Overwritten files and settings of removed plug-ins may be lost.") + shot(companion_image("revert"), t("Vorschau der Wiederherstellung","Recovery preview"),"macOS")),
        ("privacy", t("Wer kann auf meine Musik zugreifen?","Who can access my music?"),
         t("Die Verbindung zu Cubase läuft auf deinem Rechner. Neue Installationen starten im Assistenzmodus. Beim Update bleiben bestehende Berechtigungen erhalten. Prüfe die Berechtigungen und nutze anfangs nur Leserechte. Bei pausiertem Zugriff bleiben Status und Diagnose verfügbar. Was deine KI-App an ihren Anbieter sendet, hängt von der App und deinen Einstellungen ab. Kläre vorab, ob du fremde Aufnahmen verwenden darfst.", "The connection to Cubase runs on your computer. New installations start in assist mode. Updates keep your existing permissions. Start with read-only permissions. Pause stops editing, while diagnostics remain available. What your AI app sends to its provider depends on that app and your settings. Check before using other people’s recordings.") + f' <a href="{docs}/permissions.md">Details</a>'),
        ("update", t("Wie aktualisiere oder entferne ich Cubase MCP?","How do I update or uninstall?"),
         t("Schließe Cubase. Für ein Update installierst du das neuere Paket. Die Einstellungen bleiben erhalten. Zum Entfernen unter Windows öffne Einstellungen → Apps → Installierte Apps → Cubase MCP. Beim Mac-Paket ist zur Entfernung ein Terminal-Befehl nötig.",
           "Quit Cubase and install the new package to update. Your settings are retained. To uninstall on Windows go to Settings → Apps → Installed apps → Cubase MCP. Removing the Mac package requires a Terminal command.") + f' <a href="{docs}/install.md#update-and-uninstall">{t("Anleitung","Instructions")}</a>')]
    head = heading(t("Hilfe","Help"), t("Wo hakt es?","What’s going wrong?"),
                   t("Wähle aus, was du siehst. In der Begleit-App kannst du unter Einstellungen auch die Verbindung prüfen.", "Choose what you see. You can also check your connection in the companion settings."))
    return f'''<div class="wrap short">{head}{link("diagnosis",t("Diagnose und bekannte Probleme","Diagnostics and known issues"))}{link("report",t("Fehler auf GitHub melden","Report a problem on GitHub"))}{"".join(faq(a,b,k) for k,a,b in sections)}
    <section><h2>{t("Noch Fragen?","Still stuck?")}</h2>
    <p>{t("Nenne dein System, die Cubase-Version, die KI-App und den letzten Schritt, der geklappt hat. GitHub ist öffentlich. Lass private Namen und Projektdaten weg.", "Include your system, Cubase version, assistant and last working step. GitHub is public. Omit private names and project data.")}</p>
    {link("report",t("Zum passenden Formular","Find the right form"))}</section></div>'''


def render(key, title, content):
    switch = t("EN", "DE")
    links = "".join(f'<a href="{page(k)}" ' + ('aria-current="page"' if k == key else '') + f'>{v}</a>'
                    for k,v in labels.items() if k not in ("windows", "mac", "report"))
    links = links.replace("</a>", '</a><a href="' + page("index") + '#setup">' + t("Einrichten", "Setup") + '</a>', 1)
    return f'''<!doctype html>
<html lang="{language}">
<head>
<meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>{title} · Cubase MCP</title>
<meta name="description" content="{t("Kostenloser Download, Einrichtung und erste musikalische Ideen mit deinem KI-Assistenten in Cubase 16 für Mac und Windows.", "Free download, setup and musical ideas with your desktop AI assistant in Cubase 16 on Windows and Mac.")}">
<link rel="icon" href="mark.svg"><link rel="stylesheet" href="style.css">
<link rel="alternate" hreflang="{switch.lower()}" href="{page(key,True)}">
<link rel="alternate" hreflang="x-default" href="{key}.html">
<script src="guide.js" defer></script></head>
<body><a class="skip" href="#content">{t("Zum Inhalt","Skip to content")}</a>
<header><div class="wrap bar"><a class="brand" href="{page('index')}"><img src="mark.svg" width="36" height="36" alt="">Cubase MCP</a>
<nav>{links}</nav><a class="report" href="{page('report')}">{labels['report']} ↗</a><a class="lang" href="{page(key,True)}" lang="{switch.lower()}" aria-label="{t("English","Deutsch")}">{switch}</a></div></header>
<main id="content">{content}</main><footer><div class="wrap">
<p>Cubase MCP · {t("Unabhängiges Open-Source-Projekt. Kein Produkt von Steinberg.","Independent open-source project. Not a Steinberg product.")}</p>
<a href="{page("diagnosis")}">{labels["diagnosis"]}</a><a href="{page("report")}">{labels["report"]}</a>
<a href="{page("help")}#privacy">{t("Zugriff & Datenschutz","Access & privacy")}</a>
<a href="{repo}/releases/tag/v{version}">Version {version}</a><a href="{repo}">GitHub ↗</a>
</div></footer></body></html>'''


def moved(target):
    """Keep links to the former English addresses working, including their section."""
    return f'''<!doctype html>
<html lang="en"><head><meta charset="utf-8"><title>Cubase MCP</title>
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
for language in ("de", "en"):
    labels = {"index": "Download", "windows": "Windows", "mac": "Mac",
              "ideas": t("Ideen","Ideas"), "catalog": t("Tools & Skills","Tools & Skills"),
              "help": t("Hilfe","Help"), "diagnosis": t("Diagnose","Diagnostics"),
              "report": t("Fehler melden","Report a bug")}
    for slug, body in zip(labels, (home(), setup(False), setup(True), ideas(), catalog(), help_page(), diagnosis(), report()), strict=True):
        html = render(slug, labels[slug], body)
        filename = page(slug)
        (public / filename).write_text(html, encoding="utf-8")
        pages[filename] = Links()
        pages[filename].feed(html)
        if language == "en":
            (public / f"{slug}-en.html").write_text(moved(filename), encoding="utf-8")
for filename, tree in pages.items():
    for url in tree.destinations:
        if url == repo or url.startswith(repo + "/"):
            continue
        path, _, fragment = url.partition("#")
        path = path or filename
        if not (public / path).is_file() or (fragment and fragment not in pages[path].ids):
            raise ValueError(f"{filename} contains a broken link to {url}")
print(f"Verified {len(pages)} pages with complete catalogs and {len(files)} published installers")
