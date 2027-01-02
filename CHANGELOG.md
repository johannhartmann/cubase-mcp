# Changelog

All notable changes to MCP for Cubase. Versions follow [Semantic Versioning](https://semver.org): the version
describes the MCP tool interface (tool names, parameters, results); support for new Cubase builds can come in any
release.

## [Unreleased]

- Fixed audio exports and event waits for authorized clients when default access is paused. Background polling stays suspended, and global Pause still stops active renders. [#140](https://github.com/johannhartmann/cubase-mcp/issues/140)
- Corrected 279 Simplified Chinese texts in the Cubase editor, setup utility and installers, contributed by LegendMDZ. [#145](https://github.com/johannhartmann/cubase-mcp/issues/145)

## [1.0.6] - 2026-12-31

### MCP for Cubase

- Cubase MCP is now **MCP for Cubase**. The server ID stays `cubase-mcp`. Existing assistant connections and access settings carry over.
- Open the editor in Cubase’s right zone or in a floating window to see activity, pause assistants, manage permissions and review changes. The editor follows the system language and uses English when a translation is unavailable.
- Use the optional setup utility to connect assistants, check for updates and diagnose connections. It closes when you close its last window.
- Installers update old plug-in names in Cubase preferences and back up changed files. To retry, quit Cubase and choose **Check display name** under **Troubleshooting**.

### Project and mixer workflows

- Search tracks, events and MIDI notes, select results and navigate the project. Apply changes to several channels together and copy, move or swap inserts.
- Updated assistant skills use the new project and mixer tools. Background reviews wait briefly when Cubase rebuilds the mixer.
- Windows setup, the macOS package and the macOS per-user installer include the selection preset. Quit Cubase before upgrading and reopen it to load the preset. Existing presets are preserved.

## [1.0.5] - 2026-12-29

### Cubase 16 compatibility
- Support Cubase Pro 16.0.10.208 on Apple silicon alongside 16.0.5.174. Diagnostics identify features with missing dependencies.
- Read project editor ranges with `get_selection` on macOS, Windows x64 and Windows Arm64. Report selected tracks independently of selected events.
- On Windows, handle Unicode user folders and preset paths, distinguish a missing project from an empty one, and wait for Cubase's import dialog to become active before answering it.

### Editing and recovery
- Revert multiple sends on one channel together. A subsequent edit to the same slot remains protected. The macOS companion now reports errors when a revert preview fails.
- Capture the starting state before `review_passage` starts watching, so it can recognize the first edit even after an idle period.
- Preserve MIDI part properties on split, protect score attributes in variations, and validate all chord followers together.
- Report incomplete preview recovery, reject invalid audio fades, and preserve intervening solo and mute changes during renders.
- Validate mixer controls together and report recoverable partial changes as structured data. Keep tracks with unknown content on revert.
- Reject malformed arguments, MIDI numbers, positions and out-of-range note transpositions before editing.

### Access and reliability
- Fresh installations start in assist mode. Existing access policies are preserved. Permissions now apply to individual Cubase commands.
- Publish render metadata, hearing comparisons and delivery manifests only after a successful write and close.
- Require a Cubase restart after native faults. Distinguish unsent requests from uncertain timeouts, retry the configured listener port and join workers before unloading.

## [1.0.4] - 2026-12-27

### Added
- `analyze_audio` measures up to 32 intervals in one recording. Pass a file and its revision to check
  that an earlier render is still the one you want to measure.
- Local test profiles cover quick checks, change-based regression testing and the full suite. Live load
  tests check 150 independent instrument instances and 20,000 MIDI notes.

### Changed
- Native mix exports use 32-bit float WAV at the project sample rate. Delivery can reuse the same
  Omnivocal recording across versions of a mix. Independent vocal takes are compared for musical consistency.
- Companion on Windows and macOS: focus on connection/pause, setup, permissions, assistant change recovery and
  pending blind decisions. Remove the demo-song builder, manual before/after capture, comparison archive,
  waveform/difference player, measurement views and separate export controls, including their unused code.
  Existing comparison files are left on disk. The MCP tools used by assistants remain available.
- Windows on Arm: the plug-in finds Cubase's internal functions, methods and object layouts in the running Arm64EC
  program by code patterns and RTTI, as on Windows x64, instead of a table for one Cubase build. A Cubase update that
  only moves them needs no new release. What cannot be found clearly is reported as missing, and only the tools that
  need it are refused. Checked with Cubase Pro 16.0.10.208, the only Arm version tried so far (docs/windows.md).

### Fixed
- Stereo imports preserve channel separation. Solo exports check that the mixer returns to its previous
  state, including after cancellation.
- Undo and selective recovery better protect edits to lyrics, articulations, automation, tempo ramps,
  locators, channel strips and side-chain routing.
- Windows companion: declare the .NET 4.8 runtime target so update checks use the operating system's TLS defaults
  instead of legacy protocols rejected by GitHub. Show connection errors and timeouts in the Updates page.
- Shared performance paths: avoid full-project fingerprints for restore-only changes, return only newly written
  notes for recovery, cache bounded preset searches, count audio frames without decoding, decode in blocks,
  queue log writes and prepare native metadata by operation. Collection capture has an explicit cooperative
  limit with no partial snapshots; arbitrarily large native collections still need a validated range API.
- Companion revision checks run off the UI thread; stale asynchronous results cannot replace a chosen take.
- Windows: a running render can be cancelled again, and it reports its progress in percent. Since the switch to
  Cubase's native export the cancel had to wait until the render was finished.
- Windows: `import_audio` with a stereo file no longer waits for the user. It confirms Cubase's question about the
  channel configuration for the track it has just created; the user's own tracks and the preference stay as they are.
- Right after Cubase starts, `analyze_audio`, `export_mix`, `save_project` and other tools no longer fail with
  "native dependency ... is not prepared". Each tool now prepares everything it needs. A read that still finds
  something missing prepares it and runs again; an edit is never repeated.
- `revert_changes` no longer takes back an edit by hand when no client listens to events. The project is now
  observed from the first change on. An edit within a second after a client's change can still go unnoticed.
- Plug-in parameter names come from the plug-in also when a background read runs out of its time budget.
- The comparison of repeated vocal renders no longer reads past the end of a take's level curve. Equal takes could
  be reported as shifted in time and marked for review, depending on what happened to be in memory.

## [1.0.3] - 2026-12-23

### Added
- Five production skills bring the total to 32. They guide multi-stage production, diagnose generic passages,
  compare melody variants, evaluate reference recordings and critique mixes using listening evidence.
  The German guides include a comparison procedure, a scoring matrix and an optional Python calculator.
- `export_midi` writes UTF-8 lyric events. `import_midi` places syllables on matching notes and preserves
  hyphen joins. Set `lyrics: false` to skip them. The preview reports unsupported or unmatched syllables.
- `export_delivery` returns a temporary `preview_audio` file and revision for each cached WAV, including gain changes.
- Local macOS builds can select an installed LAME encoder for MP3 previews. LAME is not bundled.
- Lyrics on notes: `write_notes` takes a `lyric` per note (`"ne-"`, `"ver"`; English or Japanese with
  `lyric_language`), as Cubase's Key Editor stores it, `get_notes` reads it back and `edit_notes` moves it along with
  its note. Omnivocal, the singer that comes with Cubase, sings them, so a sung line needs no other software. Its
  terms of use have to be accepted once in its window; until then it is silent. Available on macOS and Windows
  (Cubase Pro 16.0.10.208 with Omnivocal 1.0.6).

- Windows on Arm (#95): the project plug-in as Arm64X, which the native Arm64EC Cubase loads without emulation, and
  the stdio bridge as Arm64. `scripts/build_windows_arm.ps1` builds both, CI runs them on Windows on Arm. The
  release workflow signs and publishes them as `CubaseMCP-windows-arm64-Setup.exe` and
  `CubaseMCP-windows-arm64.zip`, like the x64 files. The method table for the Arm build of Cubase Pro 16.0.10.208
  comes from static analysis. The live suite ran with it in that Cubase (docs/windows.md). There is no Omnivocal for
  Windows on Arm, so `sing_melody` is not offered there.
- `cubase_status` and `diagnostics` tell an Arm64EC Cubase (`arm64ec`, `windows-arm64ec`) from the x64 one.

### Changed
- `sing_melody` is only offered when an Omnivocal binary is installed in a VST3 directory or Cubase's components.
  The check needs no project or instrument track. Cached direct calls are refused before changing the project
  if Omnivocal has been removed. After installing it, restart Cubase and reconnect the MCP client.
- `sing_melody` sings with Omnivocal, the singer that comes with Cubase, and with nothing else: Synthesizer V is gone, and with
  it `voice`, `dictionary`, `direction` and the languages other than English and Japanese. The line is written on
  the voice track as ordinary notes with lyrics, so it can be edited and undone; `set_plugin_params` shapes the voice.

### Fixed
- Concurrent exports on macOS now wait for solo settings to be restored before rendering the next mix.
- Replacing notes at bar boundaries accounts for Cubase time rounding, preventing duplicate notes and syllables.
- Events: a playback that a client started or stopped with `transport` was sometimes reported as the user's
  ("The user stopped playback"), when the watcher saw the change before the call had returned.
- Windows: Claude Desktop from the Store package is also found when it uses the profile in `%APPDATA%\Claude`, as after
  an upgrade from the classic installation. Setup and companion reported it as unavailable.
- `package_windows.ps1` with a relative `-Build` no longer leaves the companion out of the package when the process
  was started in another directory.
- Newly constructed score events retain their constructor reference until Cubase takes ownership.
  This fixes Windows access violations when writing or moving lyrics and undoing the edit.
- Windows host errors identify the module and instruction offset when available.

## [1.0.2] - 2026-12-22

### Changed
- The README is written for musicians who want to install and use Cubase MCP: what you need, installing on macOS and
  Windows without a terminal, a first check, first steps with the demo song, listening and taking back, permissions
  and what to do when something does not work. The details moved to docs/install.md (installers, the per-user
  script, signatures, building from source), docs/capabilities.md (every tool, how changes come back, the
  protocol) and docs/permissions.md (`access.json` and security).
- The menu bar app is rebuilt around what a musician does, in German or English as the system speaks, without
  ids, ports or paths outside Troubleshooting. The menu bar shows the state in one sentence with the one thing to
  do, Pause, and the latest changes by assistants in plain words (which assistant, which tracks and bars), each
  to **Listen before/after** and to **Take back…**. Taking back first says in words what happens to each part of a
  change. The eight pages are gone: a setup window appears only until every step is done, a blind comparison
  opens in its own window, and everything else is in Settings (Assistants, Permissions, References, Updates,
  Troubleshooting). Permissions are three choices: only listen, change with a way back (recommended), everything.
- `get_events` says first that it is a log of what happened in Cubase, not the project's parts or audio events:
  in the routing evaluation it was taken for the list of audio events.

### Fixed
- The menu bar offers a blind comparison only when it was prepared in the last 12 hours and its takes still exist;
  older open ones stay under **⋯ > Earlier blind comparisons…**.
- The live test and the songwriting pilot take the blind comparisons they prepare out of the musician's list again
  (`song_pilot.py report` the picked ones, `cleanup` all of a run's).

### Added
- `cubase-tool-guide`, a skill to start from: which tool fits which task (with the pairs that are easy to mix up),
  the rules every change follows, what to do when a call fails, and which skill takes over. The server instructions
  point to it, every other skill names it, and tests/skills_test.py checks it against `tools/list`.
- Routing rules in every skill description: what it is not for, and which skill to use instead ("Not for … (use
  cubase-…)"), so that neighbouring skills are told apart. tests/skills_test.py checks that each names an existing skill.
- `cubase-delivery`: release files from a finished mix. It checks the mix before export (clipping, true peak,
  loudness, silence at the ends, phase, a reference), exports the asked-for versions with one range and tail, checks
  every file and its AAC, MP3 or Opus preview, and hands over a delivery sheet. It says plainly that the output bus is
  out of reach and leaves mastering processing to the musician unless the project has a mix bus group.
- A routing evaluation (`tests/routing_eval.py`, 46 requests in `tests/routing_cases.json`): whether an agent picks
  the right skill and a sensible first tool, with and without `cubase-tool-guide`. The cases, the scorer and the
  runner are checked in CI; live runs are opt-in.
- The menu bar app connects assistants installed after Cubase MCP: Settings > Assistants lists each supported
  assistant on this Mac and whether it is connected, **Connect all** adds the server and the skills, and the menu
  bar offers to connect an assistant it finds. `connect-clients status` lists the assistants and changes nothing.
- A logo: the app icon of the menu bar app and its menu bar symbol, the icon of the Claude Desktop bundle and of the
  Windows setup, and in the README (`docs/images/logo/`, `packaging/icons/`).
- Windows includes a German and English notification area companion with the same logo,
  project status, assistant setup, access controls, listening and change history.

### Fixed
- On Windows, selecting Claude Code in setup now registers Cubase MCP on first
  installation even when the CLI reports a missing server on stderr. Existing
  registrations are preserved. The ZIP installer also locates its files when
  started with `powershell.exe -File` on Windows PowerShell 5.1.

## [1.0.1] - 2026-12-22

### Added
- Windows setup detects ChatGPT Desktop, Claude Desktop and Google Antigravity and preselects
  their local MCP connections. You can deselect each client. Setup backs up existing configurations
  before editing them and removes only its own unchanged desktop entries on uninstall.
- Windows setup includes 25 Cubase skills for Antigravity and Codex. Selecting Claude Code also
  installs the skills there. Setup preserves locally edited skills during updates and removal.
- macOS installer: the new choice **Connect installed assistants** (on by default) connects Codex and the ChatGPT app,
  Antigravity and Gemini for Mac, Gemini CLI, Claude Code and Claude Desktop for the user who installs, and links
  the Agent Skills where no plugin brings them. Assistants that already have Cubase MCP are left alone; a command
  that waits (for a sign-in) is stopped after 30 seconds. `connect-clients` can be run again later.
- Menu bar app, Connect page: **Connect installed assistants** does the installer's step again, without a
  terminal, for assistants installed later.
- macOS uninstaller: `sudo "/Library/Application Support/cubase-mcp/uninstall"` takes back exactly the connections
  the installer added, then removes the extension, the bridge, the menu bar app and the package receipts.

### Fixed
- Codex and the ChatGPT app saw only 23 of the tools (up to `edit_time`): Codex shows a plugin's tools only up to
  64 KB in all. The plugin no longer brings the server to Codex (no `mcp.json`, it brings the skills); the server
  is Codex's own entry, which the installer, the menu bar app and the README's command add, also next to an older
  plugin, whose server it replaces.

### Known issue
- Gemini Desktop for Windows 1.29.2 did not pick up Antigravity's server or skills in live tests.
  Antigravity Desktop 2.42.0 and its CLI 1.6.1 connected to Cubase Pro 16.0.10.208.

## [1.0.0] - 2026-12-21

### Added
- Windows release builds now sign and timestamp the installer, uninstaller, VST3 binary and stdio bridge
  with Microsoft Artifact Signing. The expected publisher is **Mayflower GmbH**.
- Cubase Pro 16.0.10.208 on Windows x64 supports recording setup and project saves through the shared
  project plug-in. Set track inputs, monitoring, arming, metronome and count-in before a take.
  Check a save with `dry_run` or use `copy: true` to preserve the active file.

### Known issue
- In one Windows live run, the event stream attributed a client stop after a count-in to the user.
  The take was recorded correctly. A separate recording run attributed both stops to the client.

### Fixed
- Arguments are checked against their schema's type. A flag given as `"true"` or `1` (for example `dry_run`) used to
  count as false, so the action really ran; it is now refused. `null` for an argument that takes no null counts as
  left out. Wrong types get a plain message instead of a JSON library error.
- `save_project` with a `path` that names the project's own file needs the consent `save` in the access mode assist,
  as saving without a path does.
- Codec previews of `check_delivery` (with `preview_folder`) and `export_delivery` (without `overwrite`) no longer
  replace a file already there under the preview's name.
- `import_midi` stops reading a file with more than 1024 tracks or 500000 notes and controller events, instead of
  holding all of it first. A time signature Cubase cannot take is refused before anything changes.
- `export_midi` writes the starting tempo also for a range with only controllers at its start, refuses more than
  65534 tracks, stops as soon as the file passes 16 MB, and works with an absolute path in an empty project.
- `set_recording_setup` sets back what it changed itself when a later step fails (these switches are no undo steps);
  `edit_arrangement` (move, copy) and `duplicate_track` say how many undo steps take back an edit that stopped half-way.
- `save_project` saves an empty project when it is the only one open, follows a project file that is a link, checks
  again right before Cubase writes that a new file name is still free, and gives a first save that stopped inside
  Cubase its "no file" back.
- A Cubase internal that is not in a build is searched for once, not again on every call.
- A transport event is attributed to the client whose call caused it once only; the count-in before a client's
  recording is timed from the tempo and time signature, not as 4/4 at 60 bpm.
- Unloading the plug-in waits for its connections and the project watcher by time, longer for the watcher.
- Windows: a bad memory access inside a Cubase call is reported as an error instead of ending Cubase; jobs on Cubase's
  UI thread run one at a time, as on macOS; started with no arguments, the bridge connects when Cubase 16 starts later;
  paths with characters outside the code page (render files, user folders, the log) work; Key Commands and MediaBay
  are read from the running Cubase version's folder; a refused connection is answered at once instead of after about
  2 s; the status window is closed on its own thread.
- A render replaced at the same path with the same size and modification time got its old revision back when its
  hash had been cached (the first file was more than a few seconds old), so `preview_audio` with the old `revision`
  accepted it and applied the old file's metadata. The cache now also checks the file's identity (inode and change
  time; volume, file index and change time on Windows); the companion does the same.

## [0.9.2] - 2026-12-20

### Added
- **Windows x64 (partial support):** Cubase 16 on Windows x64 with a per-user setup program
  (`CubaseMCP-windows-x64-Setup.exe`, German and English) or a ZIP with `install.ps1`. The setup needs no administrator
  rights, finds Cubase 16, can register the server with Codex CLI or Claude Code and offers read-only access. Checked
  live with Cubase Pro 16.0.10.208: the HTTP and stdio server, MIDI editing and MIDI files, track duplication, project
  saves, mixer, automation, plug-in parameters and WAV rendering. Other tools are untested there; see
  [docs/windows.md](docs/windows.md). Cubase 15 is experimental.
- `import_midi`: a Standard MIDI File (.mid, format 0 or 1) onto new instrument or MIDI tracks, one per track of the file
  (or per channel), or into one new part on an existing track: notes, controllers, pitch bend, aftertouch, program
  changes and track names. Placed by beats in the project's tempo; `tempo: true` also writes the file's tempo and time
  signatures. `dry_run` says what the file holds without Cubase being touched.
- `save_project`: saves the open project as File > Save does, gives a new project its first file, or writes a copy next to
  the project (`copy: true`) that leaves its own file and unsaved changes alone. `dry_run` says where the project is
  saved and whether it has unsaved changes. It never replaces another file. In the mode `assist`, saving over the
  project's file needs the consent `save`.
- `edit_arrangement`: `track` moves or copies parts and audio events onto another track, at the same time or at `to`.
- `duplicate_track`: copies an audio, MIDI or instrument track right below it, with parts, automation, mixer channel,
  plug-ins, sends and the instrument with its sound; `parts: false` copies only the track and its sound.
- `export_midi`: writes the notes and controllers of MIDI and instrument tracks, or of a passage, into a Standard MIDI File
  with track names, tempo and time signatures. Muted parts and notes are left out; it never replaces a file. Refused in
  the mode `observe` (`dry_run` is allowed).
- `get_recording_setup` and `set_recording_setup`: arm tracks, choose their inputs, switch monitoring, metronome and
  count-in (with its length), and read what a recording would capture and what is still missing. Recording itself stays
  `transport` `record`. The recovery of a call puts the old settings back.

### Changed
- Copies of MIDI parts are made by Cubase itself: they keep the part's name, colour, part parameters and every kind of
  event (a part with SysEx was refused before), and take one undo step instead of two.
- Playback that starts only after a count-in is credited to the client that started the recording, not to the user.

## [0.9.0] - 2026-12-20

The first public release. It is complete enough for daily use; tool names, parameters and results may still change
before 1.0.

### Installation
- A plugin for Claude Code, Codex, ChatGPT, Antigravity and Gemini CLI
  ([cubase-mcp-plugin](https://github.com/johannhartmann/cubase-mcp-plugin)): one command adds the server and the 25
  Agent Skills, no checkout needed. It follows the Agent Plugins format (1.0.0) and is built from this repository
  (`scripts/build_plugin.py`); releases carry it as `cubase-mcp-plugin.zip`.
- `install.sh --skills` links the skills of the installed extension into `~/.agents/skills` and `~/.claude/skills`; a
  skill that is not ours is left alone. `--connect` also takes `antigravity` and `gemini-cli`.
- The server serves its skills over MCP (Skills extension, SEP-2640, in both protocol eras; the stdio bridge also
  without Cubase): `skills/list`, `skills/get`, and every file as a resource with its SHA-256.
- `docs/clients.md`: how to connect, check, update and remove each assistant, Gemini for Mac (through its Antigravity
  button) included, and which cannot be connected (assistants in a browser or on a phone).
- `cubase_status` and `diagnostics` report the running Cubase edition (`cubase.edition`), read from the
  application menu ("Cubase Pro beenden") in every language; the window titles only as a fallback.
- In Cubase Artist, Elements, AI and LE the Expression Map tools refuse with the reason (Expression Maps are a
  Pro feature), and the feature shows as `unavailable` in `cubase_status` and `diagnostics`. `set_expression_map`
  no longer reports success when Cubase did not keep the map: it undoes what it did and reports an error.
- Eight composition skills (Agent Skills, English, any client): `cubase-reharmonize` (other chord paths or a
  modulation under a fixed melody, on the chord track), `cubase-loop-to-song` (a loop grown into a form on the
  arranger track), `cubase-rhythm-section` (bass and drums for a progression, bass locked to the kick),
  `cubase-topline` (melody candidates over chords, with lyric stresses), `cubase-counterline` (an instrumental
  countermelody that leaves the lead in front), `cubase-motif-development` (a motif varied through the song),
  `cubase-performance-realism` (programmed parts made to sound played) and `cubase-score-to-picture` (cue times
  into markers, a tempo map and hits). Each has an evaluation case; docs/skills.md lists what each is tested on.
- `cubase-lyrics-to-melody`: lyrics in a character's voice fitted to an existing melody (the note grid read with
  `get_notes`, strong slots, anchors first, phrase rhymes, a fixed melody never gets new attacks), delivered as a
  syllable table and markers. `cubase-topline` gained the hook as call and answer with reduction tests and melody
  choices from the lyric's dramatic task, `cubase-motif-development` a comparison of the sections, `cubase-rhythm-section`
  kick and bass as one part (pedal, decay, ducking, solo renders) and `cubase-arrange-by-ear` a job per layer and
  how a repeated entrance changes from the previous one.
- `sing_melody`: a synthetic voice sings a melody with lyrics. Synthesizer V Studio (Dreamtonics, when installed with a
  voice) on an instrument track sings the notes of a MIDI track or given notes, one syllable per note ("ne-ver", a
  lone "-" holds a vowel), in english, japanese, mandarin, cantonese, spanish or korean, with a direction over ranges
  (tension, breathiness, gender, loudness_db, vibrato). The server writes the plug-in's state as a .vstpreset and
  loads it; nothing is clicked. The skill `cubase-vocal-direction` uses it for sung demos. The voice synthesizes
  in the background; a render that started before it was done blocked Cubase for good, so every render waits
  for the newest sung line first (12 s and 0.6 s per note, at most 90 s; `export_mix` reports
  `waited_for_voice_s`, also for a render of the whole mix). The voice turns positions into time with one tempo (the host's where it sings), not with
  the tempo map: after a tempo change earlier in the song it sang 20 s early, so the server gives it the line in that
  tempo's quarter notes (a tempo change inside the line is reported in `tempo_note`). Touching notes could overlap
  by a rounding step, and the voice dropped the later one; note ends are now cut at the next onset. Which tracks
  were sung on is kept by track id, so a new track with a deleted one's name is a new track.
- `cubase-song-session` and `cubase-song-audition`: a songwriting session from a brief to blind-chosen versions of a
  song's key moment and a full form, with three gates the musician decides (concept, hook, final), one owning skill
  per edit and a change set per attempt. The song folder (brief, candidates with notes, syllables and locks,
  reviews) is checked by `scripts/song.py` (Python standard library; also reads `get_notes` answers and writes notes
  for `write_notes` and `create_variations`, and groups candidates that are the same idea). The audition compares
  in passes (audio alone, against the brief, another order with an unchanged control) through `audition_takes`
  and returns keep, change, equal or undecidable. tests/song_tool_test.py runs in CI.
- `audition_takes` `prepare` takes `controls`: an identical copy (`copy`) or a quieter copy (`gain`, -12 to -0.1 dB) of a
  take, made by the server and hidden among the takes until the reveal, and `round_of`: another round of an audition,
  the same takes and controls blind in an order where no take keeps its place. `reveal` adds `control_checks` (votes
  on a control against its source: `no_preference` or `split`) and, for rounds, `rounds_compared` (per voter the
  take preferred in each round, a control counting for its source: `stable`, `unstable` or `too_few`). A round is
  revealed once the musician picked in any round of it.
  A take without a label is named by its candidate id, else by its file name.
- `revert_changes` takes back a change set in which a track started following the chord track and was switched to
  another mode (or off) later, and one in which a sound was loaded on a track the set added. It used to restore the
  newer setting first, which changed the project, so the undo of the older change was refused and the set stayed
  partly reverted. Such a change is now taken back by the older change's undo, and a track setting that undo removed
  is not restored. Found while walking through the new skills.
- `quantize_audio` checks the stretched slices: Cubase's time stretch moved an attack by up to 0.4 ms in Cubase
  Pro and 1.6 ms in Elements (whose algorithm does not move it in proportion to the ratio). The result is rendered,
  each stretched attack measured, and the step redone with the measured shift, the ratio unchanged (usually one
  pass); `timing` reports it. Still one undo step. Measured: every attack within 0.05 ms in Elements.
- The smaller editions' limits: `cubase_status` reports insert slots, sends and tracks per type of the running
  edition (`cubase.limits`). An insert slot or send the edition does not have (slot 9 in Elements, send 5 in AI
  and LE) is refused, and `add_track` refuses a track past the edition's limit (48 audio tracks in Elements ...)
  before Cubase is asked. Nothing is limited further with an unknown edition.
- A checked build names the edition the live suite ran in (`kVerified` in `source/verified_builds.h`, the first
  column of the table in docs/compatibility.md): a run in Cubase Pro verifies neither Artist nor Elements on the
  same build, and their features show as untested with the reason.
- Agent Skills know the Cubase edition: `cubase-listening` has the shared rules (read `cubase_status`, leave out
  what the edition lacks, count tracks, slots and sends against its limits), `cubase-orchestrate` and
  `cubase-phrase-to-part` fall back to note lengths outside Cubase Pro, `cubase-adapt-reference` names the slot
  limits.
- `run_command` works while Cubase is not the active app: `in: project` acts in the project window and the default
  in Cubase's front window (an editor it just opened), and Cubase stays in the background. Before, `in: project`
  was refused whenever another app was in front.
- Cubase editions: the requirement is Cubase 16. The live suite ran in Cubase Pro, Artist and Elements 16.0.5:
  everything works in Artist and Elements except Expression Maps (Pro only). docs/compatibility.md has the results and how to start another edition
  with a Pro license; the compatibility issue form asks for the edition.
- Every release file carries the project's and the applicable third-party license texts (JSON for Modern C++,
  VST 3 SDK): the extension bundle, the zip, the MCP bundle, the companion and the installed copy;
  `verify_release.sh` fails on a missing or empty text (issue #45).
- The signed `.pkg` (#3) replaces a per-user installation: its `postinstall` moves that user's extension and
  companion to the Trash (no extension loaded twice) and links the per-user bridge path to the installed bridge, so
  client configurations keep working. Its bundles are no longer relocatable (the Installer could update a copy in
  `~/Applications` or a build folder instead of `/Applications`) and not version-checked, so an earlier release's
  `.pkg` rolls back. The extension now has a bundle identifier (`io.github.johannhartmann.cubase-mcp.extension`).
  `verify_release.sh` checks all of this; CI builds an unsigned `.pkg` to test it and checks that packaging stops
  without notarization credentials when notarization is required. The install notes and `docs/release.md` describe
  both installations, uninstalling and rolling back the `.pkg`, and the trial run on a clean Mac.
- Rollback, in the companion and in `install.sh`, swaps extension, bridge and companion with its MCP bundle as one
  set, undoes completed moves when a later one fails, and otherwise reports exactly what is installed and how to
  recover; an upgrade keeps the previous companion for that (issue #37).
- The companion uses one resolver for the stdio bridge (per user or the package's system-wide copy) in the
  connection test, the shown command and the Claude Desktop configuration, and says which one it chose (issue #36).
- One-line installer (`install.sh`): downloads the release, verifies its SHA-256 checksum, installs the extension
  for the current user and moves an earlier copy (or the old `FlowMCPBridge.vst3`) to the Trash; `--uninstall`.
- `install.sh --connect claude-code,codex` also adds the server to Claude Code and Codex for the current user,
  through their own commands (`claude mcp add`, `codex mcp add --url`; no configuration file is edited by the
  script); an existing `cubase-mcp` entry is left alone, a missing CLI is reported with the command to run. After
  the `.pkg` it only connects; with `--uninstall` it removes those entries. Two removals within one second no
  longer pick the same name in the Trash (the second move failed and left the file in place).
- The `.pkg` is a distribution package of two components: extension and bridge (required) and the menu bar app
  (selected by default, can be deselected under Customize or with `installer -applyChoiceChangesXML`). Each
  component's `postinstall` handles only its part, so a deselected companion leaves a per-user copy alone;
  `verify_release.sh` checks both components and the choices.
- The README offers the signed `.pkg` as the main way to install and `install.sh` for a per-user installation
  without admin rights; the release workflow stops when the signing certificate lacks the Developer ID Installer
  identity instead of publishing a release without the `.pkg`. "Connect a client" leads with the plain endpoint:
  any client connects to `http://127.0.0.1:7720/mcp` like to any HTTP MCP server; bridge and companion are optional.
- `cubase-mcp-stdio`: a stdio bridge for clients that only start local servers as processes (Claude Desktop).
  It answers on its own while Cubase is not running and announces the tools once the extension is reachable.
- `cubase-mcp.mcpb`: MCP bundle for Claude Desktop and other MCPB clients (one click to install).
- Signed and notarized releases are published to the official MCP Registry as `io.github.johannhartmann/cubase-mcp`
  (once the first one is out; prereleases are not listed).
- Release builds are made by GitHub Actions from a version tag. Every file is checked before publication
  (`scripts/verify_release.sh`: checksums, signatures, versions, the `.mcpb` checksum in `server.json`); a public
  release requires Developer ID signing and accepted notarization, otherwise the tag becomes a prerelease.

### Tools
- Notes and controllers: `get_notes`, `write_notes`, `edit_notes`, `quantize_notes`, `humanize_notes`,
  `get_controllers`, `write_controllers`.
- Tracks, parts and time: `add_track`, `update_track`, `create_part`, `edit_arrangement`, `update_events`,
  `edit_time`, `set_tempo`, `set_time_signature`, `get_markers`, `write_markers`, `import_audio`.
- Mixing: `get_mixer`, `set_mixer`, sends, side-chains, channel strip and EQ, automation, insert effects,
  instruments, plug-in parameters, MediaBay presets.
- Listening: `export_mix` (mix or stems), `analyze_audio` (loudness, true peak, spectrum, stereo, timeline,
  A/B), `compare_tracks` (masking per band), `quantize_audio` (audio timing).
- Long renders report progress and can be cancelled (closing the stream in 2026-07-28, `notifications/cancelled`
  before); a cancelled render stops in Cubase within about a second and leaves no file.
- MCP 2026-07-28 (stateless) and the handshake revisions 2024-11-05 to 2025-11-25 on one endpoint.
- Internals of Cubase are found at run time by their code, not by fixed addresses; `cubase_status` reports how.

### Musical context
- `write_chords` (#67): native chord events on Cubase's chord track, in one undo step. It takes names (Am7, C/E,
  F#m7b5, Bbmaj7, Gsus4, Dm9) or a root with intervals and a bass. The chord track is created when it is missing.
  - `mode replace` replaces the chords of a range; a position that already has a chord is refused in `add` mode.
  - `dry_run` shows the existing, removed and added chords.
  - Every chord is read back with Cubase's own name (`verified`).
  - `get_chords_and_keys` gives chord ids. The chord track is type `chord` in `project_overview`.
  - The authored-chord reader of revoicing decodes Cubase's chord structure correctly.
- `follow_chord_track` (#67): reads and sets a MIDI track's Follow Chord Track mode (off, chords, scales, root notes,
  chords and scales, voicings, single voice with a voice), as Cubase's chord pads do, with a dry run.
  - Cubase transposes the stored notes when a track starts following (an undo step, counted from Cubase's own
    history). Switching modes recomputes them without an undo step; off keeps them as they are.
  - Switching to or from voicings and single voice restarts following (one undo step), because Cubase keeps voicing
    state of its own and switching back would not be exact.
  - The setting is not in Cubase's undo history: the recovery switches tracks off before the undo (`before_undo`,
    new) and sets the previous mode after it. `revert_changes` runs `before_undo` and merges the mode restores of a
    set per track, so the notes come back exactly.
  - `get_chords_and_keys` lists the tracks that follow (`followers`). Revoicing (`create_variations`) refuses a track
    that follows, since Cubase rewrites its notes when the chords change (#53).
- Expression maps and articulations (#68), through the project's expression maps (never as keyswitch notes):
  - `get_expression_maps` lists the project's maps with their articulations (name, attribute or direction, group)
    and each MIDI and instrument track's map.
  - `set_expression_map` assigns a map or none (the Inspector's setting). With `from_instrument` it first makes a map
    from the articulations the track's instrument offers (HALion Sonic's VX presets), as Cubase's "create from
    instrument" does. Neither is in Cubase's undo history; the recovery sets the previous map and deletes a map made
    this way.
  - `delete_expression_map` takes an unused map out of the project; a map in use is refused.
  - `get_articulations` reads the attributes on notes and the directions in a track's parts, by the map's names.
  - `set_articulations` sets attributes on notes, adds and removes directions, in one undo step. Unknown names, a
    direction given for a note and an attribute given as a direction are refused before anything changes. Checked
    by rendering: a note with HALion's Tremolo plays as tremolo.
- `get_arranger` and `write_arranger` (#69): native arranger sections on Cubase's arranger track. Before this, they
  could not be created.
  - Sections are added from explicit ranges or from every cycle marker (`from_markers`), or deleted, in one undo
    step, with a dry run.
  - Overlaps are refused. The arranger track is created when it is missing, and nothing on other tracks moves.
  - Every section is read back (`verified`). The arranger track is type `arranger` in `project_overview`.
- `write_arranger_chain` (#69): arranger chains (play orders), built, edited and switched natively.
  - A chain is created (empty or as a copy), its entries are replaced (sections by id or name, with repeats),
    renamed, deleted or made active; arranger mode is switched on or off. There is a dry run.
  - Every change is the arranger editor's own operation, so a call can be several undo steps (`undo_steps`). Undoing
    them also brings back the chain that was active. Arranger mode is not in the undo history; the recovery restores it.
  - `get_arranger` lists the chains (entries in play order with repeats), the active chain and arranger mode.
  - `export_mix` with `arranger_chain` renders a chain as it plays. Cubase's export plays linearly even in arranger
    mode, so the sections are rendered once and assembled in play order with a timeline. Jumps are hard cuts.
- `undo` refuses `steps` outside 1..50 instead of quietly clamping them (`steps: 0` undid a step).
- `get_selection`: the parts, audio events and MIDI notes selected in Cubase (with track and part ids) and the
  locators. What cannot be read (selected tracks, editor focus, range selection, cursor) is listed as unsupported,
  apart from an empty selection. `quantize_notes` and `humanize_notes` take the selected note ids; a note that has
  changed since is refused instead of widening the edit.
- `project_summary`: a bounded, deterministic summary of a large project (about a seventh of `project_overview` for
  60 tracks) with sections, tempo and meter changes, the key when the project has a key track (otherwise marked
  unknown, never guessed), tracks with content, selection and the active section.
- Menu bar companion `Cubase MCP.app` (optional; [docs/companion.md](docs/companion.md)): five connection states
  with advice, a setup walkthrough checked live, overview and a read-only connection test over HTTP and stdio;
  Activity with change sets and Revert (plan first); Access editing `access.json`; Connect (bundled MCPB for Claude
  Desktop, merging the bridge into Claude Desktop's configuration without touching other servers or registering
  twice, Claude Code command, HTTP and stdio configurations); Listen: render A, let the assistant change something,
  render B, synchronized looped A/B/B−A playback at matched loudness (never louder, files unchanged), Keep or
  Revert, records that survive a restart; Updates with rollback. Built with `swiftc` (`scripts/build_companion.sh`),
  core tested in CI, workflows tested against Cubase (`companion-live-test`), every page rendered in simulated
  states light and dark (`--snapshot`).
- Demo song: 16 bars in A minor with stock instruments, built through MCP in an empty project (no project file to
  ship), with prompts, expected results and how to take each back.
- `install.sh`: refuses while Cubase runs and when a system-wide copy exists, keeps the replaced version,
  `--rollback`, installs the companion to `~/Applications`, uninstall removes it too. `tests/installer_test.sh`
  (install, upgrade, rollback, forward, deferral, duplicate, interrupted download, broken archive, uninstall, versions
  of extension, bridge, app and MCPB after each) runs in CI and for releases.
- `cubase_status` reports the open project (`project`: open, id, name, tracks); `list_changes` the project of each set.
- The live suite checks that the project starts at 120 BPM (a leftover tempo made the audio checks fail).
- Change sets: `begin_changes` / `end_changes` name a group of changes, `list_changes` shows them per client with
  recovery kind and real undo counts (in memory, last 100 sets), `revert_changes` plans and then takes a set back:
  restores where the value is still what the set left (a value changed since is a conflict and stays), Cubase undo
  only when the project's content is exactly as the set left it and no later undo steps exist, otherwise deleting
  only the notes (found by id, or by content after undo/redo renumbered them), parts and tracks the set created. A
  set from another project is refused.
- Access modes in `~/Library/Application Support/cubase-mcp/access.json`: paused, observe, assist, full, per client
  (by name prefix), with consent for `run_command`, recording and `discard` in assist; a global pause that also
  cancels a running render. Enforced in the extension for HTTP and stdio; `cubase_status` reports the mode.
- `analyze_harmony`: chords per bar (or half bar, beat) estimated from the notes, with inversions, confidence and
  alternatives (C6 / Am7/C), and the key with candidates, ambiguity (relative keys) and modulations. Drum tracks
  are left out; too little material is reported as insufficient evidence. The chord and key signature tracks are
  returned apart.
- `analyze_timing`: offsets against the grid (ms and ticks), early/late, swing, velocity per grid step, for MIDI
  notes or the attacks of an audio track. `transfer_groove`: moves notes onto another track's groove with a strength
  (missing beats use the grid step's average; pitch and length stay), with a dry run and one undo step.
- `compare_reference`: a mix section against an excerpt of a reference file (independent ranges): raw loudness and
  peak differences, tonal balance matched by the median band difference (a gain change shows no tonal change),
  dynamics, stereo, and the limits of the comparison (no alignment, short or silent excerpts, sample rates).
- `compare_structure` (issue #65): the song form of a reference and of the project, aligned section by section, and
  what changes at each transition (level, low end, top end, attacks per second, width) with times, bars and the
  likely instruments, or unknown. Project sections are its cycle markers; reference sections are given or inferred
  from changes of band balance, rhythm and width, never from loudness alone (a gain step or fade is listed as a
  level change), each boundary with a confidence and ambiguous ranges for spread-out changes. Tempo and bar lines
  given (also after a pickup) or inferred with a confidence; roles inferred and marked as such; measured and inferred
  values kept apart. A read-only proposal: sections to shorten, lengthen, omit or repeat (a chorus played twice is
  split to align with chorus, verse, chorus), the low-end entry and the tempo, in the project with ranges, the parts
  at risk and the calls that would do it. Tested with generated songs: known sections, a gain-only copy, a gain step,
  a missing verse, an ambiguous boundary, a pickup and a sparse instrumental.
- `export_delivery` (issue #66): a delivery set of up to eight named versions (the whole mix, `tracks` only, or
  `without` some audio and instrument tracks, optionally with `gain_db` applied to the written file) rendered with
  the same start, end and tail. Without `confirm` a preview that writes nothing: the resolved range, the tracks of
  each version by id, the output names, and errors (ambiguous or unknown tracks, existing files, duplicate names) or
  warnings (muted tracks, solo already on, MIDI tracks). With `confirm` the files go to a folder outside the render
  cache (default `~/Music/Cubase MCP Deliveries/<project>`), each measured (expected and actual length, sample rate,
  channels, integrated loudness, true peak, silence, clipping) and verified or listed with its problems; a failure
  does not stop the set, a cancel keeps what was written and a `delivery.json` manifest names it; solo buttons are
  restored after each render, mutes, routing and locators are not touched, and the result says whether the
  project's content, mutes and solos are as before. `check_delivery` measures existing files the same way.
  `encode`: AAC, MP3 or Opus previews made by `afconvert` in its own process, decoded and compared with the WAV
  (codec delay by cross-correlation, padding, coding error, peak, true peak, samples over full scale, loudness
  change); a codec the Mac cannot encode (MP3 on current macOS) is reported as unavailable, also when `afconvert`'s
  message is not valid UTF-8 (it is shown with those bytes as `?`). The WAVs are only read.
- Positions after a tempo change no longer print as the last tick of the bar before (13.1.1.0, not 12.4.4.119).
- `preview_audio`: an existing render as a short audio excerpt (16-bit WAV, at most 30 s), a waveform or a
  spectrogram (PNG, at most 600 s) by seconds or bars, as an MCP `audio` or `image` content block only with
  `media: true` (it enters the chat context); otherwise, and for clients that show only text, a compact description
  (scope, range, bar lines, loudness, peaks, loudest band, onsets). Both HTTP response paths and the stdio bridge
  carry the blocks. Only renders of the open project from the render cache; nothing is rendered and no
  `render.finished` is announced. Every render has a sidecar with its revision, project, range, tracks and bar
  lines; `export_mix` and `analyze_audio` name the revision, and a replaced file is refused (issue #62).
- `measure_render_variation`: renders one passage 2 to 8 times (an explicit budget, with progress and
  cancellation) or reads existing renders, and reports the raw values, min, max and spread of loudness, true peak,
  levels, stereo, every band and the centroid, the metrics that could not be measured and whether the passes were
  sample-identical. `analyze_audio` with `baseline` calls each metric within the spread, larger, insufficient
  evidence (fewer than 3 passes, borderline) or unavailable; a hand edit during the passes invalidates the baseline,
  another project, range, tracks or plug-in routing make it inapplicable (issue #54).
- Render-variation baselines are kept across restarts in `~/Library/Application Support/cubase-mcp/render_baselines.json`
  (the newest 20, at most 1 MB, written atomically; an unreadable file is moved aside and reported). Each is keyed
  to its project (session id and name), range, tracks, plug-in routing (without session ids) and project state
  (notes, parts, markers, tempo), so the same project reopened after a restart is recognized. Renders with metadata
  given as `files` bind the baseline to their passage. A baseline that no longer applies says why (another
  project, range, tracks, routing, or a reopened project it cannot confirm); `measure_render_variation` with
  `list: true` shows the stored baselines and whether each applies now (issue #54).
- `watch_sound`: pins a track's sound over a range (a render kept as "before") and, optionally, the parameters of
  one insert plug-in; `check` reads them twice without rendering (changed values in the plug-in's units, settled or
  still moving, changes during playback not attributed to the user, a replaced plug-in), `capture` renders the same
  range again and compares at matched loudness with an optional baseline. Never reverts; another project stops it
  (issue #64). Meters and other read-only parameters (DJ-Eq's OutVu) and display switches are not watched: they
  move with playback or change only the plug-in window.
- `get_plugin_params`, `set_plugin_params` and `watch_sound` take `slot: "instrument"`: the parameters of the instrument of an instrument track, read, written (with a restore) and watched like an insert plug-in's (issue #64).
- `audition_takes`: 2 to 8 existing renders of one passage bound to their revisions, level-matched by turning
  down (never up), blind by default (shuffled once, names and metrics hidden until `reveal`), votes with feedback
  against the exact take heard (refused once a take was re-rendered), kept across restarts (issue #51). Takes are
  also named by letter (A, B, C ... as in the companion); a blind audition is revealed only after the musician's pick in the companion (a vote does not reveal it); `status` shows the pick, its ranking and notes, what it was, that it was revealed only
  after the choice and how to keep it (`create_variations` `apply`); `list` shows the kept auditions (issue #51).

### Companion: listening and setup
- The demo song starts only after a successful check that the open project is empty and unchanged, stops if
  another project is opened, and groups its edits as one change set "Demo song" that can be reviewed and reverted;
  a failed check offers Retry (issue #30).
- A/B comparisons freeze exactly the change sets heard in B by the extension's change-set order instead of
  timestamps; later edits, edits made while rendering and missing history are shown apart, and Revert claims a
  return to A only when every set was taken back. A failed B offers Retry and Review and revert (issue #31).
- Every B render gets its own file and revision, so playback, waveform, difference and metrics always match the
  newest B; a failed render keeps the previous one, labelled (issue #32).
- Setup counts the assistant as connected after its first successful call, a read-only one included (the
  extension names the clients that answered in `cubase_status` `clients`), and shows Cubase, assistant activity and
  effective access separately; Ready no longer promises edits under Observe or Pause (issue #38).
- Listen offers the locators, the selected parts and the cycle markers as the range, and shows the resolved
  project, bars and tracks before rendering A (issue #39).
- The demo's first suggested edit is a measurable velocity change in the chorus, with a Check Demo Keys button and
  a hint when A is silent; the chorus hi-hats are swung, so the groove dry run shows a timing difference (issue #40).
- Auditions page: plays a blind audition prepared with `audition_takes` like the A/B player, every take in sync
  on one clock (switching is gapless and keeps the position), each at its matched gain (never above 0 dB, can be
  turned off), looped over the shortest take or a range set at the playhead (I, O, L), keys A to H or 1 to 9,
  arrows and space. Only letters and no waveform or metrics until the pick; a missing, unreadable, silent or
  re-rendered take is explained and a re-rendered one is not played. The pick (with an optional ranking and notes)
  is written to `audition-choices/<id>.json`, where `audition_takes` reads it against the exact revision heard;
  only then the page shows which take was which (issue #51). It shows the passage every take renders (project,
  tracks and range, also for a kept audition after a restart). `companion-player-test` checks the player without
  a screen and silent: takes on one clock, switching, and a device change that goes on where it was.
- Companion, Listen (issue #39): a long revert result is summed up ("18 changes, 6 left as they are") and scrolls,
  so the buttons stay in reach; the player keys A, B, D and space no longer fire while typing a range or track
  names; the range and track fields have VoiceOver labels; VoiceOver reads the page switcher as the page names
  (it read the symbols' descriptions, "audiobook"). `scripts/companion_snapshot_check.sh` (in CI) renders long
  track names, another project's comparison and long revert lists at the popover width and checks what
  VoiceOver reads.
- `preview_audio` takes `result_mode: "content_only"` with `media: true`: compact text and the audio or image
  block, no duplicate `structuredContent`, for clients that drop media when structured content is present
  (issue #73). The default (`mixed`) is unchanged. The 2024-11-05 note for a left-out audio clip names the render
  instead of a field such a client may not read. docs/compatibility.md lists what each protocol and mode sends.
- `sing_melody`: a held syllable (`-`) whose note did not touch the one before was silent; the note before is now held
  up to it. Its description and the vocal skill say how to spell split words: each syllable is pronounced as a word of
  its own, so `wea-ther` is sung "wee-ther" and `weh-ther` is right (found by a model listening to its own demo).
- `preview_audio` with `media: true` also saves the audio excerpt as a small `.m4a` and names it in `media.file`. Antigravity
  (Gemini for Mac) drops MCP audio but passes a sound file to the model when it opens one. The newest 50 excerpts are
  kept in `~/Library/Caches/cubase-mcp/excerpts`; a blind audition's file name gives nothing away.
- `map_project_time` converts up to 2000 times in one read-only call, against one snapshot of the tempo and time
  signatures Cubase plays (ramps, meter changes, a disabled tempo track). The times can be seconds, samples from a
  clip origin, beats or positions. A note's start and end are converted separately, and `beats_after` a position
  gives `write_notes` its input directly. Results keep the input order, with an error per bad item. Arranger chain
  times are refused (issue #78).
- `render_contexts` renders up to six listening views of one passage into the render cache: the whole mix, `tracks`
  (only these, soloed) and `without` (mix-minus, the rest soloed). Every view uses the same range, pre-roll and tail
  and comes out sample-aligned. Every view is checked before the first render, and nothing renders when one is
  wrong. Each view returns:
  - its file and revision, ready for `preview_audio`;
  - the tracks it plays, by id;
  - its route;
  - warnings: a muted source, solo already on, or a side-chain key that is not in the view.
  Views are never made by subtracting waveforms. When the project, an edit, a mute or a solo changes between views,
  the rest of the batch stops. A cancel keeps the views already rendered. Mutes, solos and locators end as they were
  (issue #75).
- Skills for listening workflows in the Agent Skills format (agentskills.io), in `.agents/skills/`: nothing in them
  is written for one client, and every client is assumed to receive audio the same way. CI checks each against the
  specification. Each has a trigger example and an evaluation case
  in `tests/listening_eval_cases.json`. CI checks that every tool and field a skill names exists in the tool
  reference (issues #81–#92):
  - `cubase-arrange-by-ear`: an entrance that lands harder by arrangement, not level.
  - `cubase-rebuild-reference`: a passage rebuilt as editable parts.
  - `cubase-phrase-to-part`: a hummed or beatboxed idea turned into a part.
  - `cubase-mix-by-ear`: mix problems traced through controlled views.
  - `cubase-preset-by-role`: a preset chosen by how it plays in the song.
  - `cubase-take-coach`: one performance note per take, observational only.
  - `cubase-orchestrate`: a sketch arranged for playable instruments.
  - `cubase-adapt-reference`: a reference's production decision applied with the song's own material.
  - `cubase-vocal-arrangement`: backing vocals with cues and guide MIDI.
  - `cubase-synth-match`: a synth sound matched through reversible parameter trials.
  - `cubase-hook-clarity`: tune or accompaniment, tested accompaniment-first.
  - `cubase-transitions`: fills, breaks and throws, with honest limits on hard-cut chain previews.
- `tests/listening_eval.py` is the offline part of the listening evaluation. It generates synthetic,
  redistributable fixtures (drum break, bass dropout, arpeggio, dense bar, eight-note melody with a pickup,
  gain-only and A/A controls, silence) and scores delivery, perception, transcription (stated tolerances), A/A
  false preferences, abstention and unintended changes separately. It also records a helper-only baseline. The
  scoring tests run in CI. The live runner is opt-in. It gives each run a folder with only the clip, hashes the answer file
  before scoring it, scores it under the run's real condition and stops at a budget. It drives any agent
  client given as a command in `CUBASE_MCP_EVAL_AGENT` (none is built in) and puts the skills in each run's folder
  where the client loads them (`CUBASE_MCP_EVAL_SKILLS_DIR`); CI tests it with a stand-in agent (issue #80).
- `.agents/skills/cubase-listening`: the shared listening workflow of the skills. It explains what counts as
  evidence (an audio block, never a path or summary), setup and a smoke test, a compact listening record, and
  sources and limits. Its helper `scripts/listen.py` uses the Python standard library only and gives note onsets,
  releases and MIDI pitch candidates, with overlaps marked uncertain. It also makes A/B pairs over one range with
  explicit gains and no clipping, and checks listening records. `tests/listen_helper_test.py` (in CI) uses
  synthetic signals (issue #79).
- `preview_audio` takes `reference: <id>`, a recording the musician approved for the open project in the
  companion (Listen page, Reference for your assistant). It sends excerpts of up to 30 s in the recording's own
  seconds, with no project bars, and media still needs `media: true`. A reference for another project, a replaced
  file, a revoked approval or paused access sends nothing. The path never leaves the extension, in errors either
  (issue #77).
- `audition_takes` prepare takes `anonymous: true` (blind): the answer names takes only by number and letter,
  with no file, revision, gain or metrics, and status, votes and errors stay as quiet until the musician's pick.
  `preview_audio` with `audition` and `take` (number or letter) plays a take as the musician hears it: the render
  is pinned at prepare and the matched gain is applied once before encoding (none with `level_match: false`). A
  take re-rendered at the same path is refused, naming only its letter (issue #76).
- `export_mix` with `arranger_chain` gives the chain file its own revision and record (project, tracks, sample
  rate, segments), so `preview_audio` takes it in the open project. Each segment of the timeline names its chain
  entry, section, occurrence (the second A of A-B-A), pass, whether it is cut short, and the project seconds it
  plays. `preview_audio` takes `segment` (offset and bars count inside it); an excerpt across a jump lists each
  side with its own project seconds, and project time is never shown running on across a jump. The montage
  still uses hard cuts (issue #74).
- `audition_takes` binds a take to its proposal too (`proposal_revision` with `candidate`), hidden while blind; the
  chosen candidate's result gives the exact `create_variations` apply call (issue #51).
- The README quick start starts from a source checkout while no release is published (issue #41); the
  compatibility and regression issue forms can be filled in when the extension does not load and `diagnostics`
  cannot run (issue #44).

### Events
- What happened in Cubase between two calls ([docs/events.md](docs/events.md)): `project.edited` (by the user in
  Cubase's window, with the tracks touched and the change sets that may conflict, or by another MCP client),
  `project.opened`, `project.closed`, `selection.changed`, `render.finished`. Edits by the user are detected from
  Cubase's own change notification; a client's edits are never taken for the user's. A change of the channel EQ is
  reported once, as an EQ band, not again as a parameter of the channel strip's EQ position, and its "Show Spectrum"
  display switch is no mixer change.
- `mixer.changed` (faders, pan, mute, solo, inserts, sends, the channel EQ and the channel strip modules with their
  parameters changed by hand), `transport.started` / `transport.stopped` (by the user
  or a client), and the feature `events` in `diagnostics`.
- The companion listens to `events/stream`: Activity and Listen refresh at once, list your edits in Cubase and mark
  change sets you changed by hand since.
- `run_command` names the window it acted in, and `in: "project"` gives the focus to the project window first (after
  a project is opened the Pool has it, and Select All then selected in the Pool while reporting success).
- Every tool result carries `since_your_last_call` when something happened since the client's previous call.
- `get_events` and `wait_for_event` (returns on the first matching event; progress, cancellable).
- The MCP Events extension (`io.modelcontextprotocol/events`, SEP-3415) on the 2026-07-28 endpoint: `events/list`,
  `events/poll`, `events/stream`, also through `cubase-mcp-stdio`. `tests/events_test.py` covers all three ways.
- `review_passage` (issue #63): an opt-in review per client of one passage of one track. `arm` captures its parts by
  id and content; `check` (optionally waiting) follows the journal, ignores playback that only ended, the
  assistant's own edits (they become the new baseline), renders, other tracks and events repeated after a
  reconnection, waits until the track settles after the user's stop or edit, then confirms fresh, changed and removed
  parts by content and names their origin (recording, edit or uncertain, with why; missed events make it
  uncertain). Only the confirmed passage is analyzed: timing outliers and the bar that drifts most (MIDI notes or the
  attacks of an audio track, insufficient evidence named), chords with alternatives, optionally levels, and a loop
  with a bar of context offered as a `locators` call that is not made. A delivered review is not repeated; watching
  ends on a project switch, a deleted track, a pause or `disarm`. It never changes anything and works in observe
  mode. The decisions are pure logic (`review.h`) with unit tests for playback-only stops, loop recording, a take
  written with the stop, an edit right after stopping, own edits, duplicates and an interrupted event stream.

### Recovery
- Every result of a change carries `recovery`: the undo steps the call actually recorded in Cubase (counted, also
  when a call fails half-way), the exact calls that restore mixer, send, EQ, strip, plug-in parameter, bypass,
  side-chain and locator values (which Cubase does not undo), or what was lost.
- Replacing or removing a loaded plug-in, strip module or instrument loses its settings and is refused unless the
  call passes `discard: true`. Loading the same plug-in again keeps it.
- The documentation no longer claims that every edit is one undo step.

### Robustness
The extension runs inside Cubase, so nothing a client sends may end or freeze Cubase:
- **Security:** a client could switch the debug tools on for itself: `export_delivery` and `check_delivery` created
  any folder they were given, and a folder named `debug` in cubase-mcp's settings folder was the switch. The switch
  is now a regular file of the user's, no tool writes into that folder, and the debug tools need the mode `full`.
- **Security:** access modes counted the name a client gives itself, so any client could take a trusted client's
  rights by its name. A mode above the default now needs the client's key from `access.json` (`"keys"`; header
  `X-Cubase-MCP-Key`, or `CUBASE_MCP_KEY` for the stdio bridge); the companion makes the keys, sends its own, and
  keeps the file readable for the user only. Lowering by name needs none.
- **Security:** `export_delivery` with `confirm` and `check_delivery` into a folder of the client's choosing write
  the user's files: refused in `observe`. The delivery manifest is written through a temporary file of its own.
- **Security:** requests browsers mark as a page's are refused, also from web apps on this Mac; the content type
  must be exactly `application/json`.
- A call that changes the project no longer waits without end behind one that hangs in a blocked Cubase: it gets
  the same refusal. The watcher skips its passes while Cubase renders or its main thread is busy, instead of
  holding its locks while it waits. Exports count as cubase-mcp's own operation in that refusal.
- The heartbeat timer stops with the last plug-in instance; calls of the handshake revisions still running are
  cancelled then; Cubase code (`release`, `addRef`) no longer runs while one of cubase-mcp's locks is held, where
  a fault would have left it taken.
- Request bodies are limited for all connections together (64 MB), not only each (16 MB); the names learned at
  `initialize` are bounded. The stdio bridge sends `initialize` before the requests after it, drops a request
  cancelled before it went out, and refuses JSON nested more than 64 levels instead of crashing.
- When Cubase's main thread is blocked (a plug-in waiting for itself, a long export), a new call is refused at once
  with the reason instead of hanging until the client gives up, and `cubase_status` still answers, with
  `main_thread` (responding, seconds silent, an own operation still running). A heartbeat timer on the main queue
  tells.
- `sing_melody`: a render waits for every sung line still synthesizing, not only the newest (a short line sung after a
  long one cut the wait short, and a render that starts too early blocks Cubase for good). The wait grows with the
  sung voices in the project; the result says `ready_in_s` and `voices_in_project`, and warns above 16 voices (a few
  dozen stalled Cubase for minutes in the songwriting pilot).
- An audition list that cannot be read is an error that names the file, never an empty list: before, the next
  `prepare` saved over it and the render cache could delete the takes it played. Beyond 100 open auditions the
  answer names the ones dropped (`dropped_open`).
- The songwriting pilot goes on after a run that fails in Cubase (not recorded, so a resume runs it again), waits
  for a blocked Cubase and stops resumably when it stays blocked, always removes a brief's tracks, writes its state
  whole, and clears tracks left by an aborted run before it starts one.
- HTTP server: no exception leaves a connection thread (a malformed JSON-RPC field gets a 400 answer); no SIGPIPE
  when a client goes away mid-answer; at most 64 connections; the whole request must arrive within 30 s and a client
  that stops reading is dropped after 10 s; chunk sizes are checked; JSON nested deeper than 64 levels is refused;
  answers replace invalid UTF-8 instead of failing. Before Cubase unloads the extension, running connections are
  ended.
- Tool calls: an exception outside a handler becomes an error result; positions, grids and numbers must be finite
  (positions within 10^6 s); a render is at most four hours; automation ramps have at most 4096 steps and a call 20000
  points; `compare_tracks` takes at most 12 tracks; a note, part or marker id may appear only once per edit; a
  render of tracks that cannot be soloed fails instead of rendering the whole mix.
- The crash guard only catches faults of the guarded call on the main thread; a fault on another thread (audio
  engine, another plug-in) goes to the handler that was there before, so Cubase's crash report stays right.
- A wrong value type in `access.json` means observe, like a broken file. Audio files are read only as far as they
  are long, whatever their header claims. A host request that timed out before Cubase's main thread got to it is
  dropped instead of running later.
- Event watcher: exceptions are contained, the change hooks are thread-safe and stopping never waits for a lock held
  by a tool call. It holds a reference on the project it watches, so it can always take its change notification
  away again (also from a project that stays open in the background after a switch, or was closed meanwhile), and
  a new project can never be taken for the old one because it happens to get the same address.
- Debug tools run guarded; their handles say whether they hold a reference, borrowed ones are forgotten when the
  project changes, at most 1000 are kept, and everything they registered is removed before Cubase unloads the
  extension.
- `write_automation` can remove a lane with its points (`remove_lane`, one undo step, as Cubase's Remove
  Parameter); it checks its input before Cubase creates the automation lane: a refused call leaves no empty lane
  (which would have no undo step). Objects made for an edit that is then refused are released, and the preset
  loading paths look up every Cubase function before they allocate anything.
- The log (`~/Library/Logs/CubaseMCP.log`) is rotated at 10 MB and keeps one older file.
- `tests/robustness_test.py` sends malformed and hostile input to the test host (which, like Cubase, does not ignore
  SIGPIPE) and checks that it keeps answering.

### Build
- The extension, the bridge and the test tools are built for macOS 15, the oldest macOS Cubase 16 supports (they
  carried the build machine's macOS as their minimum and would not have loaded on older systems); the release
  check refuses binaries with a newer minimum.

### Correctness
A review of what the tools answer and do (not whether they hold up) found these, all fixed:
- An audition still waiting for the musician's pick is no longer dropped, nor the audio it plays: the server kept
  the newest 20 auditions and the newest 50 renders, so a long session (the songwriting pilot made 60 renders and
  24 auditions) lost the first ones before anyone listened. Auditions waiting for a pick are kept (up to 100),
  decided ones make room first, and the takes of a kept audition stay in the render cache.
- `write_notes` refused a note right at a part's start ("starts outside the part being written (9.1.1.0 on)") at
  tempos Cubase stores inexactly (100 BPM is 99.999992): its seconds differ from Cubase's musical time in the last
  digits. Positions within 0.1 ms now count as the same. Found by the songwriting pilot.
- Found by working through the skills' scenarios in Cubase (issues #81–#92):
  load_preset refuses a preset of a plug-in Cubase does not offer (MediaBay still lists, say, HALion 4 presets):
  Cubase answered it with a modal "The preset could not be loaded" dialog that blocked every later call.
  analyze_audio and the other range tools refuse `section` together with `from`/`to` instead of quietly using the
  section. Reverting a change set that created the arranger track and switched arranger mode on completes (turning
  arranger mode off with no arranger track left is a no-op). set_plugin_params sets a stepped parameter by its
  shown text ("1 / 4" became "1 / 2"). create_variations gives each preview its revision and the source's tempo.
  import_audio reports the track and events as Cubase made them (it names events after their files).
  audition_sounds copies the phrase as [from, to) and starts its renders just before `from`, so the first note
  sounds and a note on `to` is left out; analyze_timing reports a phrase that rushes or drags as `drift` (the mean
  and the groove slots averaged it away), names hits more than a third of the grid away (`far_from_grid`: they may
  belong to the next line) and says that audio attacks include breaths and noise; write_markers moves and resizes a cycle marker in one update (pos with end
  kept the old length); analyze_audio of a file refuses `to` and `section` instead of measuring the whole file;
  compare_structure lists a gain step under level_changes also in music that varies from bar to bar and when the
  sections are given, and proposes no section to omit or lengthen after a reference with one section only;
  project_overview calls the marker track "marker" (and the tempo and
  signature tracks by their names) instead of Cubase's class name; revert_changes takes a set_plugin_params call back parameter by
  parameter (one parameter changed since blocked all of them), and a refused call that changed nothing no longer
  appends the plug-in's whole parameter list (38 KB) to its error; add_track type fx counts Cubase's own creation step in undo_steps (an
  unnamed FX channel reported nothing changed, a named one one step of two); a preset of a missing plug-in is unavailable (it came back as loading), a
  preview the user renamed or mixed is kept like one whose notes changed, and the answer no longer calls the solo
  files level-matched (their gain_db is the match). A write_controllers ramp covers [start, start + length): its end value
  lands one tick before the end, so a ramp up to a part's end no longer grows the part and two ramps that meet no
  longer write the point twice. analyze_audio of a server render with timeline "bars" reads the render's start from
  its record instead of quietly cutting even pieces (a file of unknown position says so). The listening helper names notes as Cubase does (MIDI 60 = C3), lists
  hits shorter than 30 ms in `short_hits` and splits a legato line where its pitch steps (it reported six slurred
  notes as one confident G3).
- Listening evaluation: skills no longer name their evaluation case, fixture or expected answer (the agent loads
  them; the checks moved to `docs/skills.md`, and CI refuses a leak). A comparison case gets the original as well
  as the variant. Fixture variants differ from the original only in their key's bars: each noise hit has its own
  seed and every file uses the original's level (CI checks it sample by sample). The scorer counts a change as
  correct only for the right role in the right bars and nothing more (issue #80).
- Renders of chosen tracks (export_mix and analyze_audio with `tracks`, render_contexts' solo views and the rest)
  restore the mixer's solos as they were when a track sends to an FX channel: the channel follows the soloed track,
  and its state was read after that and restored as the user's, so solos stayed on and the next view was refused.
  A track muted in the mixer is no longer soloed (Cubase plays a soloed muted channel): it stays silent, a view of
  muted tracks only says so instead of rendering. set_sidechain finds the side-chain input in any channel's routing
  menu, not only the first one's (a group or FX channel the track plays through does not offer it).
- The companion's demo song accepts a new empty project in which Cubase shows its input and output buses as tracks
  (an "Input/Output" folder with Stereo Out): those were counted as the musician's tracks and the demo refused to start.
- A render's revision now includes its content, not only name, size and modification time: on a file system that
  keeps whole seconds (HFS+, exFAT; an external drive) a take re-rendered at the same path within the same second and
  with the same length kept its revision, so a vote or a pick could be counted for audio nobody heard. The extension
  and the companion compute the same value; a settled file's content hash is reused, a fresh one is read each time.
- Musical time: tempo ramps are read from Cubase and followed (positions after a ramp were off by bars), with the
  shape Cubase itself uses (tempo linear over the beats; checked against its own conversion); `set_tempo` can write
  a ramp (`ramp: true`, an accelerando or ritardando up to 'at'); a position
  like "2.5" (beat 5 in 4/4) or "3.0" is refused instead of carried into the next bar; quantizing, quantize_audio,
  timing analysis and groove transfer also snap to the next bar line in odd meters (7/8) and with grids that do not
  divide the bar; the groove tools use note starts that are not rounded; `get_controllers` with only `controller`
  returns that controller; a cycle marker's length in bars counts each bar in its own signature.
- `write_notes` replace clears the range on every part of the track (it cleared one part and grew it over the next);
  a part never grows over the next part, notes go into the part they start in, and a note (or controller) that would
  start in no part at all is refused before anything changes. `edit_arrangement` computes copies and moves in beats
  from exact positions: 16 duplicates no longer drift off the bar line, and parts moved into another tempo keep their
  distance in bars; a part that keeps its length in beats is accepted as moved whole.
- `revert_changes`: changes are taken back strictly newest first, each undo checked right before it runs (the
  fingerprint, and that the revert itself added no undo steps); two changes of the same channel in one set are both
  restored (the older was taken for a conflict); meters of plug-ins no longer make every parameter restore a
  conflict; parameter names match without case, as when they were set, and a missing old value makes the recovery
  partial instead of an empty restore; `import_audio`'s undo step is counted; how many steps Cubase really undid is
  checked (and more than 50 are undone in chunks); `write_automation` puts automation read (R) back as it was; a
  set reverted by deleting what it wrote no longer counts as undone for older sets. A hand edit since the set
  (also one that left the content as it was: a note moved and moved back, an undo and a redo in Cubase) is
  recognized from Cubase's change notifications, so the revert no longer undoes it instead of the set's steps;
  mixer, send, EQ and plug-in parameter restores put back the exact value (they were rounded to 0.1 dB, one pan
  step, the EQ's shown digits and 0.0001 normalized); an automation lane the reverted call created (Cubase has no
  undo step for creating one) is removed again once it is empty, as its own undo step; Cubase's change notifications
  that arrive late after a tool's change are no longer taken for a hand edit (the watcher closed the tool's
  one-second window at its next pass, so a quick revert sometimes deleted instead of undoing).
- Revert (issues #22, #24): native undo is used only if every undo step from the set's first undo-kind change on
  is the set's own; a step of another client, a hand edit or a change already taken back by deletion between two of
  the set's changes (A1, B, A2) made the undo take B back and leave A1 while reporting complete. Such a set is now
  taken back by deleting what it wrote. A revert preview (no `confirm`) changes nothing: an open set stays open and
  the client's next call still joins it (`set_open` in the preview); only a confirmed revert closes it.
- Selective revert (issue #23): a note the set wrote is deleted only if it is still exactly as written, also when
  Cubase kept its id through a later velocity or position edit; ambiguous matches (the same note twice) stay. A
  part or a track the set created is removed only when nothing is left in it after the cleanup (no later notes,
  controller events or parts). What was left in place is reported as a `conflict` with the reason, and such a
  revert is not `complete`.
- Revert and the history limit (issue #25): when a set's oldest changes have left the history (it keeps the last
  500), `list_changes` marks the set (`missing_from_history`, `recovery_incomplete`), the plan names the gap, no
  native undo runs across it, and the revert is never reported complete.
- MIDI selections in `analyze_timing` and `transfer_groove` (issue #26): an explicit `notes` list is exactly that
  selection in the analysis, the dry run and the edit (`analyze_timing` ignored it); `notes: []` is refused instead
  of meaning the whole track; one stale id refuses the call; a track name two tracks share is refused (naming
  both ids) instead of taking the first.
- `run_command` with `in: "project"` (issue #29): runs nothing when Cubase's main thread does not answer or the
  project window is not unique; the window must end with " - <project name>" ("Song" no longer matches "Song
  Alt"), and the key window is checked again in the same main-thread turn as the dispatch, so a focus change in
  between cannot redirect the command.
- Two running instances of the same client (issue #33), e.g. two stdio bridges both calling themselves "AppC 1",
  are told apart by their connection: each keeps its own open change set, its own events (an instance is not told
  its own edits, the other one is) and its own request ids for cancellation; the client name shown stays the same.
- Event replay (issue #34): `notifications/events/active` announces where the replay starts, not where it ends, so a
  client cut off before the pending events arrive resumes without losing them; the companion stores a cursor only
  after the event it belongs to was handled, and keeps a history-gap flag when the journal no longer reached back.
- Verified compatibility (issue #43) holds for the tested pair of Cubase build and extension version: a newer
  extension on the same Cubase build reports its features as untested and names the version that was checked.
  The checked pairs (with commit, date and suite) live in `source/verified_builds.h`, which the extension reports
  from; `scripts/check_compat_table.py` keeps the table in docs/compatibility.md in step, and the release steps
  set the version before the live checks.
- `render.finished` (issue #35) is announced only for calls that rendered; `compare_reference` of an existing
  `file` only reads it and announces nothing.
- `audition_sounds` (issue #55): a MIDI phrase played by up to four presets, each on a preview instrument track
  with a copy of the phrase's notes and controllers and the source's output; the source's instrument is never
  touched. Each preview is rendered alone (waiting for samplers that load in the background), its fader matched to
  the source's loudness, then in the mix with the source muted and only that preview playing; mute states are put
  back. Ready, silent and unavailable presets are told apart, and inserts and sends a preview does not copy are
  named. Finishing keeps the chosen preview and removes only the previews the user did not edit; cancelling
  removes them all.
- `find_similar_sounds` (issue #56): instrument presets ranked by how they sound against a reference excerpt
  (attack, decay, brightness, low end; level does not count), optionally shifted ("shorter decay, darker"), with
  the differences in words. Candidates come from the MediaBay text and category search; each plays a probe note on
  a temporary track. Measurements are cached per preset file and probe; the MediaBay database is only read.
- `create_variations` (issue #49): variations of one MIDI part as proposals that change nothing. Repeatable
  transformations (sparse, with space around focus pitches such as the snare; anticipate, chord changes first;
  dynamics) with amount and seed, and candidates the client writes itself; locks (first note of each bar,
  downbeats, note ids, positions), register and note-length limits, impossible constraints refused. Each candidate
  has a stable id bound to the part's revision (notes, controllers, tempo and meter), a musical diff and
  `rhythm_identical_to`; `apply` writes one back in one undo step, leaves controllers alone and is refused when the
  part changed since the proposal.
- `create_variations` revoice (issue #53): new inner voices for the chords of a MIDI part, with the top line, the
  bass and locked notes kept exactly; close or open, within a pitch range, with as little movement as possible from
  chord to chord; timing, velocity, length, channel and controllers stay. The harmony is a reading the producer
  chose (`chords`), else the chord track, else an estimate with the other pitched tracks (parts scope of #48) or the
  part alone; an ambiguous estimate (C6 or Am7/C) leaves its chords as played and lists the readings. Per bar: the
  chord and where it came from (with the estimate where it differs), moved voices, kept outer voices and what could
  not be satisfied. Chord track events are decoded as Cubase stores them (root, interval mask, bass; checked live
  with `write_chords`, #67), shown with the raw event.
- `create_variations` preview (issue #50): each candidate is written into the part (by its id), rendered through the
  track's own instrument and routing (the track alone or the mix) and undone; per preview the file, its peak, whether
  the part sounded as proposed and how it was restored. A change made by someone else during the render is never
  undone: the part's notes are written back instead and the steps left in Cubase's history are reported. A preview
  is recorded as no change. `apply` writes into the part by its id (overlapping parts of the track are left alone),
  re-reads it and reports `verified`. Cubase's track versions are not used.
- `create_variations` combine (issue #52): a base take with ordered ranges from other takes (earlier entries,
  `original`, or a MIDI part over the same time by id), as from/to or a bar pattern ("the last beat of every fourth
  bar", meter changes included). Overlapping, empty, out-of-bounds and unknown ranges refuse the candidate with
  reasons. A note belongs to the range it starts in; a note held into another take's same pitch ends there (no double
  trigger). Controllers are not combined; sustain pedal and pitch bend at a join are flagged. Per candidate: which bars
  came from which take, notes kept and replaced, and each join with a loop range and what to listen for.
- `compare_tracks` (issue #47) says when two tracks compete: per conflict the overlap in seconds and as a fraction
  of the time either sounds in that band, and the strongest ranges as project positions to loop (from the same
  renders, in about 93 ms frames). Tracks that are strong in the same band but take turns are listed under
  `alternating`, no longer as a conflict; the results are worded as possible masking.
- Muted parts (issue #48) no longer count in `analyze_harmony`, `analyze_timing` or the source groove of
  `transfer_groove`: `parts: "all"` (`source_parts` for the groove source) reads them too, results report the scope
  and how much was left out, and a passage whose every part is muted is insufficient evidence. Notes given by id are
  read exactly as given, and the notes `transfer_groove` edits do not depend on the source's scope.
- Documentation (issue #42): the tool reference no longer claims that every destructive tool is undoable in Cubase;
  it points to the result's `recovery` field and gives an example of each kind. README and server instructions say
  when a revert uses Cubase's undo and when it is selective, partial, or deletes edited notes (issue #23). The
  offline CI regenerates `docs/tools.md` and fails when it differs from the checked-in file.
- `write_notes` (issue #27): `replace` without notes needs an explicit positive `length`, and a length of 0 or less
  is refused before anything changes (an empty replace used to clear one bar by guess).
- Plug-in and channel-strip parameters (issue #28): the whole batch is resolved and checked (name, index, read-only,
  value) before the first value is written, so a meter or an unknown parameter later in the list no longer leaves
  the earlier values applied; if Cubase refuses a value on the way, the ones already written are put back.
  `set_channel_strip` switches the bypass only after the parameters were accepted.
- Mixer: a level given as text must be a number or "-inf" (any text used to mean silence); a fader pulled to -inf
  by hand is reported as such (it read as 0 dB).
- Watcher: the baseline is taken right when a tool's change ends, so a user edit made just after it is never
  absorbed; during a render the mixer baseline is dropped in both paths.
- Clients: every stdio bridge is a client of its own (they shared one name, change set and access mode); legacy
  cancellations are matched per client; a client set to `paused` gets no events; `observe` allows reading the
  cursor, play and stop, dry runs and revert plans; only play, stop and record by a client make the next transport
  event the client's.
- Events: a cursor from an earlier run reads from the oldest event kept, as documented (`wait_for_event` with one
  used to wait until its timeout); `since_your_last_call` lists the newest events, not the oldest, and only the
  current selection; `wait_for_event` says when there are more.
- JSON-RPC: an id of `null` is an invalid request, a notification is never answered, an empty batch is one invalid
  request, and batches are refused for 2025-06-18 and later; the 2026-07-28 path checks `jsonrpc`.
- Audio: surround files are weighted by their channel mask (WAVE_FORMAT_EXTENSIBLE) as BS.1770-4 asks: LFE left
  out, side channels (or back channels of a 5.1 or quad without sides) at 1.41, the back channels of 7.1 at 1.0;
  a slice keeps its file's clip level; clipping in 16-bit (and 8-bit) files is counted on the positive side too, and the note says only what is
  true (samples at full scale, true peak above 0 dBTP, or both); `compare_tracks` judges main bands per octave and
  keeps tracks with the same name apart; `render.finished` is sent for `compare_tracks` and `compare_reference`
  too; an even timeline is labelled with project positions; a pause stops a render with "the user paused" instead
  of "cancelled"; the spectrum window grows with the sample rate (96 and 192 kHz); `compare_reference` leaves out
  bands that one file's Nyquist frequency cuts.
- Automation targets (issue #57): `list_automation_targets` lists what a track's channel can automate, with
  identity, unit, range and current value: the volume, pan and mute lanes (writable), the routed sends (slot,
  destination) and the insert plug-ins' parameters (slot, plug-in, index and the plug-in's own `param_id`).
  `get_automation` and `write_automation` take such a `target`; a send or plug-in target is checked (a stale
  destination, plug-in or parameter id, an ambiguous name and read-only parameters are refused). `get_automation`
  reads the existing lane of a send level (dB) or plug-in parameter (the plug-in's own text);
  `list_automation_targets` says per send and parameter whether a lane exists, how many points it has and whether it
  is `writable`. `write_automation` creates and writes these lanes like volume (points in dB, or the plug-in's text
  such as "2.5 kHz" or `normalized`; one undo step, read back); the lane is made through Cubase's own
  `IAutomationEx` lookup by the device's path below the channel, the slot found by its fingerprint. A revert removes a
  lane the call created while it is empty and puts the value the channel played before back (playback of a lane
  leaves the last automated value on the control). Nothing imitates automation with timed writes. `get_plugin_params` marks parameters that have a lane (`automated`) and says whether the track reads
  automation; `watch_sound check` adds a note when a changed parameter has a lane while R is on, so a value that
  comes from the lane after a stop is not taken for a hand change. `write_automation` replace keeps the curve outside
  the range exactly (`keep_outside`, default on: guard points at the edges, also where the curve was moving), clears a
  range with from/to and no points, takes
  `normalized` values, previews with `dry_run`, and reads the lane back (`verified`). A revert whose undo is unsafe
  (other undo steps on top) writes the lane back as it was when the lane itself is unchanged since, and reports a
  conflict when it was edited: the event stream says that something was edited, the lane says what.
- The track's automation buttons through MCP: `get_mixer` reports `automation_read` and `automation_write` (R and W),
  `set_mixer` switches them with the recovery that puts them back. With W on, Cubase records what a tool or the user
  changes during playback. `get_mixer` lists in `follows_automation` the volume, pan and mute values that playback
  takes from their lanes (R on, lane present); the mixer watcher no longer reports such a value moved by playback,
  for instance at the end of a render, as the user's hand change.
- `automation_gesture` (issue #58): delay throw, reverb swell, filter rise or fall and level dip over bars, beats,
  markers, a section or a selected part or audio event, on top of the curve that is already there (it keeps moving
  under the gesture, and the curve before and after stays). Finds the plausible send or cutoff and asks when there
  are several or none; previews the points with values, what it replaces, the value right after the end and a
  listening range with pre-roll and tail; `apply` writes one undo step on the volume, pan, send or plug-in lane and
  checks the value after the end; a send gesture also names the return channel's volume (disclosed as affecting every
  track sending there). The recovery of an applied gesture without `target` addresses the lane the gesture chose.
- `tune_to_target` (issue #60): one gain-like control (fader, send level or a plug-in parameter) tuned to a
  measured outcome, e.g. the bass stem 2 LU down in the chorus within 0.5 LU. The control is resolved and checked
  first (one writable parameter, no fader driven by automation), the scope and render cost are in the answer, and
  every render counts against `max_renders` (baseline, optional repeat for the render spread, optional full mix
  before and after). Bounded steps (slope guess, then bracketing and interpolation), each written, read back and
  measured; stops on convergence, silence, budget, an unreachable target (range limit or saturation), a response
  that is not monotone, cancellation, a hand move of the control or another project. Trace, best result, final
  value read back and verified flag; not reached or interrupted puts back only what the trial still owns.
- `tune_to_target` uses the stored render-variation baselines of issue #54: `render_spread` stored (default) reuses
  a baseline of the same project, range, tracks, routing and notes without a render and never renders extra (without
  one the spread is reported as unknown); `auto` renders the baseline twice when no stored one matches and the budget
  still leaves three trials, and stores that as a baseline; `measure` and `off` as further alternatives (`repeat_baseline` stays as the older form). The plan of renders is in the answer, stored baselines
  passed over are listed with why, and a tolerance below the render spread is said and the result not called
  verified (issue #60).
- Mix setups (issue #61): `capture_mix_setup` saves selected channels as a versioned local recipe (level, pan,
  output, insert plug-ins in slot order with bypass and every writable parameter with unit and the plug-in's
  parameter id, channel EQ, strip modules, sends by destination name, side-chain state), with what it depends on
  outside itself and its limits; no audio, MIDI, automation or project ids. `apply_mix_setup` shows per explicit
  mapping what would change (from -> to), what is the same, skipped (missing plug-in, a send destination that does
  not exist here, side-chains, instruments) or a conflict (occupied insert or strip module, a send going elsewhere:
  never silently replaced; `replace_occupied` with `discard`). With `apply` the whole plan is resolved first, the
  steps run through the existing setters with their own recovery, are verified by fresh reads, and a cancellation
  stops between steps with the applied ones in the recovery.
- Mix findings to listening loops and experiments (issue #59): `review_mix` turns measurements into a short,
  ordered list of findings (clipping and stereo cancellation risk per bar of the mix; with `tracks`, competition in
  a band where two tracks sound at the same time, from `compare_tracks`), each with what was measured, how sure it
  is and why it may be wrong, a loop ready for the locators, and where one track can be changed a
  `try_mix_experiment` call. `try_mix_experiment` dips one track in a passage with volume automation, renders the
  passage before and after and returns the measured change plus the change set to keep or revert; a cancelled or
  failed after-render writes the lane back.
- More mix findings, each with evidence and a way to try it (issue #59): `review_mix` now also reports level spikes
  and jumps between bars, a build-up of low end, 2-6 kHz (harshness) or 6-20 kHz (sibilance), a low end that drops
  out, the stereo image collapsing towards mono and peak-to-RMS squashed, each against the reviewed range's own median
  (thresholds are named constants in `mix_review.h`), and the level a mono fold loses where cancellation is likely.
  With `tracks`, the per-track renders also name the track behind a finding of the mix (the one with the highest
  peak, the one out of phase on its own, the one that rises or carries the band), so more findings get an
  experiment. Every finding says what to listen for; every experiment carries a preview of the tracks, parameters
  and time scope; at most three findings of a kind. `try_mix_experiment` gains `kind: eq_cut`: a cut on a channel
  EQ band that is off, or, when all are on, the one doing least (bands 2 and 3 first, never a pass, cut or notch filter) or the `eq_band` asked for (the preview says a band in
  use is taken over and shows its setting, which the revert puts back exactly); it changes the whole track, so without `confirm_whole_track` it only
  returns a preview and changes nothing; revert_changes puts the band back, or reports a conflict and keeps a
  later hand edit. Both kinds now also report peak, crest and stereo correlation before and after.
- Second review against the issues' acceptance criteria:
  - `revert_changes` never undoes across another client's `undo` or `run_command` between a set's changes: they
    move Cubase's undo history without recording steps of their own (#22). A confirm applies only the plan that was
    previewed: when the set grew or the project changed since, nothing is applied and the new plan comes back with
    `plan_changed` and a `plan_id` to confirm (#24). A track the set added stays when automation or inserts are on
    it now, not only parts (#23).
  - Parameter batches: a value text the parameter cannot read and a `normalized` outside 0..1 are refused, not
    clamped; `set_channel_strip` takes back a module it loaded when the rest of the call is refused (#28).
  - `run_command in: project` never takes the Pool or the MixConsole for a hidden project window (#29).
  - `transfer_groove` without a grid reads a swung source on 1/8 when that gives more notes a groove (the demo's
    chorus moved nothing on 1/16), says which grid and which source parts it used (`source_scope`) (#40, #48);
    muted parts are counted only inside the analysed range; the `parts` option says it is part mute only (#48).
  - `compare_tracks` names conflicts by the tracks' Cubase ids (#47). The variation revision includes the project
    (#49). `combine` flags a controller jump (CC11, CC1, ...) at a join and is tested for pitch bend (#52).
  - `tune_to_target`: `dry_run` shows the control, range, measurement and render cost before anything is rendered;
    an automated send or plug-in parameter is refused like the fader (#60).
  - `capture_mix_setup` and `apply_mix_setup` flag automated lanes on either side; an output the destination does
    not offer is skipped (`get_mixer` of one track lists `output_choices`) (#61). Every insert carries its VST3
    class ID (`class_id` in `get_inserts` and in a captured setup), and a setup matches plug-ins by it: a plug-in of
    the same name but another class in the destination slot is a conflict, not the same plug-in (#61).
  - `apply_mix_setup` reports progress per step, so a client can stop between steps; a stopped apply keeps its
    applied steps in the change set and `revert_changes` takes them back. Its revert compares each applied step
    with the part of the channel it changed: a value adjusted since is kept (a conflict), the other steps are taken
    back, instead of keeping the whole apply (#61).
  - A call belongs to the change set that was open when it started: `end_changes` arriving while a call still runs
    (a stopped call finishing its step) no longer moves that call into a change set of its own.
  - `project_overview` lists a track's Track Versions (index, name, id, which one is active), read from the track
    itself without the selection (#50; docs/research/track-versions.md). `update_track` with `version` (index or name)
    makes one of them active: Cubase's own "Switch to Version", for that track only, one undo step, checked by a
    fresh read.
  - `render.finished` of a call that rendered several files (`compare_tracks`) lists all of them in `files`, also in
    `get_events` and the events every result reports (#35). A transport change the watcher notices late is still
    the client's whose call caused it, not the user's.
  - A client that agreed on protocol 2024-11-05 gets no audio content block, only a note (#62). Two instances of one
    HTTP client with the same User-Agent are told apart by the `Mcp-Session-Id` handed out at `initialize` (#33).
  - Companion: a new B is decoded before it replaces the one you hear (#32); the per-change lines of a revert show
    after a failed B too (#31); missed events are said in Activity (#34); a rollback refuses a kept set without a
    bridge or a kept companion without its MCP bundle, in the app and in `install.sh` (#37); Ready names the
    assistant that connected and its own access setting (#38); the demo asks again when Cubase MCP does not
    answer whether the same project is open, and says so instead of "another project was opened" (#30).
  - Release notes of a prerelease name its tag in the install line (`releases/latest` skips prereleases) (#41).
  - "Verified" now also needs the same sources: every build carries a hash over `source/` (`diagnostics` reports
    it as `source_hash`), and a development build under the same version number is untested until checked (#43).
  - `audition_sounds`: a preview that stays silent is probed with a middle C, so "loading" (nothing sounds at all)
    and "silent" (it sounds, not with these notes) are told apart; an expression map on the source is listed as
    not reproduced on the previews (#55). The chord-track decoding of `revoice` is described as checked (#53).
  - The companion says when both locators are at one position instead of asking to set them (#39).
  - `review_passage` offers close and open voicing alternatives with the harmony (proposals by `create_variations`,
    nothing written) (#63). `watch_sound` pins the routing and the phrase too and says when they changed, so a
    difference is not taken for the sound's (#64). A `create_variations` preview names its change set (`null` when
    every candidate was undone) next to project and revision (#50).
  - Whether a revert may undo is decided by a pure function (`source/revert_plan.h`), unit-tested in the portable
    suite with the cases of #22 and #25 (#46).
  - `audition_takes` names the passage every take renders: project, tracks and range (#51). A plug-in automation
    target that names another plug-in than the slot holds is refused (tested, #57).
  - `find_similar_sounds` drops descriptors measured before a preset changed (`stale_dropped`) and marks presets
    that share a name (#56).
  - `compare_structure` compares dynamics across each transition too (true peak over loudness, so gain cancels): a
    squashed chorus shows as denser dynamics, not as another arrangement (#65).
  - `compare_structure` infers keys from the audio (#65): the file's and each section's (a chroma against the
    Krumhansl-Kessler key profiles; unknown, with the reason, for drums or noise), the key relation of aligned
    sections (same, relative, parallel, +N semitones), and a modulation only one of the two has as a difference.
    With an inferred or given tempo, a section with a tempo of its own is listed under `tempo.changes` and the
    bars are marked as estimates.

### Compatibility and diagnostics
- `diagnostics`: per feature verified, untested or unavailable on the running Cubase build, with the reason and
  what to do; how the internals were found; tool call and failure counts. No project or track names, paths,
  musical content, arguments or error texts. `cubase_status` lists the feature states.
- [docs/compatibility.md](docs/compatibility.md): the checked builds with their evidence.
- The live suite and the agent evaluation refuse to run in anything but a new, empty scratch project.

### Contributing
- Git hooks (`scripts/install_hooks.sh`): pre-commit checks the staged files (whitespace, YAML and workflows,
  shell and Python syntax, JSON, plists, Agent Skills front matter, the compatibility table, forbidden files);
  pre-push builds and runs the offline tests. CI runs the pre-commit checks over every file.
- The live suite no longer depends on what is installed on the machine: its sounds are Steinberg factory presets
  chosen by name, and the refusal of a preset whose plug-in is missing is tested with a preset the suite writes
  itself (`~/Library/Caches/cubase-mcp/test-presets`, listed by `list_presets` in debug mode only) instead of an old
  library that happens to be left over. Its audition check now reaches the "silent" path on every machine.
- CI: a run whose macOS job got no runner from GitHub is started again (at most twice, `retry.yml`); the macOS
  job has a 60-minute limit.
- Listening evaluation (issue #80): a first live baseline with Claude Code under the measurements and helper
  conditions (docs/evaluation.md). It found three scoring bugs, fixed: the helper condition counted as a failed
  delivery, an agent's own part name was scored against an empty reference, and "none"/"neither" on an A/A pair
  counted as a preference. Reports keep each frozen answer.
- `tests/audio_delivery.py` (issue #72): a probe MCP server with four random tone pairs whose answer stays on the
  server until a guess is recorded, and a runner that asks a client (Codex, Claude Code or any command) to listen,
  with and without `structuredContent` and with a missing-audio control. Delivery counts only with the clip's audio
  in the client's own session log; uninstalled clients and runs without `CUBASE_MCP_DELIVERY_LIVE=1` are recorded as
  skipped. First result: Claude Code 2.1.347 saves MCP audio as a file and does not pass it to the model. CI runs
  the offline checks (`tests/audio_delivery_test.py`).
- Songwriting pilot (`tests/song_pilot.py`): three methods with the same budget on twelve briefs over four starts
  (a direct draft, the existing skills in a row, the variant comparison of `cubase-song-session`), each in its own
  bars of one disposable project with only its method's skills. It counts failures, lock violations, sung lines
  against the budget, usable demos, time per usable demo and different ideas; the hooks go into a blind audition
  with an identical and a level-only control and a second round, and the musician's pick decides, since audio does
  not reach every client's model (#72). Any agent client (`CUBASE_MCP_EVAL_AGENT`); CI runs the offline checks
  (`tests/song_pilot_test.py`).
- [CONTRIBUTING.md](CONTRIBUTING.md), issue forms for regressions, Cubase version reports and musical feature
  requests, [SECURITY.md](SECURITY.md).
- Portable tests (issue #46): `tests/portable` builds the musical analysis test and a unit test of the
  host-independent logic (note selection, track references, project window choice) with any C++17 compiler, without
  the VST3 SDK, Apple frameworks or Cubase; CI runs them on Linux.

### Tested with
- Cubase Pro 16.0.5, macOS 27 on Apple silicon.
- Agent evaluation with Claude Sonnet: 29 musician tasks, 52/52 runs of the first 26 and 3/3 of the musical-context
  tasks solved ([docs/evaluation.md](docs/evaluation.md)).
- Live suite in Cubase, including events; edits by hand, selection and project open and close checked as events.
  The checked builds, with their check counts, are listed in [docs/compatibility.md](docs/compatibility.md).

[1.0.1]: https://github.com/johannhartmann/cubase-mcp/releases/tag/v1.0.1
[1.0.0]: https://github.com/johannhartmann/cubase-mcp/releases/tag/v1.0.0
[0.9.0]: https://github.com/johannhartmann/cubase-mcp/releases/tag/v0.9.0
