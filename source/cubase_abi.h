// Every Cubase internal that MCP for Cubase depends on: vtable slots, field offsets (functions and data are
// looked up by id in abi_fingerprints.inc).
// Worked out for Cubase Pro 16.0.5.174, macOS arm64 (docs/internals.md). Nothing else in the code may hard-code
// such a number. Each group names its stability tier (docs/robustness.md, section 1); compat.cpp lists which
// features depend on which group and gates them on builds that are not verified.
#pragma once

#include <cstddef>
#include <cstdint>

#include "abi_resolver.h"

namespace CubaseAbi {

//------------------------------------------------------------------------
// Slots of Steinberg COM-style interfaces with an IID. Like every Abi::Method they are confirmed by their
// code in the running Cubase (adjustor thunks followed) before they are called; the numbers are the
// analysed build's and only a starting point.
//------------------------------------------------------------------------
namespace Slot {
// SKIAudioExport and FNPath. See docs/research/audio-export.md.
constexpr Abi::Method ConfigureExport {"IAudioExport::configure", 3};
constexpr Abi::Method RenderExport {"IAudioExport::render", 4};
constexpr Abi::Method SetPathType {"IPath::setType", 12};
constexpr int32_t kFloat32 = 5; // sample format ID, not the menu index (4 = int32, 2 = int16)
struct WaveType
{
	uint32_t flags = 0;
	char extension[8] = "wav";
	char description[64] = "Wave File";
};
static_assert (sizeof (WaveType) == 76 && offsetof (WaveType, description) == 12);
// IProjectInformation
constexpr Abi::Method ProjectCount {"IProjectInformation::projectCount", 3};
constexpr Abi::Method ProjectAt {"IProjectInformation::projectAt", 4}; // (int index)
constexpr Abi::Method ActiveProject {"IProjectInformation::activeProject", 5};
// IProject4
constexpr Abi::Method ProjectRate {"IProject4::sampleRate", 7};
constexpr Abi::Method EditContext {"IProject4::editContext", 16};
constexpr Abi::Method CreateTrack {"IProject4::createTrack", 17};
// IProjectObject2
constexpr Abi::Method Name {"IProjectObject2::name", 10};
constexpr Abi::Method SetName {"IProjectObject2::setName", 11};
constexpr Abi::Method Start {"IProjectObject2::start", 20};
constexpr Abi::Method SetStart {"IProjectObject2::setStart", 21};
constexpr Abi::Method Length {"IProjectObject2::length", 22};
constexpr Abi::Method End {"IProjectObject2::end", 24};
constexpr Abi::Method SetEnd {"IProjectObject2::setEnd", 25};
constexpr Abi::Method Children {"IProjectObject2::children", 28};
constexpr Abi::Method SetSelected {"IProjectObject2::setSelected", 13};
constexpr Abi::Method Priority {"IProjectObject2::priority", 16};
constexpr Abi::Method SetPriority {"IProjectObject2::setPriority", 17};
constexpr Abi::Method Vertical {"IProjectObject2::vertical", 18};
constexpr Abi::Method Color {"IProjectObject2::color", 30};
constexpr Abi::Method SetColor {"IProjectObject2::setColor", 31};
constexpr Abi::Method IsSelected {"IProjectObject2::isSelected", 12}; // () -> bool (flag bit 0 of the event)
constexpr Abi::Method IsMuted {"IProjectObject2::isMuted", 14};     // () -> bool
constexpr Abi::Method SetMuted {"IProjectObject2::setMuted", 15};   // (ctx, bool, edit): MMuteCommand when edit is given
constexpr Abi::Method Offset {"IProjectObject2::offset", 26};       // (ctx) -> seconds into the clip (audio events)
constexpr Abi::Method SetOffset {"IProjectObject2::setOffset", 27}; // (ctx, seconds, edit); audible only through an edit
// IProjectIterator
constexpr Abi::Method Next {"IProjectIterator::next", 3};
constexpr Abi::Method First {"IProjectIterator::first", 5};
// IProjectEdit
constexpr Abi::Method Commit {"IProjectEdit::commit", 4};
constexpr Abi::Method Insert {"IProjectEdit::insert", 5};
constexpr Abi::Method Remove {"IProjectEdit::remove", 6};
constexpr Abi::Method InsertTime {"IProjectEdit::insertTime", 11};
constexpr Abi::Method DeleteTime {"IProjectEdit::deleteTime", 12};
// IMidiEvent
constexpr Abi::Method Channel {"IMidiEvent::channel", 4};
constexpr Abi::Method SetChannel {"IMidiEvent::setChannel", 5};
constexpr Abi::Method Pitch {"IMidiEvent::pitch", 6};
constexpr Abi::Method SetPitch {"IMidiEvent::setPitch", 7};
constexpr Abi::Method Velocity {"IMidiEvent::velocity", 8};
constexpr Abi::Method SetVelocity {"IMidiEvent::setVelocity", 9};
// IMidiPart
constexpr Abi::Method InitContent {"IMidiPart::initContent", 7};
} // namespace Slot

/** event content nodes and their time format (musical: positions in PPQ through the tempo map; linear: seconds) */
namespace NodeSlot {
constexpr Abi::Method PartNode {"MMidiPartEvent::node", 75};       // () -> MMidiPart (the part's content, +0x58)
constexpr Abi::Method TrackNode {"MTrackEvent::node", 75};         // () -> MListNode (the track's events)
// (int mode) -> new MMidiPartEvent, not inserted. 0: its own copy of the content, name, colour and part parameters;
// 1: empty content; 2: shares the content (Cubase's shared copies)
constexpr Abi::Method ClonePart {"MMidiPartEvent::clone", 26};
// (int mode 0) -> new track with its events, automation, channel settings, plug-ins and sound, not inserted
constexpr Abi::Method CloneTrack {"MTrackEvent::clone", 26};
constexpr Abi::Method TimeFormat {"MDataNode::timeFormat", 33};    // () -> const format* (node +0x38)
constexpr Abi::Method SetTimeFormat {"MDataNode::setTimeFormat", 35}; // (const format*): copied, references kept
} // namespace NodeSlot

/** tempo and signature tracks (IProject4 slots 13/14 return the ITempoTrack / ISignatureTrack at +352) */
namespace MusicSlot {
constexpr Abi::Method TempoTrack {"IProject4::tempoTrack", 13};
constexpr Abi::Method SignatureTrack {"IProject4::signatureTrack", 14};
constexpr Abi::Method SetFixedTempo {"ITempoTrack::setFixedTempo", 7}; // (float bpm): direct, no undo
constexpr Abi::Method FixedTempo {"ITempoTrack::fixedTempo", 8};       // () -> float
constexpr Abi::Method IsFixed {"ITempoTrack::isFixed", 10};            // () -> bool: tempo track switched off
constexpr Abi::Method Bpm {"ITempoObject::bpm", 3};                    // () -> float
constexpr Abi::Method SetBpm {"ITempoObject::setBpm", 4};              // (ctx, float, edit)
constexpr Abi::Method Type {"ITempoObject::type", 5};                  // () -> 0 jump, 1 ramp (from the event before)
constexpr Abi::Method SetType {"ITempoObject::setType", 6};            // (ctx, int, edit)
constexpr Abi::Method Numerator {"ISignatureObject::numerator", 3};    // () -> int16
constexpr Abi::Method Denominator {"ISignatureObject::denominator", 4};
constexpr Abi::Method SetSignature {"ISignatureObject::set", 5};       // (ctx, int num, int den, edit)
} // namespace MusicSlot

/** IAudioEvent2 of MAudioEvent (+64) and the event's own copy */
namespace AudioSlot {
constexpr Abi::Method Volume {"IAudioEvent2::volume", 7};          // () -> float, linear gain
constexpr Abi::Method SetVolume {"IAudioEvent2::setVolume", 8};    // (ctx, float, edit)
constexpr Abi::Method FadeIn {"IAudioEvent2::fadeIn", 9};          // (ctx) -> seconds
constexpr Abi::Method SetFadeIn {"IAudioEvent2::setFadeIn", 10};   // (ctx, seconds, edit)
constexpr Abi::Method FadeOut {"IAudioEvent2::fadeOut", 11};       // (ctx) -> seconds
constexpr Abi::Method SetFadeOut {"IAudioEvent2::setFadeOut", 12}; // (ctx, seconds, edit)
constexpr Abi::Method Clone {"MAudioEvent::clone", 26};            // (int mode 0) -> new MAudioEvent, same clip, not inserted
} // namespace AudioSlot

namespace ChordSlot { // IChordEvent (MChordEvent, host class #54); setters write the event directly: used on new events only
constexpr Abi::Method Structure {"IChordEvent::structure", 3};       // -> int16: bit k = interval k+1 above the key note
constexpr Abi::Method KeyNote {"IChordEvent::keyNote", 4};           // -> int16 pitch class of the chord's root
constexpr Abi::Method BassNote {"IChordEvent::bassNote", 5};         // -> int16 24 + pitch class of the bass
constexpr Abi::Method SetStructure {"IChordEvent::setStructure", 9}; // (int16); set key and bass first
constexpr Abi::Method SetKeyNote {"IChordEvent::setKeyNote", 10};    // (int16 pitch class); the bass follows
constexpr Abi::Method SetBassNote {"IChordEvent::setBassNote", 11};  // (int16 pitch class)
} // namespace ChordSlot

namespace ListSlot { // CmLinkedList (arranger chains and their entries, issue #69)
constexpr Abi::Method At {"CmLinkedList::at", 34}; // (int32 index) -> element, or null past the end
} // namespace ListSlot

namespace AutoSlot {
constexpr Abi::Method Automation {"ITrack::automation", 6};      // -> IAutomation
constexpr Abi::Method TrackFor {"IAutomation::trackFor", 4};      // (int kind, int create) -> IAutomationTrack
constexpr Abi::Method SetRead {"IAutomation::setRead", 9};
constexpr Abi::Method IsRead {"IAutomation::isRead", 10};
// (const char* device path below the channel device, "Sends\\Slot 2", ParamID tag, int create) -> IAutomationTrack;
// finds the lane of that device and tag, or creates it (docs/research/automation-lanes-sends-plugins.md)
constexpr Abi::Method LaneFor {"IAutomationEx::laneFor", 3};
constexpr Abi::Method GetValue {"ICurvePoint::getValue", 7};      // normalized double
constexpr Abi::Method SetValue {"ICurvePoint::setValue", 8};
// tier "class": VSTVolumeValue (float)
constexpr Abi::Method DbToPosition {"VSTVolumeValue::dbToPosition", 120};
constexpr Abi::Method PositionToDb {"VSTVolumeValue::positionToDb", 121};
} // namespace AutoSlot

//------------------------------------------------------------------------
// Mixer channel values. ITrack / IController are interfaces; the Binding::Value slots are
// tier "class": primary vtable of internal classes. Abi::Method: located per object by code fingerprint,
// so a vtable that shifts (a base class gains a virtual method) is followed, not misread.
//------------------------------------------------------------------------
namespace MixSlot {
// ITrack
constexpr Abi::Method Channel {"ITrack::channel", 7};
// IController
constexpr Abi::Method Lookup {"IController::lookup", 4}; // (const char* name) -> Binding::Value* (owned by the channel)
// Binding::Value (primary vtable)
constexpr Abi::Method SetValue {"Binding::Value::setValue", 29};
constexpr Abi::Method GetValue {"Binding::Value::getValue", 30};
constexpr Abi::Method Max {"Binding::Value::maximum", 33}; // int: highest step of a stepped value (0..7 for an EQ type)
constexpr Abi::Method GetNormalized {"Binding::Value::getNormalized", 36};
constexpr Abi::Method SetNormalized {"Binding::Value::setNormalized", 37};
// Binding::Value edit protocol, as a UI control drives it
constexpr Abi::Method PerformEdit {"Binding::Value::performEdit", 50};
constexpr Abi::Method BeginEdit {"Binding::Value::beginEdit", 51};
constexpr Abi::Method EndEdit {"Binding::Value::endEdit", 52};
// Binding::ValueProxy (primary vtable)
constexpr Abi::Method ProxyTarget {"Binding::ValueProxy::target", 109}; // () -> the Binding::Value it stands for, or null
// VSTVolumeValue
constexpr Abi::Method GetGain {"VSTVolumeValue::getGain", 116};
constexpr Abi::Method SetGain {"VSTVolumeValue::setGain", 118};
} // namespace MixSlot

// GApplication (the application object) and PArrangement (a project's document): docs/research/save-project.md
namespace DocSlot {
constexpr Abi::Method ActiveDocument {"GApplication::activeDocument", 57}; // () -> GDocument*
constexpr Abi::Method SaveDocument {"GApplication::saveDocument", 58};     // (document, FNPath* or null) -> bool
constexpr Abi::Method SetPath {"PArrangement::setPath", 28};               // (FNPath* or null)
constexpr Abi::Method DesktopIsModal {"UDesktop::isModal", 120};           // () -> bool, a dialog is open
} // namespace DocSlot

// Transport::TransportDevice (host class singleton), its ITransportDevice3 subobject
namespace TransportSlot {
constexpr Abi::Method IsRunning {"ITransportDevice3::isRunning", 5}; // () -> bool: playing or recording (a byte field)
} // namespace TransportSlot

namespace FxSlot {
// IValue2 (subobject of Binding values)
constexpr Abi::Method GetString {"IValue2::getString", 3};
constexpr Abi::Method GetInt {"IValue2::getInt", 5};
constexpr Abi::Method SetInt {"IValue2::setInt", 6}; // set + performEdit
constexpr Abi::Method FromString {"IValue2::fromString", 18};
// UMenuValue (primary vtable; base of VstEffectTypeValue and VSTBusValue)
constexpr Abi::Method PopulateMenu {"UMenuValue::populateMenu", 106};
constexpr Abi::Method UpdateRange {"UMenuValue::updateRange", 111};
// IOptionMenu
constexpr Abi::Method Menu {"IOptionMenu::menu", 5};
// IMenu / IMenuItem
constexpr Abi::Method ItemAt {"IMenu::itemAt", 9};
constexpr Abi::Method Title {"IMenuItem::title", 4};
// UCommandMenuItem (primary): the item's value tag
constexpr Abi::Method Tag {"UCommandMenuItem::tag", 34};
constexpr int MaxInsertSlots = 16;
} // namespace FxSlot

// IActionManager2 (GCommandManager): Cubase key commands
namespace ActionSlot {
constexpr Abi::Method Dispatch {"IActionManager2::dispatch", 7};     // (category, name) -> 0 executed, 1 not, 4 failed
constexpr Abi::Method IsDisabled {"IActionManager2::isDisabled", 8}; // (category, name) -> 0 available
} // namespace ActionSlot

//------------------------------------------------------------------------
// Tier "offset": raw field offsets, read only with plausibility checks. Parameter names come from the
// plug-in's IEditController (fields found by code: Abi::field); ParamTitle/ParamUnits are Cubase's copy
// of the same ParameterInfo, used only when that route is unavailable.
//------------------------------------------------------------------------
namespace Offset {
#ifdef _WIN32
// The MSVC FString subobjects start at 0x90 and 0xa8. Both start with
// a vptr, followed by the character pointer and then the length.
constexpr size_t ParamTitle = 0x98;
constexpr size_t ParamUnits = 0xb0;
#else
constexpr size_t ParamTitle = 0x90; // VstParamValue: Steinberg::String title
constexpr size_t ParamUnits = 0xa8; // VstParamValue: Steinberg::String units
#endif
// Automation lanes (issue #57, docs/research/automation-lanes-sends-plugins.md); each pointer is checked by its RTTI class
constexpr size_t AutoLaneHead = 0xb0;   // MAutomationNode: first MAutomationTrackEvent (its lanes)
constexpr size_t LaneNext = 0x10;       // MAutomationTrackEvent: the next lane, nullptr at the end
constexpr size_t LaneEntry = 0x50;      // MAutomationTrackEvent: its MAutomationTrack (the device entry)
// MAutomationTrackEvent parameter tag, MAutomationTrack device pointer
// and the size of MAutomationNode's embedded object list.
#ifdef _WIN32
constexpr size_t LaneTag = 0x1b8;
constexpr size_t EntryOwner = 0xc8; // device returned by MAutomationTrack slot 28 (0xe8 is the node)
constexpr size_t AutoEntryCount = 0x13c;
#else
constexpr size_t LaneTag = 0x170;
constexpr size_t EntryOwner = 0xd8;
constexpr size_t AutoEntryCount = 0x138;
#endif
constexpr size_t AutoEntries = 0x140;    // MAutomationNode: the entries; the first is the channel device's own
constexpr size_t DeviceName = 0x18;      // PDeviceNode: Steinberg::String name (its buffer at +8, length and wide flag at +0x10)
constexpr size_t DeviceParent = 0x30;    // PDeviceNode: the parent device
} // namespace Offset

//------------------------------------------------------------------------
// Tier "class" and "address" items are located by their code at run time (abi_resolver.h):
// the slot numbers above are those of the analysed build; non-virtual functions and data are
// looked up by id in source/abi_fingerprints.inc (tools/abi/macos/gen_abi_fingerprints.py).
//------------------------------------------------------------------------

} // namespace CubaseAbi
