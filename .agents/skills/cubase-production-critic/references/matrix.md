# Hörmaßstäbe

Wähle vor dem Hören ein Profil. Die Gewichte sind redaktionelle Prioritäten. Benutze sie für eine vollständige Gesangsproduktion oder ein als solches beauftragtes fertiges Instrumental. Zwischen Profilen keine Rangliste bilden. Bei einem Instrumental steht das führende Instrument für die Stimme und die gestalterische Absicht für die Textaussage.

| Bereich | Gewicht | 0 – verfehlt | 2 – teilweise | 4 – im Gegenvergleich belegt |
| --- | ---: | --- | --- | --- |
| Melodie | 15 | Zielton zerstört die intendierte Betonung | Kontur trägt den Anfang, verliert das Ziel | Ziel trägt reduziert und über den Akkordwechsel |
| Hook | 12 | Keine erkennbare Kerngeste | Nur im vollen Mix erkennbar | Bei Reduktion und Wiederkehr unverwechselbar |
| Groove | 10 | Akzente behindern die zentrale Phrase | Puls trägt, Übergang stockt | Bass und Schlagzeug stützen auch versetzte Einsätze |
| Harmonik | 8 | Unbeabsichtigte Zusammenstöße | Schleife trägt, Übergang bleibt unbegründet | Bassführung und Innenstimmen unterstützen den Wendepunkt |
| Klanggestaltung | 10 | Attack oder Ausklang verdeckt Schlüsselereignis | Solo stimmig, im Mix austauschbar | Klangrolle bleibt in zwei Dichten klar und eigenständig |
| Arrangement | 10 | Orientierung oder gewünschter Eintritt geht verloren | Teile erkennbar, Wiederkehr ohne Entwicklung | Eintritt und Rückkehr verändern die Wirkung bei gleichem Pegel |
| Emotion | 10 | Gestaltung widerspricht der Absicht unbeabsichtigt | Einzelne Momente tragen | Wendung bleibt mit und ohne Zusatzschichten nachvollziehbar |
| Performance | 8 | Artikulation verschluckt Kernphrase | Verständlich, Akzente teils unklar | Artikulation und Phrasierung tragen solo und im Mix |
| Eigenständigkeit | 7 | Vorgegebenes Eigenmerkmal verschwindet | Merkmal hängt an einem Preset | Eigene Geste bleibt bei Klangwechsel erhalten |
| Mix | 7 | Hauptelement regelmäßig maskiert | Balance trägt nur in dünner Passage | Hierarchie bleibt bei Verdichtung und geprüfter Monowiedergabe stabil |
| Details | 3 | Störer unterbricht die Phrase | Ein Übergang noch hörbar unsauber | Einsätze, Schnitte und Ausklänge auch isoliert sauber |

1 und 3 sind begründete Zwischenstufen. 4 verlangt eine dokumentierte Gegenprobe. Ungehörtes ist offen, nie automatisch 0. Jedes Urteil mit Stelle und Grenze verbinden. Bei einem unfertigen Song ohne Vocals ist Performance offen. Die Leitstimme ersetzt die Aufnahme nicht.

Für eine Topline-Demo nur Melodie, Hook, Groove und Harmonik einzeln berichten. Für einen isolierten Mix nur Mix, Klanggestaltung und Details. Keine Hochrechnung dieser beiden Profile. Bei vollständigen Profilen ergibt die Summe aus Gewicht mal Wert geteilt durch vier den subjektiven Wert auf 100. Bei Lücken nur belegte Gewichtsabdeckung angeben. Für A/B dieselben Stellen und Belege verwenden. Der Wert misst weder Marktchancen noch prozentuale Nähe zu einem Künstler.

Die optionale Rechenhilfe akzeptiert JSON über die Standardeingabe. Beispiel für eine einzelne belegte Dimension einer Demo

```json
{"profil":"demo","audio":true,"werte":{"Hook":{"wert":2,"stelle":"Takt 21","grenze":"Nur Klavier","test":"Wiederkehr in Takt 49 prüfen"}}}
```

Profile sind gesang, instrumental, demo und mix. Bei fehlender Hörprobe audio auf false setzen. Bei einer gescheiterten Blindkontrolle kontrolle auf „ungueltig“ setzen. Bei 4 zusätzlich das Ergebnis als gegenprobe angeben. Unbelegte Dimensionen weglassen. Die Rechenhilfe prüft die Angaben formal, ihre inhaltliche Wahrheit ist am Audiobeleg zu kontrollieren.
