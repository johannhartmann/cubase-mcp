# SPDX-License-Identifier: Apache-2.0
"""Build a self-contained bilingual guide from a reviewed release and its UI captures."""
from html import escape
from html.parser import HTMLParser
import json
from pathlib import Path
import shutil

site = Path("site")
inputs = Path("build/guide")
public = Path("build/public")
public.mkdir(exist_ok=True, parents=True)
images = Path("docs/images")
repo = "https://github.com/johannhartmann/cubase-mcp"
version = "1.0.4"
docs = f"{repo}/blob/v{version}/docs"
release = json.loads((inputs / "release.json").read_text())
if release["tagName"] != "v" + version or release["isDraft"] or release["isPrerelease"]:
    raise ValueError("Check guide against the public release")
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
shutil.copy(images / "logo/E4.svg", public / "mark.svg")
for lang in ("de", "en"):
    shutil.copy(inputs / f"permissions-windows-{lang}.png", public)


def t(de, en):
    return de if language == "de" else en


def page(key, other=False):
    en = (language == "en") != other
    return key + ("-en" if en else "") + ".html"


def prompt(de, en):
    return f'''<div class="prompt"><p>{escape(t(de, en))}</p><button hidden type="button" aria-live="polite">
    {t("Text kopieren", "Copy prompt")}</button></div>'''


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
    return f'''<a href="{assets[files[os]]['url']}" class="download {os}" data-next="{page('mac' if os == 'mac' else 'windows')}">
    <svg width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2">{icon}</svg>
    <span>{t("Für", "Get for")} {name}<em>{caption} · {t(size.replace(".", ","), size)} MB</em></span></a>'''


def home():
    return f'''<section class="hero"><div class="wrap">
    <small>V{version} &nbsp; · &nbsp; {t("Kostenlos","Free")} &amp; Open Source</small>
    <h1>{t("Dein KI-Assistent.<br><i>Direkt in Cubase.</i>","Your AI assistant.<br><i>Right in Cubase.</i>")}</h1>
    <p>{t("Probier eine zweite Basslinie aus, vergleiche zwei Takes oder frag, warum die Stimme im Refrain untergeht. Deine KI-App arbeitet direkt im offenen Projekt.",
    "Try a different bass line, compare two takes or ask why your vocal gets lost in the chorus. Your AI app works in your open project.")}</p>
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
    <div class="studio-panel"><img src="menu-dark.png" alt="{t('Menü mit Pause und letzten Änderungen', 'Menu with pause and recent edits')}" loading="lazy"></div></section>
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
    installer = t("Öffne das heruntergeladene Paket per Doppelklick. macOS fragt nach der Administratorfreigabe. Lass die Begleit-App und die Verbindung zu deinen installierten Assistenten ausgewählt. Öffne anschließend „Cubase MCP“ in Programme. Oben in der Menüleiste erscheint das App-Symbol.",
                  "Double-click the package. Approve the Mac administrator prompt. Keep the companion and assistant connections selected. Open Cubase MCP in Applications and look for its icon in the menu bar.") if mac else t(
                  "Starte die heruntergeladene Setup-Datei. Der Herausgeber ist Mayflower GmbH. Wähle deine erkannte KI-App und die Begleit-App aus. Starte Cubase MCP über das Startmenü. Das Symbol findest du unten bei der Uhr, eventuell hinter dem kleinen Pfeil.",
                  "Run the downloaded installer. The publisher is Mayflower GmbH. Select your detected AI app and the companion. Open Cubase MCP from Start and find its icon near the clock, possibly under the small arrow.")
    options = download("mac" if mac else "windows") + ("" if mac else download("arm"))
    first = shot("setup.png",t("Einrichtung der Mac-App", "Mac setup window"),"macOS") if mac else f'''<div class="choice">
    <h3>{t("Welches Paket?","Which installer?")}</h3>
    <p>{t("Unter Einstellungen → System → Info steht der Systemtyp. Für Intel und AMD nimm Windows 11. Die Arm-Version ist für natives Cubase auf Arm.", "Find System type in Settings → System → About. Pick Windows 11 for Intel or AMD. Use the Arm installer for native Cubase on Arm.")}</p>{options}</div>'''
    privacy = t("Öffne in der Begleit-App <b>Einstellungen → Berechtigungen</b>. Wähle für den ersten Test <b>Nur zuhören</b>. Mit „Pause“ stoppst du den Zugriff. Prüfe auch die Rechte einzelner Assistenten.",
                "In the companion open <b>Settings → Permissions</b>. Select <b>Only listen</b> for the first check. Use Pause to stop access. Check individual assistant permissions too.")
    perm = t("permissions-mac-de.png", "permissions.png") if mac else f"permissions-windows-{language}.png"
    puzzle = t("Starte Cubase und öffne ein leeres Projekt. Blende oben rechts die rechte Zone ein. Klicke dort ganz rechts auf das <b>Puzzle-Symbol</b> und dann auf <b>+ Erweiterung hinzufügen</b>. Wähle <b>Cubase MCP</b>. Ist es schon aktiv, geht es direkt weiter.",
               "Start Cubase and open an empty project. Show the right zone using the top right toolbar. Select the <b>puzzle icon</b> on the far right, then <b>+ Add Extension</b> and <b>Cubase MCP</b>. Skip this if already active.")
    shots = '<div class="zones">' + ''.join(shot(f + ".jpg", alt, label, f) for f, alt, label in [
        ("project", t("Puzzle-Symbol am rechten Rand", "Puzzle icon on the far right"),t("1 · Rechte Zone und Puzzle-Symbol","1 · Right zone and puzzle icon")),
        ("extensions", t("Pluszeichen bei Erweiterung hinzufügen","Plus button next to Add Extension"),t("2 · Erweiterung hinzufügen","2 · Add Extension (German interface)"))]) + '</div>'
    verify = t("Beende deine KI-App vollständig, öffne sie wieder und beginne einen <b>neuen Chat</b>. Füge den Text ein. Stimmen Name und Anfangstempo? Dann steht die Verbindung. Auch ein leeres Projekt funktioniert.",
               "Quit and reopen your desktop AI app. Start a <b>new chat</b> and paste the question. If the project name and starting tempo match, you’re connected. An empty project works too.")
    return f'''<div class="wrap">{opening}<a href="{page(other)}">{t("Zur Anleitung für","Switch to")} {other.title()} →</a>
    {step(1,t("Installieren","Install"), f'<p>{installer}</p>' + (options if mac else ""), first)}
    {step(2,t("Zugriff wählen","Choose access"), f'<p>{privacy}</p>', shot(perm, t("Die Zugriffsmodi in der Begleit-App", "Companion app permission modes"),system + t(" · Beispielansicht", " · Example settings")))}
    {step(3,t("In Cubase aktivieren","Enable in Cubase"), f'<p>{puzzle}</p>' + link("help#activate",t("Das Symbol fehlt","Missing the icon?")),shots)}
    {step(4,t("Verbindung prüfen","Check the connection"), f'<p>{verify}</p>' + link("ideas",t("Erste Ideen testen","Try some ideas")), "<div>"+first_prompt()+link("help#connect",t("Keine Verbindung?","No connection?"))+"</div>")}
    </div>'''

def ideas():
    tasks = [
        (t("Arrangement lesen", "Explore your arrangement"),
         t("Öffne einen Song mit Markern. „Nur zuhören“ reicht. Vergleiche die Antwort mit der Markerspur.", "Open a song with markers. Only listen is enough. Compare the answer with the marker track."),
         prompt("Welche Songteile sind markiert? Gib mir ihre Namen und Starttakte. Ändere nichts.", "Which sections have markers? List their names and starting bars. Leave everything unchanged.")),
        (t("Pegel prüfen","Check levels"),
         t("Wähle einen Song mit Musik in Takt 9 bis 16. Auch das geht mit „Nur zuhören“. Du erhältst eine Messung des Exports.", "Use a song with audio in bars 9 through 16. Only listen is enough. You’ll get a measurement of the exported section."),
         prompt("Rendere Takt 9 bis einschließlich 16 und prüfe auf Übersteuerung. Lass den Mix unverändert.", "Render bars 9 through 16 and check the result for clipping. Leave the mix unchanged.")),
        (t("Eine Melodie ausprobieren", "Try a melody"),
         t("Nimm ein Testprojekt. Lade einen Klavierklang auf eine leere Instrumentenspur „Piano“. Wähle in den Berechtigungen „Ändern mit Rückweg“. Spiele den neuen Part ab. Zum Aufräumen verwende den zweiten Text.", "Use a test project. Load a piano sound on an empty instrument track called Piano. Allow changes with a way back. Play the part, then use the second prompt to clean up."),
         prompt("Schreibe ab Takt 1 zwei Takte mit einer kleinen Melodie in C-Dur auf die Spur Piano. Ändere sonst nichts.", "Write a two-bar melody in C major on the Piano track starting at bar 1. Leave everything else alone.") +
         prompt("Nimm nur die gerade eingefügte Melodie zurück.", "Take back just the melody you added."))]
    intro = heading(t("Ausprobieren","Try it"),t("Drei Ideen für deine Session","Three ideas for your session"),
                    t("Kopiere den passenden Text in einen neuen Chat. Speichere deinen Song, bevor du Änderungen erlaubst.", "Copy a prompt into a new chat. Save your song before allowing edits."))
    blocks = "".join(f'<section class="line"><div><small>0{i}</small><h2>{a}</h2><p>{b}</p></div><div>{c}</div></section>'
                     for i, (a, b, c) in enumerate(tasks, 1))
    return f'''<div class="wrap">{intro}{blocks}
    <section class="line"><div><small>A / B</small><h2>{t("Was klingt besser?","Which sounds better?")}</h2>
    <p>{t("Öffne bei einem Hörvergleich in der Begleit-App die Versionen vor und nach der Änderung. Gleiche die Lautstärke an, wechsle beim Hören und entscheide dann, was bleibt.", "When a comparison is ready in the companion, open the before and after takes. Match loudness and switch between them before deciding what to keep.")}</p>
    {link('help#undo',t("Änderungen zurücknehmen","Taking back edits"))}</div>
    {shot("listen.png", t("Vorher-Nachher-Vergleich bei gleicher Lautstärke", "Before and after comparison at matched loudness"), "macOS")}</section></div>'''


def help_page():
    sections = [
        ("connect", t("Die KI kennt mein Projekt nicht","My assistant can’t see the project"),
         t("Öffne ein Projekt in Cubase. Prüfe, ob das Projekt-Plug-in aktiv ist. Öffne in der Begleit-App Einstellungen → Assistenten. Falls die Verbindung fehlt, wähle „Alle verbinden“. Beende die KI-App, öffne sie neu und beginne einen neuen Chat. Unterwegs im Handy-Browser funktioniert nur diese Anleitung.",
           "Open a Cubase project and check that the project extension is active. Open Settings → Assistants in the companion. Choose Connect all if disconnected. Quit and reopen your desktop assistant, then start a new chat. You can read this guide on a phone, but the assistant needs to run on your computer.") +
         shot("assistants.png", t("Verbindungen der Assistenten am Mac", "Assistant connections on Mac"), "macOS") +
         f'<a href="{docs}/clients.md">{t("Anleitungen für einzelne Apps", "App-specific guides")}</a>'),
        ("activate", t("Ich finde das Puzzle-Symbol nicht","I can’t find the puzzle icon"),
         t("Öffne das Projektfenster und blende die rechte Zone oben rechts ein. Ganz rechts neben den anderen Reitern liegt das Puzzle-Symbol. Die Erweiterung gehört ins Projektfenster. In der Liste der Insert-Effekte taucht sie nicht auf.", "Open the project window and show the right zone from the toolbar at the upper right. The puzzle is the last tab on the right. Look in the project window, outside the insert effects list.") +
         link("windows#step-3","Windows") + link("mac#step-3","Mac")),
        ("missing",t("Cubase MCP fehlt in der Liste","Cubase MCP is missing from the list"),
         t("Beende Cubase vollständig und starte es erneut. Ist die Erweiterung bereits aktiv? Prüfe sonst, ob du das passende Paket für Cubase 16 installiert hast. Am Mac muss Cubase ohne Rosetta laufen.", "Quit Cubase completely and restart. Is the extension already active? Otherwise check you installed the right package for Cubase 16. On Mac, run Cubase without Rosetta.")),
        ("audio",t("Ich sehe Noten, höre aber nichts","I see notes but hear nothing"),
         t("Prüfe, ob ein Instrument mit einem Klang geladen ist. Eine MIDI-Spur allein erzeugt keinen Ton. Hebe eine versehentliche Stummschaltung auf und warte, bis die Samples geladen sind.", "Check that an instrument and sound are loaded. MIDI needs a sound source. Check mute and let the samples finish loading.")),
        ("wait",t("Der Assistent wartet oder darf nichts ändern","The assistant stalls or can’t edit"),
         t("Sieh nach, ob Cubase auf einen Dialog hinter einem Plug-in wartet. Prüfe dann Pause und Berechtigungen. Für reine Abfragen reicht „Nur zuhören“. Bei doppelten Werkzeugen prüfe, ob die App zweimal verbunden wurde.", "Check for a Cubase dialog behind a plug-in window. Then check Pause and Permissions. Only listen is enough for reading. If every tool appears twice, check for duplicate connections.")),
        ("undo",t("Wie nehme ich eine Änderung zurück?","How do I take an edit back?"),
         t("Öffne die letzten Änderungen in der Begleit-App. Wähle den passenden Eintrag und prüfe die Vorschau zum Zurücknehmen. Speichere vor größeren Eingriffen eine Projektkopie. Überschriebene Dateien oder Einstellungen entfernter Plug-ins lassen sich unter Umständen nicht retten.", "Open recent changes in the companion. Select an edit and review the recovery preview. Save a project copy before large changes. Overwritten files and settings of removed plug-ins may be lost.") + shot("revert.png", t("Vorschau der Wiederherstellung","Recovery preview"),"macOS")),
        ("privacy", t("Wer kann auf meine Musik zugreifen?","Who can access my music?"),
         t("Die Verbindung zu Cubase läuft auf deinem Rechner. Lokale Apps können bei Version 1.0.4 ohne Einschränkung vollen Zugriff haben. Prüfe die Berechtigungen und nutze anfangs „Nur zuhören“. Mit Pause stoppst du den Zugriff. Was deine KI-App an ihren Anbieter sendet, hängt von der App und deinen Einstellungen ab. Kläre vorab, ob du fremde Aufnahmen verwenden darfst.", "The connection to Cubase runs on your computer. With version 1.0.4 local apps can have full access by default. Review permissions and start with Only listen. Pause stops access. What your AI app sends to its provider depends on that app and your settings. Check before using other people’s recordings.") + f' <a href="{docs}/permissions.md">Details</a>'),
        ("update", t("Wie aktualisiere oder entferne ich Cubase MCP?","How do I update or uninstall?"),
         t("Schließe Cubase. Für ein Update installierst du das neuere Paket. Die Einstellungen bleiben erhalten. Zum Entfernen unter Windows öffne Einstellungen → Apps → Installierte Apps → Cubase MCP. Beim Mac-Paket ist zur Entfernung ein Terminal-Befehl nötig.",
           "Quit Cubase and install the new package to update. Your settings are retained. To uninstall on Windows go to Settings → Apps → Installed apps → Cubase MCP. Removing the Mac package requires a Terminal command.") + f' <a href="{docs}/install.md#update-and-uninstall">{t("Anleitung","Instructions")}</a>')]
    head = heading(t("Hilfe","Help"), t("Wo hakt es?","What’s going wrong?"),
                   t("Wähle aus, was du siehst. In der Begleit-App kannst du unter Einstellungen auch die Verbindung prüfen.", "Choose what you see. You can also check your connection in the companion settings."))
    return f'''<div class="wrap short">{head}{"".join(faq(a,b,k) for k,a,b in sections)}
    <section><h2>{t("Noch Fragen?","Still stuck?")}</h2>
    <p>{t("Nenne dein System, die Cubase-Version, die KI-App und den letzten Schritt, der geklappt hat. GitHub ist öffentlich. Lass private Namen und Projektdaten weg.", "Include your system, Cubase version, assistant and last working step. GitHub is public. Omit private names and project data.")}</p>
    <a class="next" href="{repo}/issues/new/choose">{t("Problem auf GitHub melden", "Report a problem on GitHub")} ↗</a></section></div>'''


def render(key, title, content):
    switch = t("EN", "DE")
    links = "".join(f'<a href="{page(k)}" ' + ('aria-current="page"' if k == key else '') + f'>{v}</a>'
                    for k,v in labels.items())
    return f'''<!doctype html>
<html lang="{language}">
<head>
<meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>{title} · Cubase MCP</title>
<meta name="description" content="{t("Kostenloser Download, Einrichtung und erste musikalische Ideen mit deinem KI-Assistenten in Cubase 16 für Mac und Windows.", "Free download, setup and musical ideas with your desktop AI assistant in Cubase 16 on Windows and Mac.")}">
<link rel="icon" href="mark.svg"><link rel="stylesheet" href="style.css">
<link rel="alternate" hreflang="{switch.lower()}" href="{page(key,True)}">
<script src="guide.js" defer></script></head>
<body><a class="skip" href="#content">{t("Zum Inhalt","Skip to content")}</a>
<header><div class="wrap bar"><a class="brand" href="{page('index')}"><img src="mark.svg" width="36" height="36" alt="">Cubase MCP</a>
<nav>{links}</nav><a class="lang" href="{page(key,True)}" lang="{switch.lower()}" aria-label="{t("English","Deutsch")}">{switch}</a></div></header>
<main id="content">{content}</main><footer><div class="wrap">
<p>Cubase MCP · {t("Unabhängiges Open-Source-Projekt. Kein Produkt von Steinberg.","Independent open-source project. Not a Steinberg product.")}</p>
<a href="{page("help")}#privacy">{t("Zugriff & Datenschutz","Access & privacy")}</a>
<a href="{repo}/releases/tag/v{version}">Version {version}</a><a href="{repo}">GitHub ↗</a>
</div></footer></body></html>'''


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
              "ideas": t("Ideen","Ideas"), "help": t("Hilfe","Help")}
    for slug, body in zip(labels, (home(), setup(False), setup(True), ideas(), help_page())):
        html = render(slug, labels[slug], body)
        filename = page(slug)
        (public / filename).write_text(html, encoding="utf-8")
        pages[filename] = Links()
        pages[filename].feed(html)
for filename, tree in pages.items():
    for url in tree.destinations:
        if url == repo or url.startswith(repo + "/"):
            continue
        path, _, fragment = url.partition("#")
        path = path or filename
        if not (public / path).is_file() or (fragment and fragment not in pages[path].ids):
            raise ValueError(f"{filename} contains a broken link to {url}")
print(f"Verified {len(pages)} pages and {len(files)} published installers")
