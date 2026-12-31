# Gemeinsames Verfahren für die fünf Cubase-Produktionsskills

## Vor dem ersten Aufruf

1. Auftrag, Abschnitt, gewünschtes Ergebnis, Schutzbereich und Entscheidungsrecht festhalten. Falls mehrere Skills beteiligt sind, gibt es einen federführenden Skill und eine gemeinsame Entscheidung je Schritt. Diese Anleitung einmal lesen. Nur die benötigten Fachverfahren aus dem Plugin laden.
2. Prüfe mit cubase-tool-guide die tatsächlich angebotenen Parameter, cubase_status, Zugriffsmodus, Edition und project_summary. Bei Projektwechsel neu abgleichen. Fehlt MCP, keine Projektdaten oder Hörurteile erfinden. Bereits vorliegende Daten beschreiben und fehlenden Test nennen. Kein externer Audio-, Datei- oder GUI-Umweg. Protokoll im Gespräch führen. Hilfsskripte dürfen nur Prüfmetadaten und Bewertungsarithmetik verarbeiten.
3. **Analyse** umfasst Lesen, bestehende Aufnahmen und unterstützte zustandsneutrale Render. Bei „nur beurteilen“ keine neuen Takes ins Projekt schreiben, keine temporären Mutes, keine MIDI- oder Mixänderung. Bei unklarer Zustandsneutralität Gegenprobe als Vorschlag kennzeichnen. **Bearbeitung** nur im beauftragten Bereich. Vorher Revision, Routing und Mute/Solo erfassen. Versuche separat mit begin_changes und end_changes abgrenzen, Ergebnis rücklesen. Nicht gewählte Änderungen gezielt zurücknehmen und den Zustand prüfen. Bei Konflikten mit Nutzeränderungen keine pauschalen Undos.
4. **Neue synthetische Stimmen** nur mit Omnivocal über MCP for Cubase erzeugen. Prüfen, ob `sing_melody` angeboten wird. Für eine neue Gesangsspur `cubase-vocal-direction` befolgen. Fehlt Omnivocal, bei beauftragter Melodiearbeit eine MIDI-Leitstimme nutzen und deutlich als solche kennzeichnen. Vorhandene Vocals separat erhalten. Erst nach einem hörbaren Render die geänderte Melodie als gesungen bewerten.

## Gesang und technische Lieferung

Bei einer Prüfung auf Wiederholbarkeit von Omnivocal drei unabhängige Durchläufe derselben isolierten Stimme mit `measure_render_variation` und `renders: 3` messen. Noten, Text, Tempo, Bereich und Routing gleich lassen. In `variation.musical_consistency` Tonhöhen, zeitlichen Verlauf, lokale Dynamik und Klangfarbe vergleichen. Auffällige Stellen über `preview_audio` in allen Takes anhören. Unsichere Tonhöhen, Oktavfehler und unklare Aussprache am Ton prüfen. Eine Wellenformabweichung allein ist kein musikalischer Mangel. Eine geteilte Gesangsaufnahme zählt als ein Take.

Nur für eine geforderte exakte Rekonstruktion den gespeicherten Mix gegen die Summe seiner Einzelspuren mit `check_delivery` prüfen. Dazu cubase-delivery befolgen. Musikalische Konsistenz und technische Identität separat berichten.

## Vergleich wählen

- **Einzelkritik** braucht keinen zweiten Kandidaten. Bei einer einzigen Aufnahme weder einen A/B-Sieg noch eine Verbesserung behaupten.
- **Gemeinsame Auswahl** folgt den vereinbarten Nutzerentscheidungen in cubase-song-session und cubase-song-audition. Vor der Freigabe durch den Musiker nur anonyme Takes beurteilen, keine Zuordnung erraten. Nur den von der ausstehenden Wahl abhängigen Schritt pausieren.
- **Delegierte Auswahl** überträgt das musikalische Urteil im vereinbarten Umfang an das Modell. Die Methode aus dem Plugin gezielt nutzen. Vor Vorbereitung prüfen, ob eine Auswertung ohne Nutzerwahl unterstützt wird. Falls eine Auswahl im Cubase-Editor zwingend ist, keinen solchen Durchlauf als automatisierbar beginnen. Sofern kein Blindtest vorgeschrieben ist, offen und möglichst pegelangepasst vergleichen und als Modellentscheidung kennzeichnen. Bei verlangtem Blindtest ohne unterstützte Auflösung bleiben Sieger und Umsetzung offen. Keine Stimme des Nutzers simulieren.

## Hören und entscheiden

Mit cubase-listening und export_mix oder vorhandenen Rendern arbeiten. Nur tatsächlich über preview_audio erhaltenes Audio trägt Hörurteile. Separate Fenster für Eintritt, stabilen Teil und Anschluss wählen. Gleiche Phrasen, Pegelverfahren und Vorläufe verwenden. Fehlt der Pegelabgleich, keinen Vorteil aus Lautheit ableiten. Unterschiedliche Stimmen, Instrumente oder Arrangements erlauben einen Eindruck vom Gesamtpaket. Für eine kausale Aussage genau eine Variable ändern.

Beim Blindtest mit audition_takes Identitätskopie und Pegelkontrolle einbeziehen. Erst Eindrücke je Kennung dokumentieren, dann Reihenfolge wechseln, danach zulässig auflösen. Unterscheidung identischer Kopien, Positionspräferenz oder fehlgeschlagene Kontrolle entwerten den Durchgang. Kein Sieger aus einem ungültigen Lauf. Bei Gleichstand den bisherigen Stand behalten. Bei beauftragter Korrektur den Gewinner im Anschluss und beim nächsten Auftreten prüfen. Dieselbe Beleglage an alle beteiligten Skills übergeben.

## Gemeinsame Übergabe

Je Entscheidung kurz festhalten — Auftrag und Entscheidungsrecht · geschützte Elemente · Takte und gehörte Sekunden · Revisionen und Quellen · Hypothese und veränderte Größen · Pegelverfahren · offen oder blind · Kontrollstatus · Beleg und Gegenbeleg · behalten, ändern, gleichwertig oder offen · Rückweg und nächster Test. Unbekannte Angaben als offen markieren. Bei einem isolierten Auftrag am vereinbarten Ergebnis enden.
