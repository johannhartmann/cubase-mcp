---
name: cubase-melodic-intelligence
description: Develop and compare alternative hook melodies while keeping the agreed lyrics and chords. Not for a first topline, use cubase-topline.
compatibility: Requires cubase-tool-guide and MCP for Cubase. Use cubase-listening for audible judgments.
---
# Melodieentwicklung

Nur MCP for Cubase. Bei Analyse das Projekt unverändert lassen. Für neue synthetische Vocals nur Omnivocal über MCP for Cubase nutzen. Vor dem ersten Test das [gemeinsame Verfahren](../cubase-creative-director/references/vergleich.md) zu Zugriff, Auswahl, Hörbelegen und Rückwegen anwenden.

## Phrasenkarte

Grenze bei mehreren Melodiespuren die gesuchte Stimme mit `find_tracks` ein. Vergleiche mit `find_events`
die Noteneinsätze der Varianten im gleichen Zeitfenster. Berücksichtige beim Lesen der ganzen Phrase
auch den Auftakt und übergebundene Töne.

Lies mit get_notes Tonhöhen, Einsatz, Dauer und Lücken in Viertelschlägen. Notiere je Phrase ersten betonten Einsatz relativ zur Eins, Intervallschritte, längsten Ton, Bezug zum Akkord, Zielwort, Atemstelle und Verhältnis von Wiederholung zu Veränderung. Prüfe mit cubase-lyrics-to-melody die gesprochenen Betonungen. Markiere geschützte Silben, Tonumfang und Motive. Wenn die Stimme unbekannt ist, Register als vorläufig markieren.

## Freie Suche

Nutze cubase-topline und cubase-motif-development für die Notenarbeit. Schütze vorgegebene Wörter und Motive. Bei freiem Entwurf zwei bis drei musikalisch verschiedene Ideen entwickeln. Beispiele sind eine fast gesprochene Linie mit charakteristischer Akzentfolge, ein Liegeton über dem Akkordwechsel und ein bewusst verspäteter Einstieg. Begründe die Wahl aus der Textaussage. Weder Sprung noch hoher Zielton sind Pflicht. Verwirf auch alle Entwürfe, wenn keiner trägt.

## Kontrollierte Überarbeitung

Halte Klangquelle, Text, Playback, Registervorgaben, Vorlauf und Pegel konstant. Vergleiche Original und bis zu zwei Gegenproben, pro Gegenprobe nur einen Faktor. Eine alte Gesangsaufnahme gegen ein neues Klavier erlaubt keinen isolierten Melodievergleich. Spiele dafür beide Linien auf demselben Instrument.

- **Rhythmus.** Gleiche Tonfolge mit neu gesetztem Auftakt und einer gezielten Lücke vor dem Schlüsselwort. Erst den Rhythmus auf einem Ton testen. Verliert der Titel seine normale Betonung, den Auftakt neu setzen.
- **Kontur.** Bei gleicher Rhythmik eine tragende Wiederholung etablieren, optional einen charakteristischen Sprung testen und dessen Zielton gegen den folgenden Akkord prüfen. Prüfen, ob der Höhepunkt das wichtigste Wort trifft.
- **Erwartung.** Zwei Phrasen mit gleichem Anfang und unterschiedlichem Ende bauen. Eine Antwort aus der Strophe im Refrain rhythmisch vergrößern. Die Auflösung einmal verzögern und einmal weglassen. Bei gleichem Höreindruck die knappere Fassung wählen.

Eine Transposition oder ein Presetwechsel allein zählt nicht als neue Melodie. Bei umfangreicher Suche erst kurze eigenständige Kerne sichten, Dubletten zusammenfassen und nur die stärksten zwei bis drei vollständig ausarbeiten.

## Hörentscheidung

Zwei Takte Vorlauf, die ganze Titelphrase und den Anschluss hören. Mit cubase-song-audition die reduzierte und die volle Begleitung getrennt vergleichen. Für jede Fassung die erinnerbare Geste, die schwächste Silbe und einen Gegenversuch angeben. Ein Agent kennt die Noten bereits und kann keinen unabhängigen Gedächtnistest simulieren.

Bei gewählter Fassung Noten rücklesen, Überlappungen und Lücken prüfen, Artikulation und Stimmumfang gegen den Auftrag testen. Nach jeder Ton- oder Textänderung frühere Gesangsaufnahmen als veraltet kennzeichnen. MIDI-Daten allein belegen keine hörbare Gesangsleistung. Eine vorhandene Aufnahme mit anderer Melodie bleibt eine getrennte Alternative. Bei Bedarf die MIDI-Leitstimme mit export_midi ausgeben.

Für die spätere Vertonung pro Phrase Notenrevision, Start, Silbenzuordnung, Betonung, Bindung oder Melisma und Atemstelle übergeben. Bei fehlendem Text die Zuordnung offenlassen. Nach export_midi nur die bestätigten Inhalte nennen. Für eine Demo die gesungene Wortwirkung separat prüfen.
