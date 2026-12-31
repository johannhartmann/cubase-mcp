---
name: cubase-production-critic
description: Assess a mix, demo or revision using audible evidence and explicit limits. Not for a reference comparison, use cubase-reference-intelligence.
compatibility: Requires cubase-tool-guide and MCP for Cubase. Use cubase-listening for audible judgments.
---
# Produktionskritik

Nur MCP for Cubase. Bei Analyse das Projekt unverändert lassen. Für neue synthetische Vocals nur Omnivocal über MCP for Cubase nutzen. Vor dem ersten Test das [gemeinsame Verfahren](../cubase-creative-director/references/vergleich.md) zu Zugriff, Auswahl, Hörbelegen und Rückwegen anwenden.

## Prüfauftrag

Vor dem Hören Profil wählen — Gesangsproduktion, Instrumental, Topline-Demo oder Einzelmix. Ein Song mit fehlender Gesangsspur bleibt ein unfertiger Gesangssong, sofern nicht ausdrücklich die Leitmelodie beurteilt werden soll. Bei einer Einzelaufnahme direkt die belegbaren Fragen prüfen. Keine Vergleichsaufnahme voraussetzen.

Bei mehreren Fassungen Zielwirkung und Ausschlussgründe vorab festhalten. Gleiche Stellen prüfen. Bei verdecktem Vergleich cubase-song-audition nach dem gemeinsamen Verfahren anwenden. Ungültige Kontrollen verwerfen den Lauf. Bei unterschiedlichen Klangquellen nur Gesamtwirkung beurteilen. Offene Vergleiche offen nennen.

Bei gewünschter Referenznähe cubase-reference-intelligence einsetzen. Gestalterische Nähe und musikalische Qualität getrennt berichten. Ohne geeignetes Referenzfenster bleibt nur die Eigenkritik.

## Wertung

Bei einer fehlenden Stimme zuerst die hörbare Stelle festhalten. Prüfe anschließend mit `find_events`,
ob dort Material liegt, und mit `trace_signal` den Kanal, seine Gruppen und die Sends. Halte einen
Routingbefund getrennt vom musikalischen Urteil. Während der Bewertung bleibt der Mix unverändert.

Die [Hörmaßstäbe](references/matrix.md) enthalten elf belegbare Dimensionen und die Profilgrenzen. Nur auf Wunsch Zahlen vergeben. Jede Wertung braucht eine tatsächlich gehörte Belegstelle, eine Grenze und eine Gegenprobe oder den nächsten Test. Fehlende Evidenz bleibt offen. Für die Rechnung bei Bedarf [score.py](scripts/score.py) mit Prüfmetadaten verwenden. Das Skript verarbeitet kein Audio und vergibt keine Hörurteile.

## Freigabe und Rückgabe

Bei beauftragter Exportprüfung beurteile die tatsächlich exportierte Datei mit analyze_audio und hörend an Anfang, dichtestem Übergang, leisester Stelle und Ende. Gib Messfenster, LUFS, True Peak, Clipping und Stereowerte separat an. Bei unklarer Stimme, schwacher zentraler Hook, ungeprüfter Referenznähe oder fehlender Hörprobe keine entsprechende Freigabe. Ein Instrumental belegt keine Gesangsqualität. Eine technisch valide Datei kann künstlerisch offen bleiben.

Priorisiere bis zu drei belegte Probleme nach Auswirkung. Fehlen Hörbelege, nenne den nächsten erforderlichen Test und lasse das Hörurteil offen. Nenne je Takt, Ursache als Hypothese, Gegenprobe, gewünschtes Ergebnis und zuständigen Cubase-Skill. Bei ausdrücklich beauftragter Revision nur die getesteten Änderungen übernehmen und anschließend den gleichen Vergleich wiederholen.

## Wiederholbarkeit

Bei unabhängigen synthetischen Gesangstakes die musikalische Konsistenz nach dem gemeinsamen Verfahren und cubase-listening prüfen. Die Wellenform geht nicht in die musikalische Wertung ein. Eine geforderte exakte Stem-Summe separat nach cubase-delivery beurteilen.
