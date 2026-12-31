---
name: cubase-reference-intelligence
description: Compare a Cubase passage with a reference by musical role and matched listening windows. Not for recreating the arrangement, use cubase-rebuild-reference.
compatibility: Requires cubase-tool-guide and MCP for Cubase. Use cubase-listening for audible judgments.
---
# Referenzanalyse

Nur MCP for Cubase. Bei Analyse das Projekt unverändert lassen. Für neue synthetische Vocals nur Omnivocal über MCP for Cubase nutzen. Vor dem ersten Test das [gemeinsame Verfahren](../cubase-creative-director/references/vergleich.md) zu Zugriff, Auswahl, Hörbelegen und Rückwegen anwenden.

## Vergleich aufbauen

Wähle vorhandene, für den Auftrag freigegebene Referenzdateien. Prüfe Künstler, Mix, Fassung, Abschnitt und Quelle. Livefassung, Remix und Original getrennt führen. Wenn mehrere vorliegen, pro Referenz eine Funktion festlegen, etwa Groove oder Gesangsdramaturgie. Beim einzelnen Ausschnitt die Aussage auf sein Zeitfenster begrenzen. Fehlt Audio, kennzeichne Annahmen als Hypothesen und fordere bei Bedarf eine passende Datei an.

Mit project_summary und map_project_time Abschnitt und Vorlauf abgrenzen. Den Cubase-Mix mit export_mix rendern, Revision aufbewahren. Mit preview_audio beide Fenster hören. compare_reference für unterstützte lokale WAV- oder AIFF-Dateien verwenden. Vergleiche gleiche musikalische Funktionen mit ähnlicher Phrasenlänge. Messtechnisch angeglichene Daten und tatsächlich pegelangepasste Wiedergabe getrennt angeben. Wenn kein Pegelabgleich möglich ist, Lautheitsvorteil als Unsicherheit vermerken.

### Vor dem Vergleich festhalten

Je Paar Quelle und Fassung, Referenzsekunden, eigene Takte, musikalische Funktion, Vorlauf, tatsächlich gehörte Dauer, Pegelverfahren, Render-Revision und Störfaktoren angeben. Eignung pro Fragestellung entscheiden. Eine Live-Strophe gegen einen Studio-Refrain erlaubt etwa einen Kontrastbericht, jedoch kein belastbares Breitenziel. Übergänge und stabile Teile separat behandeln. Ohne passende Aufnahme die Referenzfrage offenlassen und eine beauftragte Eigenkritik getrennt fortsetzen.

Bei Mono-Hörprobe räumliche Aussagen auf bestätigte Messwerte beschränken. Identische Kanäle im Export lokalisieren den Fehler noch nicht. Erst bei gleichem Quellsignal, Routing, Abgriff und Messverfahren die Ursache eingrenzen.

## In drei Durchgängen hören

Ordne im eigenen Projekt mit `find_events` die Einsätze dem Vergleichsabschnitt zu. Wenn eine Schicht
unerwartet fehlt, prüfe ihren Signalweg mit `trace_signal`. Für die Referenzdatei bleiben Zeitmarken
im freigegebenen Ausschnitt maßgeblich.

- **Form und Stimme.** Zeitpunkt des ersten markanten Ereignisses, Länge bis zum Titel, Auftakt, Wiederholung, Registerwechsel, Konsonanten, Atemstellen. Wo wechselt die Dichte, was bleibt erkennbar?
- **Band.** Kick und Bass auf gemeinsamen und getrennten Akzenten, Bassbewegung unter gehaltenen Stimmen, harmonischer Rhythmus, Gegenstimmen und Leerstellen. Exakte Töne und Akkorde nur bei belastbarer Transkription angeben. Eine Stereosumme verrät keine sicheren Einzelspurpegel.
- **Klang.** Attack, Ausklang, Klangbewegung und Raum nach Rolle beschreiben. Mit analyze_audio und compare_reference Lautheit, True Peak, Crest, Frequenzbänder, Korrelation und Seite/Mitte prüfen. Gleiche Messverfahren und Fenster verwenden. Bei Verdacht auf Monosumme Quelle, isolierte Spur und Mix getrennt prüfen. Panning allein belegt keine erhaltene Stereobreite.

## Übergabe

Pro Ziel eine Zeile mit Referenzzeit, eigenem Takt, beobachteter Differenz, Unsicherheit, kleinster Änderung und Widerlegungskriterium. Beispiel für eine Hypothese — Der Titel verliert die erste Silbe, weil eine Synth-Attacke gleichzeitig einsetzt. Teste den Synth eine Achtel später bei unverändertem Gesangspegel. Verwerfen, falls die Verständlichkeit gleich bleibt oder der Groove nachlässt.

Priorisiere höchstens drei Eingriffe nach erwarteter Wirkung. Schütze mindestens ein eigenes Merkmal. Keine fremden Tonfolgen übernehmen und keine Ähnlichkeit aus Lautheit oder Spektraldistanz allein ableiten.
