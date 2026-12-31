---
name: cubase-anti-triviality
description: Diagnose why a specific passage sounds naive, mechanical or generic. Not for a full mix critique, use cubase-production-critic.
compatibility: Requires cubase-tool-guide and MCP for Cubase. Use cubase-listening for audible judgments.
---
# Musikalische Schwachstellen

Nur MCP for Cubase. Bei Analyse das Projekt unverändert lassen. Für neue synthetische Vocals nur Omnivocal über MCP for Cubase nutzen. Vor dem ersten Test das [gemeinsame Verfahren](../cubase-creative-director/references/vergleich.md) zu Zugriff, Auswahl, Hörbelegen und Rückwegen anwenden.

## Absicht und Befund

Höre die Passage zuerst im Zusammenhang. Benenne ihre Funktion und ein Merkmal, das erhalten bleiben soll. Ein bewusst kindliches Spieluhrmotiv kann den Bruch zur ernsten Strophe tragen. Falls kein Störmoment hörbar ist, dokumentiere „funktioniert“ oder „nicht entscheidbar“ und beende die Fehlersuche. Andernfalls lokalisiere das erste Ereignis in Takten und Sekunden. Prüfe get_notes, get_events oder get_controllers erst danach.

Die Tabelle enthält Versuchsvorschläge. Bei reiner Kritik nur vorhandene Belege oder zustandsneutrale Hörfenster nutzen. Bei beauftragter Bearbeitung mit genau einer Gegenprobe je Kandidat beginnen.

## Gegenproben nach Verdacht

Vergleiche bei Verdacht auf mechanische Wiederholung mit `find_events` die Einsätze im auffälligen Takt
und in der Wiederholung. Prüfe mit `get_notes` auch Pausen und Akzente. Gleiche Werte allein rechtfertigen
keinen Eingriff.

| Eindruck | Isolierende Probe | Zwei Alternativen |
| --- | --- | --- |
| Spieluhr unter jedem Wort | Figur stummschalten, Groove und Identität prüfen | Nur die Pausen beantworten oder einen gehaltenen Klang mit Filterbewegung verwenden |
| Singübung | Rhythmus auf einem Ton, danach Kontur ohne Begleitung hören | Wortakzent vorziehen oder Zielton über den Akkordwechsel halten |
| Gleichförmiger Loop | Zweiten Durchlauf ohne Zusatzspuren hören | Eine Antwort auslassen oder Schlussphrase in den nächsten Abschnitt führen |
| Steifer Groove | Nur Kick, Bass und Stimme hören | Akzente gezielt koppeln oder den Bass auf eine freie Unterteilung legen |
| Billiger Klang | Gleiche MIDI-Phrase trocken mit anderem Instrument prüfen | Hüllkurve auf Phrasenende abstimmen oder Artikulation über Anschlag verändern |
| Überladener Refrain | Gegenmelodie und Oktavdopplung einzeln entfernen | Stimmführung ausdünnen oder Rollen zeitlich abwechseln |

Wenn die Stille gewinnt, darf die Figur entfallen. Wenn das Motiv trocken trägt, zuerst Klang und Artikulation bearbeiten. Wenn auch die trockene Version beliebig bleibt, an cubase-melodic-intelligence übergeben. Erhöhe weder Notenzahl noch harmonische Komplexität allein für Abwechslung.

## Nachweis

Bei Bearbeitungsauftrag Original und Alternativen bei vergleichbarem Pegel mit cubase-song-audition prüfen. Nur beim verdeckten Test zuerst anonym urteilen. Sonst den Vergleich als offen kennzeichnen. Danach gegen den Auftrag prüfen. Sieger gegen Original im folgenden Abschnitt wiederholen. Keine Änderung übernehmen, wenn sie den Text verdeckt, die Wiedererkennbarkeit schwächt oder der Vorteil nur lauter ist. Bei ergebnislosem Test „offen“ festhalten. Pro Befund Stelle, Beleg, Gegenprobe, Ergebnis und rücknehmbaren Änderungsstand liefern.

Beispiel für die Auswertung — A bleibt vollständig. B lässt die Figur nur unter dem Titel aus. C kürzt nur das Release. Gewinnt B, prüfe die Platzierung. Gewinnt C, prüfe die Hüllkurve. Gewinnt A, bleibt die Figur. Bessere Verständlichkeit bei schwächerer Identität als Zielkonflikt melden. Eine neue Melodie nur bei entsprechendem Auftrag schreiben.
