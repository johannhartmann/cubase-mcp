#!/usr/bin/env python3
"""Generate source/abi_fingerprints.inc from a Cubase executable (thin arm64 slice).

    lipo "/Applications/Cubase 16.app/Contents/MacOS/Cubase 16" -thin arm64 -output cubase_arm64
    python3 tools/abi/macos/gen_abi_fingerprints.py cubase_arm64 > source/abi_fingerprints.inc

The table lets the plug-in find the Cubase internals it needs by their code at run time (source/abi_resolver.cpp,
docs/robustness.md section 4) instead of trusting fixed slot numbers or addresses:

- methods: fingerprint sets of the vtable slots cubase-mcp calls, over all classes derived from the base class
- anchors: slots near them whose fingerprints are unique within +-WINDOW slots in every derived class; they show
  whether and by how much a vtable has shifted (a base class gained or lost a virtual method)
- patterns: non-virtual functions (first instructions) and data references (code around an adrp/add pair)
- pattern refs: what a function's adrp/add pairs load (a class's vtable by RTTI name, a C string by content);
  they tell apart functions whose code is identical except for those addresses (e.g. sibling constructors)
"""
import os
import struct
import subprocess
import sys

sys.path.insert(0, os.path.dirname(__file__))
from abi_scan import Image, fingerprint_words  # noqa: E402

WINDOW = 16
ANCHOR_RANGE = 24
MIN_ANCHOR_LEN = 3

METHODS = [
    # id, base class (mangled RTTI name), slot in the analysed build
    ("Binding::Value::setValue", "N9Steinberg7Binding5ValueE", 29),
    ("Binding::Value::getValue", "N9Steinberg7Binding5ValueE", 30),
    ("Binding::Value::maximum", "N9Steinberg7Binding5ValueE", 33),
    ("Binding::Value::getNormalized", "N9Steinberg7Binding5ValueE", 36),
    ("Binding::Value::setNormalized", "N9Steinberg7Binding5ValueE", 37),
    ("Binding::Value::performEdit", "N9Steinberg7Binding5ValueE", 50),
    ("Binding::Value::beginEdit", "N9Steinberg7Binding5ValueE", 51),
    ("Binding::Value::endEdit", "N9Steinberg7Binding5ValueE", 52),
    ("Binding::ValueProxy::target", "N9Steinberg7Binding10ValueProxyE", 109),
    ("VSTVolumeValue::getGain", "N9Steinberg14VSTVolumeValueE", 116),
    ("VSTVolumeValue::setGain", "N9Steinberg14VSTVolumeValueE", 118),
    ("VSTVolumeValue::dbToPosition", "N9Steinberg14VSTVolumeValueE", 120),
    ("VSTVolumeValue::positionToDb", "N9Steinberg14VSTVolumeValueE", 121),
    ("UMenuValue::populateMenu", "N9Steinberg10UMenuValueE", 106),
    ("UMenuValue::updateRange", "N9Steinberg10UMenuValueE", 111),
    ("UCommandMenuItem::tag", "N9Steinberg16UCommandMenuItemE", 34),
    # IID'd Steinberg interfaces (called through interface pointers: secondary vtables, adjustor thunks)
    ("IProjectInformation::projectCount", "N9Steinberg19IProjectInformationE", 3),
    ("IProjectInformation::projectAt", "N9Steinberg19IProjectInformationE", 4),
    ("IProjectInformation::activeProject", "N9Steinberg19IProjectInformationE", 5),
    ("IProject4::sampleRate", "N9Steinberg9IProject4E", 7),
    ("IProject4::editContext", "N9Steinberg9IProject4E", 16),
    ("IProject4::createTrack", "N9Steinberg9IProject4E", 17),
    ("MMidiPartEvent::node", "N9Steinberg14MMidiPartEventE", 75),
    ("MTrackEvent::node", "N9Steinberg11MTrackEventE", 75),
    ("MTrackEvent::clone", "N9Steinberg11MTrackEventE", 26),
    ("MDataNode::timeFormat", "N9Steinberg9MDataNodeE", 33),
    ("MDataNode::setTimeFormat", "N9Steinberg9MDataNodeE", 35),
    ("IProject4::tempoTrack", "N9Steinberg9IProject4E", 13),
    ("IProject4::signatureTrack", "N9Steinberg9IProject4E", 14),
    ("ITempoTrack::setFixedTempo", "N9Steinberg11ITempoTrackE", 7),
    ("ITempoTrack::fixedTempo", "N9Steinberg11ITempoTrackE", 8),
    ("ITempoTrack::isFixed", "N9Steinberg11ITempoTrackE", 10),
    ("ITempoObject::bpm", "N9Steinberg12ITempoObjectE", 3),
    ("ITempoObject::setBpm", "N9Steinberg12ITempoObjectE", 4),
    ("ITempoObject::type", "N9Steinberg12ITempoObjectE", 5),
    ("ITempoObject::setType", "N9Steinberg12ITempoObjectE", 6),
    ("ISignatureObject::numerator", "N9Steinberg16ISignatureObjectE", 3),
    ("ISignatureObject::denominator", "N9Steinberg16ISignatureObjectE", 4),
    ("ISignatureObject::set", "N9Steinberg16ISignatureObjectE", 5),
    ("IProjectObject2::name", "N9Steinberg15IProjectObject2E", 10),
    ("IProjectObject2::setName", "N9Steinberg15IProjectObject2E", 11),
    ("IProjectObject2::start", "N9Steinberg15IProjectObject2E", 20),
    ("IProjectObject2::setStart", "N9Steinberg15IProjectObject2E", 21),
    ("IProjectObject2::length", "N9Steinberg15IProjectObject2E", 22),
    ("IProjectObject2::end", "N9Steinberg15IProjectObject2E", 24),
    ("IProjectObject2::setEnd", "N9Steinberg15IProjectObject2E", 25),
    ("IProjectObject2::children", "N9Steinberg15IProjectObject2E", 28),
    ("IProjectObject2::setSelected", "N9Steinberg15IProjectObject2E", 13),
    ("IProjectObject2::priority", "N9Steinberg15IProjectObject2E", 16),
    ("IProjectObject2::setPriority", "N9Steinberg15IProjectObject2E", 17),
    ("IProjectObject2::vertical", "N9Steinberg15IProjectObject2E", 18),
    ("IProjectObject2::color", "N9Steinberg15IProjectObject2E", 30),
    ("IProjectObject2::setColor", "N9Steinberg15IProjectObject2E", 31),
    ("IProjectObject2::isSelected", "N9Steinberg15IProjectObject2E", 12),
    ("IProjectObject2::isMuted", "N9Steinberg15IProjectObject2E", 14),
    ("IProjectObject2::setMuted", "N9Steinberg15IProjectObject2E", 15),
    ("IProjectObject2::offset", "N9Steinberg15IProjectObject2E", 26),
    ("IProjectObject2::setOffset", "N9Steinberg15IProjectObject2E", 27),
    ("IAudioEvent2::volume", "N9Steinberg12IAudioEvent2E", 7),
    ("IAudioEvent2::setVolume", "N9Steinberg12IAudioEvent2E", 8),
    ("IAudioEvent2::fadeIn", "N9Steinberg12IAudioEvent2E", 9),
    ("IAudioEvent2::setFadeIn", "N9Steinberg12IAudioEvent2E", 10),
    ("IAudioEvent2::fadeOut", "N9Steinberg12IAudioEvent2E", 11),
    ("IAudioEvent2::setFadeOut", "N9Steinberg12IAudioEvent2E", 12),
    ("MAudioEvent::clone", "N9Steinberg11MAudioEventE", 26),
    ("MMidiPartEvent::clone", "N9Steinberg14MMidiPartEventE", 26),
    ("IProjectIterator::next", "N9Steinberg16IProjectIteratorE", 3),
    ("IProjectIterator::first", "N9Steinberg16IProjectIteratorE", 5),
    ("IProjectEdit::commit", "N9Steinberg12IProjectEditE", 4),
    ("IProjectEdit::insert", "N9Steinberg12IProjectEditE", 5),
    ("IProjectEdit::remove", "N9Steinberg12IProjectEditE", 6),
    ("IProjectEdit::insertTime", "N9Steinberg12IProjectEditE", 11),
    ("IProjectEdit::deleteTime", "N9Steinberg12IProjectEditE", 12),
    ("IMidiEvent::channel", "N9Steinberg10IMidiEventE", 4),
    ("IMidiEvent::setChannel", "N9Steinberg10IMidiEventE", 5),
    ("IMidiEvent::pitch", "N9Steinberg10IMidiEventE", 6),
    ("IMidiEvent::setPitch", "N9Steinberg10IMidiEventE", 7),
    ("IMidiEvent::velocity", "N9Steinberg10IMidiEventE", 8),
    ("IMidiEvent::setVelocity", "N9Steinberg10IMidiEventE", 9),
    ("IMidiPart::initContent", "N9Steinberg9IMidiPartE", 7),
    ("ITrack::automation", "N9Steinberg6ITrackE", 6),
    ("ITrack::channel", "N9Steinberg6ITrackE", 7),
    ("IAutomation::trackFor", "N9Steinberg11IAutomationE", 4),
    ("IAutomation::setRead", "N9Steinberg11IAutomationE", 9),
    ("IAutomation::isRead", "N9Steinberg11IAutomationE", 10),
    # chord track events (issue #67): structure = bit k for the interval k+1 above the key note, key and bass pitch
    ("IChordEvent::structure", "N9Steinberg11IChordEventE", 3),
    ("IChordEvent::keyNote", "N9Steinberg11IChordEventE", 4),
    ("IChordEvent::bassNote", "N9Steinberg11IChordEventE", 5),
    ("IChordEvent::setStructure", "N9Steinberg11IChordEventE", 9),
    ("IChordEvent::setKeyNote", "N9Steinberg11IChordEventE", 10),
    ("IChordEvent::setBassNote", "N9Steinberg11IChordEventE", 11),
    # (const char* device path below the channel device, ParamID tag, int create) -> IAutomationTrack of the lane
    ("IAutomationEx::laneFor", "N9Steinberg13IAutomationExE", 3),
    ("ICurvePoint::getValue", "N9Steinberg11ICurvePointE", 7),
    ("ICurvePoint::setValue", "N9Steinberg11ICurvePointE", 8),
    ("IController::lookup", "N9Steinberg11IControllerE", 4),
    ("ITransportDevice3::isRunning", "N9Steinberg17ITransportDevice3E", 5),
    ("IValue2::getString", "N9Steinberg7IValue2E", 3),
    ("IValue2::getInt", "N9Steinberg7IValue2E", 5),
    ("IValue2::setInt", "N9Steinberg7IValue2E", 6),
    # (index) -> element or null: arranger chains (issue #69) are CmLinkedLists of MPlayOrderList / MPlayRangeListItem.
    # The count slot is a two-instruction getter shared by its neighbours, so lists are walked with at() instead.
    ("CmLinkedList::at", "N9Steinberg12CmLinkedListE", 34),
    ("IValue2::fromString", "N9Steinberg7IValue2E", 18),
    ("IOptionMenu::menu", "N9Steinberg11IOptionMenuE", 5),
    ("IMenu::itemAt", "N9Steinberg5IMenuE", 9),
    ("IMenuItem::title", "N9Steinberg9IMenuItemE", 4),
    ("IActionManager2::dispatch", "N9Steinberg15IActionManager2E", 7),
    ("IActionManager2::isDisabled", "N9Steinberg15IActionManager2E", 8),
    # Saving (docs/research/save-project.md): the application's active document and its save, as File > Save calls them.
    # saveDocument (app, document, FNPath* target or null): null writes to the document's own path
    ("GApplication::activeDocument", "N9Steinberg12GApplicationE", 57),
    ("GApplication::saveDocument", "N9Steinberg12GApplicationE", 58),
    ("PArrangement::setPath", "N9Steinberg12PArrangementE", 28),  # (document, FNPath*): keeps its own reference
    ("UDesktop::isModal", "N9Steinberg8UDesktopE", 120),  # a dialog is open (a counter > 0): File > Save is off then
    ("IAudioExport::configure", "N9Steinberg12IAudioExportE", 3),
    ("IAudioExport::render", "N9Steinberg12IAudioExportE", 4),
    ("IPath::setType", "N9Steinberg5IPathE", 12),
    # The same read-only path as EditorAccessor (docs/research/range-selection.md).
    ("UWindow::nextDocument", "N9Steinberg7UWindowE", 151),
    ("PArrangeController::viewer", "N9Steinberg18PArrangeControllerE", 49),
    ("MTimeView::selection", "N9Steinberg9MTimeViewE", 124),
    ("PRangeSelection::isEmpty", "N9Steinberg15PRangeSelectionE", 28),
]

FUNCTIONS = [
    ("UDesktop::firstDocument", 0x102d53fd4),
    ("EditorAccessor::rangeSeconds", 0x101742730),
    # id, static address in the analysed build
    ("MMacroCommand::MMacroCommand", 0x1008686b0),
    # () -> new MPlayRangeEvent (an arranger event; IProjectObject2 at +0x28): the class's own factory. It is not a
    # host class, but IProjectEdit::insert takes any MEvent (issue #69)
    ("MPlayRangeEvent::create", 0x1016aced8),
    # Arranger chains (issue #69). Each is what the arranger editor calls; each registers one undo step of its own
    # ("Create Chain", "Remove Chain", "Rename Chain", "Add Chain Step", "Chain Step Repeat Change",
    # "Arranger - Remove Entry"). The track argument is the MPlayRangeTrackEvent (most derived object).
    ("PlayOrder::newChain", 0x1016b3798),          # (track): a new empty chain, made the active one
    ("PlayOrder::duplicateChain", 0x1016b3998),    # (track): a copy of the active chain, made the active one
    ("PlayOrder::removeActiveChain", 0x1016b3c04),  # (track)
    ("PlayOrder::renameActiveChain", 0x1016b3d54),  # (track, const char16* name)
    ("PlayOrder::appendSection", 0x1016b3ddc),     # (track, MPlayRangeEvent*): to the active chain; the same section
                                                   # right after itself adds a repeat instead
    ("PlayOrder::setRepeats", 0x1016b4028),        # (track, chain, item, int repeats, double fraction)
    ("PlayOrder::removeEntry", 0x1016b56f8),       # (track, chain, item)
    ("MPlayOrderChangeActiveListCommand::MPlayOrderChangeActiveListCommand", 0x1016b6fb4),  # (this, track, chain)
    # IArranger slot 3 (arranger mode on): its first call gets the arranger track's controller
    ("ArrangerImpl::activate", 0x1016aaa0c),
    ("FolderGroup::Services::createTrack", 0x100a5fa40),
    ("CommandManager::registerExecuted", 0x100866d70),
    # (MEvent* lane or track, MTrackList* list) -> new MMacroCommand that removes it from the list: what
    # PProjectEdit::remove builds for a track event, with the context's track list. An automation lane's list is
    # its track's MAutomationNode (an MTrackList), which no edit context hands out.
    ("MTrackList::removeCommand", 0x100912a88),
    # (MEvent* track, MTrackList* list, int index or -1 for the end, 0, 0) -> new MMacroCommand that inserts it there:
    # what PProjectEdit::insert builds for a track event, with -1
    ("MTrackList::insertCommand", 0x100912514),
    ("projectOf(MTrackEvent)", 0x1008a7f14),
    ("ResourceString::get", 0x103212ebc),
    # MixConsole: a plug-in dropped on empty space becomes an FX channel. Builds the GAction "AddTrack" /
    # "FX Channel", sets "CreatedByDropOperation" (no Add Track dialog) and interprets it.
    ("AddTrack FX Channel drop", 0x1003a1cf8),
    # IAudioEvent2::setVolume (body after the -0x40 adjustor): new volume command (MAudioEvent, edit target of
    # the MContext), appended to the IProjectEdit's CmObject. The same recipe sets the pitch.
    ("MAudioEvent::setVolume", 0x1001202bc),
    # PAudioPitchCommand(this, double factor, MAudioEvent*, edit target): the info line's Transpose / Fine-Tune
    ("PAudioPitchCommand::PAudioPitchCommand", 0x1001469d0),
    # MAudioEvent's pitch factor ("PitF" attribute, 1.0 = untransposed) -> double
    ("MAudioEvent::pitchFactor", 0x10011e11c),
    # PAudioStretchCommand(this, double factor, MAudioEvent*, edit target): realtime time stretch ("StrF")
    ("PAudioStretchCommand::PAudioStretchCommand", 0x100146b90),
    # MAudioEvent's stretch factor ("StrF" attribute, 1.0 = original speed) -> double
    ("MAudioEvent::stretchFactor", 0x100120f58),
    # Presets (MediaBay): FNPath(this, UTF-16 path or vstsound:// URL, flag), VstPresetMedium(this, FNPath*),
    # its kind from the preset's PlugInCategory (0 instrument, 1 effect, 2 modulator, 3 other), and the
    # inspector's "drop an instrument preset on a track" (builds a track list and hands it to the media applier)
    ("FNPath::FNPath", 0x1032b38c0),
    ("PathToVstPresetMedium::convert", 0x101e8a48c),  # FNPath -> new VstPresetMedium (path ends in .vstpreset)
    ("VstPresetMedium::kind", 0x101e8b1f8),
    ("VstPresetDropTarget::applyInstrument", 0x101750cbc),
    # the drop of an effect preset onto a track: ({track, slot, medium}) -> first free insert slot of its channel
    ("VstPresetDropTarget::applyEffect", 0x1017401c8),
    # Follow Chord Track (issue #67). The track's controller, created when missing (+1 reference): the chord pads'
    # "assign voices" loop calls it for every track before it looks up "chordtracksettings"
    ("MEvent::controllerCreate", 0x1008aa3b0),
    # PChordTrackAtrributesController::setFollow (this, int16 mode 0..6, int16 voice, int how): the Inspector's
    # Follow Chord Track setting for one track; how 0 follows at once (no dialog), as the chord pads call it
    ("PChordTrackAtrributesController::setFollow", 0x1005b378c),
    # the project's undo manager (GUndoManager), a getter: ldr x8, [x0, #0x178]; ldr x0, [x8, #0xd0]; ret
    ("MProject::undoManager", 0x1008c7fd4),
    # the project folder as an FNPath (owned by the project): ldr x8, [x0, #0x178]; ldr x0, [x8, #0xd8]; ret
    ("MProject::folder", 0x1008c8008),
    # Expression maps and articulations (issue #68)
    # CmObject attribute lookup (attributes, fourcc, 0) -> the stored object or null ('MIpl' pool, 'ScAr' articulations)
    ("CmAttributes::find", 0x1000efb74),
    # MMidiTrack::setExpressionMap (track, ExpressionMap* or null): the Inspector's map choice, no undo step
    ("MMidiTrack::setExpressionMap", 0x100fe9854),
    # ExpressionMapPool::get (MRoot): the project's pool of expression maps, made when there is none
    ("ExpressionMapPool::get", 0x100a04c08),
    # ExpressionMapPool::createFromTrack (pool, MMidiTrack, const std::string& name): a map with the articulations the
    # track's instrument offers, added to the pool (which holds its reference); null when it offers none
    ("ExpressionMapPool::createFromTrack", 0x100a04e80),
    # ExpressionMapPool::remove (pool, map): takes the map out of the pool and drops the pool's reference
    ("ExpressionMapPool::remove", 0x100a04e04),
    # the map's articulation at an index ((CmArray at map+0x30, index) -> USlotVisuals* or null, no reference)
    ("ExpressionMap::articulationAt", 0x1009c9c84),
    # (USlotVisuals*) -> new score attribute for it (ScCoordAttrib for a symbol, ScTextAttrib for a text), +1
    ("USlotVisuals::makeAttribute", 0x1009c30a0),
    # (USlotVisuals*, attribute, bool on a note, bool any) -> whether the stored attribute is this articulation
    # (what playback asks for every 'ScAr' entry of an event)
    ("USlotVisuals::matches", 0x1009f8f78),
    # (PExpressionMapDevice*, index) -> new MScoreEvent carrying that articulation (a direction), +1, or null
    ("PExpressionMapDevice::directionEvent", 0x100a1749c),
    # MAddData (this, event, part, attribute) / MRemoveData (same): Scores commands that add / remove an
    # attribute in the event's 'ScAr' collection (what the Key Editor's info line builds)
    ("MAddData::MAddData", 0x101ac1cf0),
    ("MRemoveData::MRemoveData", 0x101ac2168),
    # Lyrics (docs/research/lyrics.md), what the Key Editor's lyric entry builds for a note without one:
    # MScoreEvent (this, type): type 0x3e is a lyric
    ("MScoreEvent::MScoreEvent", 0x101ab52d0),
    # ScLyricAttrib (this, const std::string& text, int position in the word, uint8 1, int 0, uint8 0), one reference
    ("ScLyricAttrib::ScLyricAttrib", 0x101ac571c),
    # (event, attribute, index or -1): puts the attribute into the event's 'ScAr' collection, which takes a reference
    ("MScoreEvent::addAttribute", 0x101ac1778),
    # Track Versions (issue #50, docs/research/track-versions.md), read only, the track (most derived MTrackEvent) as x0:
    # (track) -> number of versions (1 when it has none of its own, -1 when the track cannot have versions)
    ("TrackVersions::count", 0x10092b8b4),
    # (track, int* index) -> the active MTrackVariation (index set, -1 when none)
    ("TrackVersions::active", 0x10092b964),
    # (track, index) -> the MTrackVariation at index, or null
    ("TrackVersions::at", 0x10092b80c),
    # (cmd, track, index): the command that makes the track's version at index the active one (what
    # MSwitchToVariation adds for each track of the selection; 0x30 bytes, see TrackVersions::activateSize)
    ("TrackVersions::activateCommand", 0x10092dbb0),
    # MSwitchToVariation's apply (functor, track): only a parent for MMacroCommand::add below, never called
    ("MSwitchToVariation::apply", 0x101d58964),
    # Saving (docs/research/save-project.md). (PArrangement, bool since the last automatic copy) -> unsaved changes; reads only
    ("PArrangement::isModified", 0x101752e64),
    # the save itself, behind GApplication::saveDocument: only a parent for the version check below, never called here
    ("PSequencerApplication::writeProject", 0x101810ea8),
]

FUNCTION_VIAS = [
    # Functions found by following a bl in a function pattern (their own code is checked, not searched):
    # id, parent pattern, word of the bl in the parent, words of the callee that are fingerprinted
    ("GAction::GAction", "AddTrack FX Channel drop", 50, 16),       # (this, category, name)
    ("GAction::setInt", "AddTrack FX Channel drop", 61, 3),         # (this, attribute, int64): add x0, #attrs; b set
    ("GAction::interpret", "AddTrack FX Channel drop", 107, 16),    # (action, 1): dispatch "Interpret"
    ("ProjectEdit::addCommand", "MAudioEvent::setVolume", 84, 16),  # (edit CmObject, MCommand)
    ("VstPresetMedium::VstPresetMedium", "PathToVstPresetMedium::convert", 54, 16),  # (this, FNPath*)
    ("ObjectList::init", "VstPresetDropTarget::applyInstrument", 11, 16),     # (list, 0, -1)
    ("ObjectList::append", "VstPresetDropTarget::applyInstrument", 14, 12),   # (list, CmObject*)
    ("MediaApplier::instance", "VstPresetDropTarget::applyInstrument", 15, 8),
    ("MediaApplier::apply", "VstPresetDropTarget::applyInstrument", 19, 16),  # (applier, medium, list, 0)
    ("ObjectList::destroy", "VstPresetDropTarget::applyInstrument", 21, 16),
    ("MPlayOrderList::name", "PlayOrder::duplicateChain", 8, 3),  # (chain) -> const char16*: ldr x8, [x0, #0x28]!; ...
    ("MEvent::controller", "ArrangerImpl::activate", 4, 5),       # (event) -> its FController (PPlayRangeTrackController)
    # MMacroCommand::add (macro, command): appends a command, not executed yet (registerExecuted runs the macro);
    # the bl after TrackVersions::activateCommand in MSwitchToVariation's apply
    ("MMacroCommand::add", "MSwitchToVariation::apply", 137, 16),
    ("VSTChannel::ofTrack", "VstPresetDropTarget::applyEffect", 16, 16),        # (MTrack*) -> VSTChannel* or null
    ("InsertSlots::firstFree", "VstPresetDropTarget::applyEffect", 21, 16),     # (inserts) -> index or -1
    ("InsertSlots::loadPreset", "VstPresetDropTarget::applyEffect", 29, 16),    # (inserts, index, medium) -> bool
    # what the save compares before it asks "created with a different version": the file's program and version
    ("PAppVersion::programName", "PSequencerApplication::writeProject", 110, 1),     # (app) -> FString*: b
    ("PAppVersion::programVersion", "PSequencerApplication::writeProject", 113, 3),  # (app) -> FString*
    ("PAppVersion::isSame", "PSequencerApplication::writeProject", 117, 16),         # (file's PAppVersion, name, version)
]

DATA_REFS = [
    # id, address of the adrp that loads it, number of words before it in the pattern
    ("AddTrack undo name", 0x10171d7e0, 12),
    # the ResourceString "Switch to Version" the TrackVersions command handler passes as the undo name (issue #50)
    ("Switch to Version undo name", 0x101c7e900, 12),
    # the application object (GApplication*), from the "save changes?" question when a project closes
    ("GApplication::instance", 0x10178b94c, 12),
    # flags of the running save; the automatic backup sets bit 1 around saveDocument (app, document, copy's path)
    ("SaveMode::flags", 0x101810d18, 12),
    # the window desktop (UDesktop*), from PArrangement::setPath, which updates the document's window title
    ("UDesktop::instance", 0x101756028, 12),
    # the function that makes a TMetronomeController (what Metronome Setup works with), where Cubase registers it as the
    # IController "Metronome"
    ("TMetronomeController::create", 0x101da8834, 12),
]

FIELDS = [
    # activeDocument walks document windows. Follow its two small getters through the calls.
    ("ActiveDocument::nextWindowOffset", 0x1018106d0, 12, 62, 0x4b8),
    ("UWindow::controller", ("ActiveDocument::nextWindowOffset", 18), 0, 2, 0x48),
    ("GEditController::editor", ("ActiveDocument::nextWindowOffset", 59), 0, 2, 0x248),
    ("PArrangeController::document", 0x10178b770, 10, 21, 0x188),
    # Field offsets read from the instruction that uses them (kind 2): id, start of the code window,
    # word index of the instruction (its offset is masked and decoded at run time), window length, value here.
    # VstParamValue's constructor (loads VstParamValue's vtable): str x21, [x0, #0x80] stores the plug-in
    ("VstParamValue::plugin", 0x101f1b4c4, 26, 28, 0x80),
    # ... stp w23, w8, [x19, #0xbc]: the VST3 parameter index (getParameterInfo index)
    ("VstParamValue::index", 0x101f1b4c4, 36, 38, 0xbc),
    # the plug-in's parameter loop: bzero(info, sizeof (Vst::ParameterInfo)); ldr x0, [x20, #0x5b0]; ...; bl getInfo
    ("PlugIn::parameterHost", 0x101ec6384, 4, 8, 0x5b0),
    # the function that loop calls (bl at word 7): ldr x0, [x0, #0x28]; ... ldr x8, [x8, #0x48]
    # (IEditController::getParameterInfo). Its shape is not unique on its own: it is found through the call.
    ("ParameterHost::editController", ("PlugIn::parameterHost", 7), 0, 11, 0x28),
    # sizeof (GAction): mov w0, #0xc0; bl operator new, before the constructor call in the drop handler
    ("GAction::size", 0x1003a1d70, 13, 21, 0xc0),
    # MContext's edit target (virtual, byte offset in the vtable): ldr x8, [x8, #0xd8] in setVolume's command path
    ("MContext::editTarget", 0x1001203bc, 10, 20, 0xd8),
    # sizeof (PAudioPitchCommand): mov w0, #0x38; bl operator new; ...; bl PAudioPitchCommand (every caller agrees)
    ("PAudioPitchCommand::size", 0x10004b860, 0, 7, 0x38),
    # Arranger chains (issue #69), offsets in the MPlayRangeTrackEvent (most derived object):
    # PlayOrder::newChain: add x20, x19, #0x168 (the CmLinkedList of chains)
    ("MPlayRangeTrackEvent::chains", 0x1016b3798, 16, 20, 0x168),
    # PlayOrder::appendSection: ldr x19, [x0, #0x190] (the active MPlayOrderList)
    ("MPlayRangeTrackEvent::activeChain", 0x1016b3ddc, 6, 16, 0x190),
    # MPlayRangeListItem(event, repeats): str x1, [x0, #0x10]; str wzr, [x0, #0x18]; str xzr, [x0, #0x20]
    ("MPlayRangeListItem::event", 0x1016addbc, 9, 13, 0x10),
    ("MPlayRangeListItem::repeats", 0x1016addbc, 10, 13, 0x18),   # int: whole repeats
    ("MPlayRangeListItem::fraction", 0x1016addbc, 11, 13, 0x20),  # double: a part of one more pass
    # sizeof (MPlayOrderChangeActiveListCommand): mov w0, #0x30; bl new; ...; the class's vtable (Flatten Arranger Track)
    ("MPlayOrderChangeActiveListCommand::size", 0x1016b6a2c, 0, 7, 0x30),
    # sizeof (PAudioStretchCommand), from "Sizing applies time stretch": mov w0, #0x38; bl new; ...; bl ctor
    ("PAudioStretchCommand::size", 0x1000f168c, 0, 12, 0x38),
    # sizeof the activate-version command: mov w0, #0x30; bl new; ...; bl TrackVersions::activateCommand (MSwitchToVariation)
    ("TrackVersions::activateSize", 0x101d58b68, 0, 7, 0x30),
    # sizeof (FNPath) and sizeof (VstPresetMedium): mov w0, #size; bl new; ...; bl ctor
    ("FNPath::size", 0x1032b6ce4, 0, 6, 0xe0),
    ("VstPresetMedium::size", 0x101e8a554, 0, 5, 0x48),
    # the channel's insert slots: ldr x19, [x0, #0x1558] right after VSTChannel::ofTrack in the effect drop
    ("VSTChannel::inserts", 0x1017401c8, 18, 22, 0x1558),
    # sizeof (MMacroCommand): mov w0, #0x48; bl operator new; mov x19, x0; bl MMacroCommand::MMacroCommand.
    # Hundreds of places allocate it this way; all of them must agree on the size (consensus).
    ("MMacroCommand::size", 0x10006a134, 0, 4, 0x48),
    # Follow Chord Track (issue #67). The track controller's lookup ("chordtracksettings"): ldr x8, [x19, #0xe0]
    # gives its PChordTrackAtrributesController
    ("PTrackController::chordTrackSettings", 0x100ed157c, 12, 20, 0xe0),
    # setFollow: ldr x0, [x0, #0x28] (the track's IChordTrackFollower); strh w22, [x0, #0xe] (the single voice)
    ("PChordTrackAtrributesController::follower", 0x1005b378c, 5, 16, 0x28),
    ("PChordTrackParam::voice", 0x1005b378c, 18, 24, 0xe),
    # the apply step of a follow change: ldrh w8, [x0, #0x70]; orr #4 (following); strh w22, [x0, #0xc] (the mode)
    ("PChordTrackParam::flags", 0x1005b2a6c, 45, 60, 0x70),
    ("PChordTrackParam::mode", 0x1005b2a6c, 52, 60, 0xc),
    # the track's chord track parameters getter: ldr x20, [x0, #0x180] (null until Cubase made them)
    ("MTrackEvent::chordTrackParam", 0x100fe4b48, 3, 8, 0x180),
    # GUndoManager's undo of a node: ldr x22, [x21, #0x10] (the node before); ldr x8, [x19, #0x78] (current node)
    ("GActionNode::previous", 0x102beceb4, 7, 18, 0x10),
    ("GUndoManager::current", 0x102beceb4, 12, 18, 0x78),
    # Expression maps (issue #68). MTrackEvent's track getter: ldr x0, [x0, #0x50]; isA "MMidiTrack"
    ("MTrackEvent::track", 0x100fe4ad0, 4, 12, 0x50),
    # setExpressionMap: ldr x0, [x19, #0x10] (the MRoot), ldr x0, [x19, #0x4d8] (the PExpressionMapDevice),
    # ldr x1, [x0, #0x130] (its ExpressionMap)
    ("MTrack::root", 0x100fe9854, 19, 26, 0x10),
    ("MMidiTrack::expressionDevice", 0x100fe9854, 22, 26, 0x4d8),
    ("PExpressionMapDevice::map", 0x100fe9854, 24, 26, 0x130),
    # the pool getter: add x0, x0, #0x20 (the CmObject's attributes) before looking up 'MIpl'
    ("CmObject::attributes", 0x100a04c08, 5, 9, 0x20),
    # the pool's unique-name loop: ldr w8, [x0, #0x28] (count); ldr x8, [x19, #0x30] (maps); add x0, x8, #0x10 (name)
    ("ExpressionMapPool::count", 0x100a05010, 1, 10, 0x28),
    ("ExpressionMapPool::maps", 0x100a05010, 5, 10, 0x30),
    ("ExpressionMap::name", 0x100a05010, 7, 10, 0x10),
    # directionEvent: add x0, x8, #0x30 (the map's articulations, a CmArray); ldrh w8, [x20, #0xc] (display type,
    # 1 text); add x1, x20, #0x20 (the text)
    ("ExpressionMap::articulations", 0x100a1749c, 7, 10, 0x30),
    ("USlotVisuals::display", 0x100a1749c, 11, 14, 0xc),
    ("USlotVisuals::text", 0x100a1749c, 22, 24, 0x20),
    # matches: ldrh w8, [x0, #0xe] (0 attribute, 1 direction) compared with "on a note"
    ("USlotVisuals::kind", 0x1009f8f78, 5, 8, 0xe),
    # the serializer: add x2, x20, #0x60 ("description"); ldrsh x2, [x20, #0x88] (the group)
    ("USlotVisuals::description", 0x100a5dc00, 7, 12, 0x60),
    ("USlotVisuals::group", 0x100a5dc00, 11, 12, 0x88),
    # CmArray at index: ldr w8, [x0, #0x18] (count); ldr x8, [x0, #0x20] (items)
    ("CmArray::count", 0x1009c9c84, 4, 10, 0x18),
    ("CmArray::items", 0x1009c9c84, 7, 10, 0x20),
    # sizeof (MAddData), sizeof (MRemoveData): mov w0, #0x38; bl new; ...; bl ctor
    ("MAddData::size", 0x100a17410, 0, 7, 0x38),
    ("MRemoveData::size", 0x1009c3b58, 0, 7, 0x38),
    # Lyrics, in the lyric entry: sizeof (MScoreEvent): mov w0, #0xb0; bl new; mov x22, x0; mov w1, #0x3e; bl ctor
    ("MScoreEvent::size", 0x100b81844, 0, 13, 0xb0),
    # sizeof (ScLyricAttrib): mov w0, #0x98; bl new; ... the word position (0-3) in w2; bl ctor
    ("ScLyricAttrib::size", 0x100b8187c, 0, 12, 0x98),
    # add x0, x21, #0x80 (std::string), assigned the project's lyric language
    ("ScLyricAttrib::language", 0x100b818a8, 6, 9, 0x80),
    # the constructor: add x0, x19, #0x20 (std::string), assigned the text
    ("ScLyricAttrib::text", 0x101ac57a0, 2, 13, 0x20),
    # the constructor: stp xzr, xzr, [x25, #0x38]! (the fields after the text); stp w24, w23, [x25, #0x18]: the word
    # position there (0 a word, 1 its start, 2 its middle, 3 its end)
    ("ScLyricAttrib::tail", 0x101ac5774, 3, 14, 0x38),
    ("ScLyricAttrib::tailPosition", 0x101ac5774, 5, 14, 0x18),
    # Saving (docs/research/save-project.md). isModified: ldr x0, [x19, #0x108] (the document's MProject)
    ("PArrangement::project", 0x101752e74, 12, 20, 0x108),
    # GDocument::setPath: ldr x0, [x0, #0x30] (the document's FNPath), released and replaced by the new one
    ("GDocument::path", 0x102c3ac5c, 4, 16, 0x30),
    # writeProject: ldr x19, [x21, #0x100] (PAppVersion of the program that wrote the opened file; null: this one)
    ("PArrangement::fileVersion", 0x101811040, 0, 18, 0x100),
    # FNPath's writer: ldr x8, [x0, #0x20] (the file name's UTF-16 text); ldr x8, [x20, #0xc8] (the folder's)
    ("FNPath::name", 0x1032b6448, 5, 30, 0x20),
    ("FNPath::folder", 0x1032b6448, 16, 30, 0xc8),
]

# Field patterns whose bl at a word must call code matching a function pattern (id, word, callee id),
# and that may occur many times as long as every occurrence decodes the same offset.
FIELD_CALLS = [
    ("MMacroCommand::size", 3, "MMacroCommand::MMacroCommand"),
    ("PAudioPitchCommand::size", 6, "PAudioPitchCommand::PAudioPitchCommand"),
    ("PAudioStretchCommand::size", 11, "PAudioStretchCommand::PAudioStretchCommand"),
    ("FNPath::size", 5, "FNPath::FNPath"),
    ("VstPresetMedium::size", 4, "VstPresetMedium::VstPresetMedium"),
    ("MAddData::size", 6, "MAddData::MAddData"),
    ("MRemoveData::size", 6, "MRemoveData::MRemoveData"),
    ("MScoreEvent::size", 4, "MScoreEvent::MScoreEvent"),
]
CONSENSUS = {"MMacroCommand::size", "PAudioPitchCommand::size", "PAudioStretchCommand::size"}


def bl_target(img, a):
    w = img.words(a, 1)[0]
    if (w & 0xfc000000) != 0x94000000:
        sys.exit(f"no bl at 0x{a:x}")
    imm = w & 0x3ffffff
    imm -= (1 << 26) if imm & (1 << 25) else 0
    return a + 4 * imm


def track_disabled(img):
    """Identify the single negated track predicate in TrackNotDisabledFilter."""
    vt = img.vtable("N9Steinberg22TrackNotDisabledFilterE")
    targets = set()
    for slot in range(img.slot_count(vt) if vt else 0):
        fn = img.slot(vt, slot)
        words = img.fingerprint(fn, 8)[0]
        # Forward the track argument, call the predicate and invert its boolean result.
        if len(words) == 7 and tuple(words[2:5]) == (0xaa0103e0, 0x94000000, 0x52000000):
            targets.add(bl_target(img, fn + 12))
    if len(targets) != 1:
        sys.exit("Missing or ambiguous disabled predicate")
    return targets.pop()


def imm_field(w):
    """(mask, value) of the offset immediate in a load/store/add instruction, or None."""
    if (w & 0x3b000000) == 0x39000000:  # ldr/str unsigned offset: imm12 << size
        return 0x3ffc00, ((w >> 10) & 0xfff) << (w >> 30)
    if (w & 0x7f800000) == 0x11000000:  # add (immediate), no shift
        return 0x3ffc00, (w >> 10) & 0xfff
    if (w & 0x7f800000) == 0x52800000:  # movz (32/64-bit): imm16 << (16 * hw)
        return 0x7fffe0, ((w >> 5) & 0xffff) << (16 * ((w >> 21) & 3))
    if (w & 0x3e000000) == 0x28000000 and not (w & 0x04000000):  # ldp/stp (integer) signed offset
        imm = (w >> 15) & 0x7f
        imm -= 0x80 if imm & 0x40 else 0
        return 0x3f8000, imm << (2 + (w >> 31))
    return None


def field_fp(img, start, at, length):
    f = list(fingerprint_words(img.words(start, length))[0])
    m = imm_field(img.words(start + 4 * at, 1)[0])
    if not m or len(f) != length:
        sys.exit(f"field pattern at 0x{start:x}: no offset instruction at word {at} or window cut by ret")
    f[at] &= ~m[0] & 0xffffffff
    return f


def calls_hold(img, a, calls, callee_fps):
    for word, callee in calls:
        w = img.words(a + 4 * word, 1)[0]
        if (w & 0xfc000000) != 0x94000000:
            return False
        imm = w & 0x3ffffff
        imm -= (1 << 26) if imm & (1 << 25) else 0
        t = a + 4 * word + 4 * imm
        fp = callee_fps[callee]
        if list(img.fingerprint(t, 64)[0])[:len(fp)] != list(fp):
            return False
    return True


def field_matches(img, fp, refs, at, want, calls=(), callee_fps=None):
    """Distinct places where the field pattern (constraints included) occurs, and the offsets decoded there."""
    addr, size, fo = img.text
    # anchor the byte search on a word that has no masked bits
    # (not the add/ldr after an adrp: its page offset is masked in the window although the word alone looks plain)
    j = next(k for k in range(len(fp)) if k != at and fingerprint_words([fp[k]])[1][0] == 0xffffffff
             and fingerprint_words([fp[k]])[0][0] == fp[k]
             and not (k > 0 and (fp[k - 1] & 0x9f000000) == 0x90000000))
    needle = struct.pack("<I", fp[j])
    found = {}
    i = img.d.find(needle, fo, fo + size)
    while i >= 0:
        if (i - fo) % 4 == 0:
            a = addr + (i - fo) - 4 * j
            ws = img.words(a, len(fp))
            f = list(fingerprint_words(ws)[0])
            m = imm_field(ws[at]) if len(ws) > at else None
            if m and len(f) == len(fp):
                f[at] &= ~m[0] & 0xffffffff
                if f == list(fp):
                    targets = dict(adrp_refs(img, a, len(fp)))
                    ok = True
                    for k, rk, val in refs:
                        t = targets.get(k)
                        got = (img.name_of_ti().get(img.ptr(t - 8)) if rk == 0 else img.cstr(t)) if t else None
                        ok = ok and got == val
                    if ok and calls_hold(img, a, calls, callee_fps):
                        found[repr(absolute_form(img, a, len(fp)))] = m[1]
        i = img.d.find(needle, i + 1, fo + size)
    return list(found.values())


def adrp_refs(img, fn, n):
    """[(word index of adrp, target)] for adrp+add pairs in the first n words (up to ret)."""
    ws = img.words(fn, n)
    out = []
    for i, w in enumerate(ws):
        if (w & 0x9f000000) == 0x90000000 and i + 1 < n:
            imm = (((w >> 5) & 0x7ffff) << 2) | ((w >> 29) & 3)
            if imm & (1 << 20):
                imm -= 1 << 21
            page = ((fn + 4 * i) & ~0xfff) + (imm << 12)
            a = ws[i + 1]
            if (a & 0x7f800000) == 0x11000000 and ((a >> 5) & 0x1f) == (w & 0x1f):
                out.append((i, page + ((a >> 10) & 0xfff)))
        if w == 0xd65f03c0:
            break
    return out


def pattern_refs(img, fn, n, address_points):
    """Constraints that tell identical code apart: what its adrp/add pairs load (a class's vtable, a string)."""
    cs = img.secs[("__TEXT", "__cstring")]
    refs = []
    for i, t in adrp_refs(img, fn, n):
        if t in address_points:
            refs.append((i, 0, address_points[t]))
        elif cs[0] <= t < cs[0] + cs[1]:
            refs.append((i, 1, img.cstr(t)))
    return refs


def cxx_str(v):
    out = ""
    for ch in v:
        c = ord(ch)
        if ch in '\\"':
            out += "\\" + ch
        elif 0x20 <= c < 0x7f:
            out += ch
        else:
            out += '\\x%02x""' % c  # "" ends the hex escape
    return '"' + out + '"'


def absolute_form(img, a, n):
    """Instructions with PC-relative operands as absolute targets (same as absoluteForm in abi_resolver.cpp)."""
    out = []
    for k, w in enumerate(img.words(a, n)):
        pc = a + 4 * k
        if (w & 0x7c000000) == 0x14000000:
            imm = w & 0x3ffffff
            imm -= (1 << 26) if imm & (1 << 25) else 0
            out.append(("b", pc + 4 * imm))
        elif (w & 0x9f000000) == 0x90000000:
            imm = (((w >> 5) & 0x7ffff) << 2) | ((w >> 29) & 3)
            imm -= (1 << 21) if imm & (1 << 20) else 0
            out.append(("adrp", (pc & ~0xfff) + (imm << 12), w & 0x1f))
        else:
            out.append(("w", w))
        if w == 0xd65f03c0:
            break
    return out


def matches_in_build(img, fp, refs, kind, before):
    """How often the pattern (with its constraints) occurs in this build: must be exactly once."""
    addr, size, fo = img.text
    first = fp[0]
    length = 64 if kind == 0 else before + 2
    forms = []
    if fingerprint_words([first])[1][0] == 0xffffffff:
        needle = struct.pack("<I", first)  # fast: the first instruction has no masked field
        offsets = []
        i = img.d.find(needle, fo, fo + size)
        while i >= 0:
            offsets.append(i)
            i = img.d.find(needle, i + 1, fo + size)
    else:  # slow: normalize every word
        offsets = [fo + 4 * k for k, (w,) in enumerate(struct.iter_unpack("<I", img.d[fo:fo + size]))
                   if fingerprint_words([w])[0][0] == first]
    for i in offsets:
        if (i - fo) % 4 == 0:
            a = addr + (i - fo)
            f = fingerprint_words(img.words(a, length))[0]
            if kind == 1:
                f = f[:len(fp)]
            if list(f) == list(fp):
                ok = True
                targets = dict(adrp_refs(img, a, 64))
                for at, rk, val in refs:
                    t = targets.get(at)
                    if rk == 0:
                        got = img.name_of_ti().get(img.ptr(t - 8)) if t else None
                    else:
                        got = img.cstr(t) if t else None
                    ok = ok and got == val
                if ok:
                    forms.append(absolute_form(img, a, length))
    # identical copies (e.g. complete/base-object constructors) count as one
    return len({repr(f) for f in forms})


def emit_fp(data, fp):
    data.append(len(fp))
    data.extend(fp)
    return 1


def main(path):
    img = Image(path)
    out = []
    data = []  # [len, w...] fingerprints, concatenated
    slots = []  # (base, slot, anchor, first, count)
    methods = []

    by_base = {}
    for mid, base, slot in METHODS:
        by_base.setdefault(base, []).append(slot)
        methods.append((mid, base, slot))

    for base, wanted in by_base.items():
        bti = img.typeinfo(base)
        if not bti:
            sys.exit(f"no typeinfo for {base}")
        # the base's vtable in every derived class: primary (offset 0) or secondary (interfaces)
        vts = []
        for ti in img.vtables():
            if img.derives(ti, bti):
                for o in img.offsets_of(ti, bti):
                    vt = img.vtable(ti, -o)
                    if vt:
                        vts.append(vt)
        # abstract classes (pure virtual slots end the count early) are never instantiated: skip them
        vts = [vt for vt in sorted(set(vts)) if img.slot_count(vt) > max(wanted)]
        if not vts:
            sys.exit(f"no vtables implementing {base}")
        counts = {vt: img.slot_count(vt) for vt in vts}
        fps_cache = {}

        def fp_at(vt, k):
            key = (vt, k)
            if key not in fps_cache:
                f = img.slot(vt, k) if k < counts[vt] else None
                fps_cache[key] = img.fingerprint(f)[0] if f else None
            return fps_cache[key]

        own = img.vtable(bti)
        nbase = img.slot_count(own) if own and img.slot_count(own) > max(wanted) else min(counts.values())
        lo = max(0, min(wanted) - ANCHOR_RANGE)
        hi = min(nbase, max(wanted) + ANCHOR_RANGE + 1)
        for k in range(lo, hi):
            fset = {fp_at(vt, k) for vt in vts if k < counts[vt]} - {None}
            if not fset:
                continue
            unique = min(len(f) for f in fset) >= MIN_ANCHOR_LEN
            if unique:
                for vt in vts:
                    for j in range(max(0, k - WINDOW), min(counts[vt], k + WINDOW + 1)):
                        if j != k and fp_at(vt, j) in fset:
                            unique = False
                            break
                    if not unique:
                        break
            if not unique and k not in wanted:
                continue
            first = len(data)
            for f in sorted(fset):
                emit_fp(data, f)
            slots.append((base, k, unique, first, len(fset)))

    address_points = {}
    for ti, d in img.vtables().items():
        if 0 in d:
            address_points[d[0]] = img.name_of_ti()[ti]
    prefs = []
    patterns = []
    for pid, addr in [*FUNCTIONS, ("MTrackEvent::isDisabled", track_disabled(img))]:
        for i, kind, val in pattern_refs(img, addr, 64, address_points):
            prefs.append((pid, i, kind, val))
        f = img.fingerprint(addr, 64)[0]
        first = len(data)
        emit_fp(data, f)
        patterns.append((pid, addr, 0, 0, first))
    function_vias = set()
    for pid, parent, word, length in FUNCTION_VIAS:
        target = bl_target(img, dict(FUNCTIONS)[parent] + 4 * word)
        for i, kind, val in pattern_refs(img, target, length, address_points):
            prefs.append((pid, i, kind, val))
        f = fingerprint_words(img.words(target, length))[0]
        first = len(data)
        emit_fp(data, f)
        patterns.append((pid, target, 0, 0, first))
        function_vias.add(pid)
    for pid, addr, before in DATA_REFS:
        start = addr - 4 * before
        f = fingerprint_words(img.words(start, before + 2))[0]
        first = len(data)
        emit_fp(data, f)
        patterns.append((pid, start, 1, before, first))

    vias = [(pid, parent, word) for pid, parent, word, _ in FUNCTION_VIAS]
    starts = {}
    for pid, start, at, length, want in FIELDS:
        if isinstance(start, tuple):  # found by following a call in another field pattern
            parent, word = start
            start = bl_target(img, starts[parent] + 4 * word)
            vias.append((pid, parent, word))
        starts[pid] = start
        for i, kind, val in pattern_refs(img, start, length, address_points):
            prefs.append((pid, i, kind, val))
        f = field_fp(img, start, at, length)
        refs = [(i, k, v) for p, i, k, v in prefs if p == pid]
        calls = [(w, c) for p, w, c in FIELD_CALLS if p == pid]
        fn_at = dict((x[0], x[1]) for x in FUNCTIONS)
        for vid, vparent, vword, _ in FUNCTION_VIAS:  # callees found through a call in another pattern
            fn_at[vid] = bl_target(img, fn_at[vparent] + 4 * vword)
        callee_fps = {c: img.fingerprint(fn_at[c], 64)[0] for _, c in calls}
        if vias and vias[-1][0] == pid:
            vals = [imm_field(img.words(start + 4 * at, 1)[0])[1]]  # identity comes from the caller
        else:
            vals = field_matches(img, f, refs, at, want, calls, callee_fps)
        print(f"field {pid}: {len(vals)} distinct match(es), offsets {sorted({hex(v) for v in vals})}", file=sys.stderr)
        if pid in CONSENSUS:
            vals = sorted(set(vals))
        if vals != [want]:
            sys.exit(f"field pattern '{pid}' must occur once with offset 0x{want:x}: add a constraint or widen it")
        first = len(data)
        emit_fp(data, f)
        patterns.append((pid, start, 2, at, first))

    for pid, addr, kind, before, first in patterns:
        if kind == 2 or pid in function_vias:  # identity comes from the caller
            continue
        fp = data[first + 1:first + 1 + data[first]]
        refs = [(i, k, v) for p, i, k, v in prefs if p == pid]
        n = matches_in_build(img, fp, refs, kind, before)
        print(f"pattern {pid}: {n} distinct match(es)", file=sys.stderr)
        if n != 1:
            sys.exit(f"pattern '{pid}' occurs {n} times in this build: add a constraint")

    uuid = subprocess.run(["dwarfdump", "--uuid", path], capture_output=True, text=True).stdout.split()
    uuid = uuid[1] if len(uuid) > 1 else "?"
    out.append("// Generated by tools/abi/macos/gen_abi_fingerprints.py from the Cubase executable with LC_UUID " + uuid + ".")
    out.append("// Do not edit. Used by abi_resolver.cpp to find Cubase internals by their code.")
    out.append("#pragma once")
    out.append(f"constexpr int kFpWindow = {WINDOW};")
    out.append(f'constexpr const char* kFpSourceBuild = "{uuid}";')
    out.append("static const uint32_t kFpData[] = {")
    for i in range(0, len(data), 8):
        out.append("    " + ", ".join(f"0x{w:08x}" for w in data[i:i + 8]) + ",")
    out.append("};")
    out.append("static const SlotFingerprints kSlotFps[] = {")
    for base, k, anchor, first, count in slots:
        out.append(f'    {{"{base}", {k}, {"true" if anchor else "false"}, {first}, {count}}},')
    out.append("};")
    out.append("static const MethodDef kMethodDefs[] = {")
    for mid, base, slot in methods:
        out.append(f'    {{"{mid}", "{base}", {slot}}},')
    out.append("};")
    out.append("static const CodePattern kPatterns[] = {")
    for pid, addr, kind, before, first in patterns:
        out.append(f'    {{"{pid}", 0x{addr:x}, {kind}, {before}, {first}}},')
    out.append("};")
    out.append("static const PatternVia kPatternVias[] = {")
    for pid, parent, word in vias:
        out.append(f'    {{"{pid}", "{parent}", {word}}},')
    if not vias:
        out.append('    {"", "", 0},')
    out.append("};")
    out.append("static const PatternCall kPatternCalls[] = {")
    for pid, word, callee in FIELD_CALLS:
        out.append(f'    {{"{pid}", {word}, "{callee}", {"true" if pid in CONSENSUS else "false"}}},')
    out.append("};")
    out.append("static const PatternRef kPatternRefs[] = {")
    for pid, i, kind, val in prefs:
        out.append(f'    {{"{pid}", {i}, {kind}, {cxx_str(val)}}},')
    out.append("};")
    print("\n".join(out))
    a = sum(1 for s in slots if s[2])
    print(f"/* {len(slots)} slot entries ({a} anchors), {len(patterns)} patterns, {len(data)} words */")


if __name__ == "__main__":
    main(sys.argv[1] if len(sys.argv) > 1 else "cubase_arm64")
