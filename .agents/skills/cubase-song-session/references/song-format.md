# The song folder

One folder per song, made by `scripts/song.py init`. Every file is JSON with `"format": "cubase-song/1"`.
`scripts/song.py check DIR` tests all of it; run it after every change you write by hand.

```
<song>/
  brief.json                 the assignment, the budget, the musician's decisions
  candidates/<id>/song.json  one musical version: notes, syllables, locks, evidence
  candidates/<id>/lyrics.md  optional: the full text, as sung
  renders/                   audio of candidates (copies or the paths the server returned)
  reviews/<name>.json        one listening comparison each
```

Positions are ticks from the song start: bar 1 beat 1 is tick 0, 480 ticks per quarter note. Pitches are MIDI numbers
(Cubase names 60 "C3"; show names only for reading). Tempo and meter are lists of events, so a change mid-song is
recorded where it happens.

## brief.json

| Field | Meaning |
| --- | --- |
| `title` | Working title (may change until the concept gate) |
| `language` | `de`, `en`, ... |
| `tempo`, `meter` | `[{"tick": 0, "bpm": 108}]`, `[{"bar": 1, "signature": [4, 4]}]` |
| `start` | `sentence`, `vocal`, `track` or `given` (see the session skill) |
| `artist` | voice, `range_midi` `[low, high]`, listener, listening situation |
| `fixed` | What may not change: facts, words, bars, tracks, the groove. Each entry a short sentence |
| `free` | What the session may decide |
| `references` | `{"what", "source", "date", "why"}`: the function of each reference, not just its name |
| `budget` | `ideas`, `concepts`, `versions` (per concept), `repairs_per_spot` |
| `gates` | `concept`, `hook`, `final`: `null` until the musician decides, then `{"by": "musician", "choice", "note"}` |
| `open` | Questions and conflicts left, each with where it is |

Only the musician fills a gate. The session writes what it proposes into `open`.

## candidates/&lt;id&gt;/song.json

| Field | Meaning |
| --- | --- |
| `candidate`, `revision` | The folder's name; raise `revision` with every change you keep |
| `parent`, `parent_revision` | The candidate this was made from, and its revision then (`null` for a first idea) |
| `concept`, `start` | Which concept and which way in |
| `window` | `{"from_bar", "to_bar"}`: the bars this version fills (lead-in included) |
| `phrases` | `[{"id": "chorus1.p1", "motif": "round"}]` |
| `notes` | `[{"id": "n1", "start_tick", "duration_ticks", "midi", "velocity"?, "cubase_id"?}]` |
| `syllables` | `[{"id": "s1", "word", "text", "note_ids": ["n1"], "lexical_stress", "focus", "nucleus"?, "at_tick"?}]` |
| `lyrics` | The words as sung, line by line |
| `locked` | `"n5"` (the whole note) or `"n5.start_tick"`, `"s5.text"` (one field) |
| `released` | Locks of the parent this revision was allowed to break |
| `change` | `{"base_revision", "ids", "expected"}`: the order this revision answered |
| `cubase` | `{"track", "part", "proposal_revision", "change_set"}` where it lives in the project |
| `evidence` | `score` (`draft`/`checked`), `sung_audio` (`missing`/`rendered`/`recorded`), `heard`, `renders` |

Rules the check enforces:

- A syllable names notes of its candidate; syllables are in time order. One syllable may bind several notes (a
  melisma). Several syllables on one held note give a warning: record where each starts with `at_tick`, or give each
  its own note.
- A lock of the parent holds in the child unless the child lists it in `released`.
- `heard: true` needs a render; `sung_audio` stays `missing` until a voice sings it. Markers carry the words for
  reading in Cubase only; the syllables here are the binding record.
- A first idea has no parent; parents never form a cycle.

`song.py new DIR ID --notes FILE` reads a saved `get_notes` answer (call it without `from`, or pass that `from` as
`--from-beats`). `song.py notes DIR ID --part-start B` gives the notes back for `write_notes` or
`create_variations` kind `notes` (starts in beats from the part start).

## reviews/&lt;name&gt;.json

```json
{
  "format": "cubase-song/1",
  "audition": "aud_1234567890",
  "candidates": ["A01", "B02"],
  "passes": [
    {"kind": "audio_only", "audio_received": true, "heard_words": "...", "leading_figure": "...",
     "section_change_s": 6.1, "critique": [{"t": 3.2, "issue": "...", "try": "..."}]},
    {"kind": "with_brief", "audio_received": true, "critique": []},
    {"kind": "reversed", "audio_received": true, "preferred_take": 2},
    {"kind": "control", "audio_received": true, "preferred_take": null}
  ],
  "musician": {"pick": "B", "note": "..."},
  "outcome": "keep",
  "stable": true
}
```

`outcome` is `keep`, `change`, `equal` or `undecidable`. `keep` and `change` need a pass that received audio. Every
critique has a time in the clip and something to try.
