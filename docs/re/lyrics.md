# Lyrics on notes

Cubase Pro 16.0.5.174, arm64, static analysis, checked live (`tests/live_test.py` step `lyrics`). Used by `write_notes` and `get_notes` (`lyric`). Addresses are static
ones of that build; at run time everything is found by code (`docs/robustness.md`). Not looked up for Windows x64 yet:
there `write_notes` refuses a `lyric` before it changes anything.

## Where a lyric is
A lyric is no property of a note. It is an event of its own in the MIDI part, at the note's position: an `MScoreEvent`
(0xb0 bytes, ctor `0x101ab52d0(event, type)`) of type 0x3e (`+0xa8`). Its text is a `Scores::NG::ScLyricAttrib` in the
event's 'ScAr' collection (the same collection that holds articulations).

`ScLyricAttrib` (0x98 bytes, ctor `0x101ac571c(attribute, const std::string& text, int position, 1, 0, 0)`, one reference):
- `+0x20` the text, UTF-8 `std::string`; `+0x38` a second string made from it, which the readers (`0x100b86960`) use
- `+0x50` the position in the word: 0 a whole word, 1 its start, 2 its middle, 3 its end (`0x100b86b7c`)
- `+0x80` the language, `std::string`: the project's lyric language, else "ja" when Cubase runs in Japanese and "en"
  otherwise (`0x100b88cc4`, `0x100b8584c`)

## How the Key Editor writes one
`LyricEntryController` (`0x100b817a4`): new `MScoreEvent` of type 0x3e; new `ScLyricAttrib`; the language assigned;
`0x101ac1778(event, attribute, -1)` adds it to 'ScAr' (which takes its own reference); the event's start is set to the
note's; the command `0x10086bc78(event, part, 1)` inserts it. `write_notes` does the same, with the insert of the
running `IProjectEdit`, so notes and lyrics are one undo step. Changing a lyric uses `MSetLyricTextCommand` and its
siblings (type, language, phonemes, duration); `write_notes` replaces the event instead.

Checked live: deleting a note drops its lyric (Cubase does that itself, also through `IProjectEdit::remove`). Replacing
a note at another position leaves the lyric behind, so `edit_notes` moves it along, except when another note of a chord
stays at the old position.

## Omnivocal
Yamaha's Omnivocal comes with Cubase. Its component `OmnivocalAgent.bundle` reads the lyric events
(`ILyricObject`, `ILyricObject2`) and writes phonemes back (`ILyricPhonemeEvent`). Until its terms of use are accepted
in its window, the plug-in renders silence. Only the user can accept them. With "ah" and "ee" on the same notes the
renders differ as the vowels do (energy at 500-2000 Hz against 2000-4000 Hz: 17 dB and -8 dB), a note without a lyric
holds the syllable before, and Japanese kana sing with `lyric_language: "ja"`. Other lyric
languages were not found in the code, so German is not offered.
