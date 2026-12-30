// SPDX-License-Identifier: Apache-2.0
// Test-only instrument. No project API, server or installed sound library.
#include "public.sdk/source/main/pluginfactory.h"
#include "public.sdk/source/vst/vstsinglecomponenteffect.h"
#include "pluginterfaces/vst/ivstnoteexpression.h"
#include "pluginterfaces/vst/ivstevents.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "pluginterfaces/base/ibstream.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

using namespace Steinberg;
using namespace Steinberg::Vst;

class TestKeys final : public SingleComponentEffect, public IKeyswitchController
{
	struct Voice { double phase = 0, step = 0, gain = 0; };
	std::array<Voice, 128> voices {};
	double level = 0.5, cutoff = 0.75, filtered = 0;
public:
	static FUnknown* make (void*) { return static_cast<IAudioProcessor*> (new TestKeys); }
	tresult PLUGIN_API initialize (FUnknown* host) override
	{
		auto result = SingleComponentEffect::initialize (host);
		if (result != kResultOk) return result;
		addEventInput (STR16 ("MIDI"), 16);
		addAudioOutput (STR16 ("Out"), SpeakerArr::kStereo);
		parameters.addParameter (STR16 ("Test level"), nullptr, 0, 0.5, ParameterInfo::kCanAutomate, 100);
		parameters.addParameter (STR16 ("Cutoff"), nullptr, 0, 0.75, ParameterInfo::kCanAutomate, 101);
		return kResultOk;
	}
	tresult PLUGIN_API queryInterface (const TUID id, void** obj) override
	{
		if (!FUnknownPrivate::iidEqual (id, IKeyswitchController::iid))
			return SingleComponentEffect::queryInterface (id, obj);
		*obj = static_cast<IKeyswitchController*> (this);
		addRef ();
		return kResultOk;
	}
	REFCOUNT_METHODS (SingleComponentEffect)
	int32 PLUGIN_API getKeyswitchCount (int32 bus, int16) override { return bus == 0 ? 2 : 0; }
	tresult PLUGIN_API getKeyswitchInfo (int32 bus, int16, int32 i, KeyswitchInfo& info) override
	{
		if (bus || i < 0 || i > 1) return kInvalidArgument;
		info = {};
		info.typeId = kNoteOnKeyswitchTypeID;
		info.keyswitchMin = info.keyswitchMax = 24 + i;
		info.keyRemapped = info.unitId = -1;
		const auto name = i ? STR16 ("Pizzicato") : STR16 ("Staccato");
		for (int j = 0; name[j]; ++j) info.title[j] = info.shortTitle[j] = name[j];
		return kResultOk;
	}
	tresult PLUGIN_API setState (IBStream* stream) override
	{
		double savedLevel = 0, savedCutoff = 0.75;
		int32 n = 0;
		if (!stream || stream->read (&savedLevel, sizeof savedLevel, &n) != kResultOk || n != sizeof savedLevel ||
		    !(savedLevel >= 0 && savedLevel <= 1)) return kResultFalse;
		// Earlier test presets contain only the level.
		if (stream->read (&savedCutoff, sizeof savedCutoff, &n) != kResultOk || n != sizeof savedCutoff)
			savedCutoff = 0.75;
		if (!(savedCutoff >= 0 && savedCutoff <= 1)) return kResultFalse;
		setParamNormalized (100, level = savedLevel);
		return setParamNormalized (101, cutoff = savedCutoff);
	}
	tresult PLUGIN_API getState (IBStream* stream) override
	{
		double state[] = {getParamNormalized (100), getParamNormalized (101)};
		return stream ? stream->write (state, sizeof state, nullptr) : kInvalidArgument;
	}
	tresult PLUGIN_API setProcessing (TBool) override
	{
		voices = {};
		filtered = 0;
		return kResultOk;
	}
	tresult PLUGIN_API process (ProcessData& data) override
	{
		// Block-rate controls suffice for comparing static parameter edits.
		if (auto changes = data.inputParameterChanges)
			for (int32 i = 0; i < changes->getParameterCount (); ++i)
			{
				auto q = changes->getParameterData (i);
				int32 offset = 0;
				double v;
				if (!q || !q->getPointCount () || q->getPoint (q->getPointCount () - 1, offset, v) != kResultOk) continue;
				if (q->getParameterId () == 100) level = v;
				if (q->getParameterId () == 101) cutoff = v;
			}
		if (data.numOutputs && data.numSamples > 0)
		{
			if (data.symbolicSampleSize != kSample32 || processSetup.sampleRate <= 0) return kResultFalse;
			auto& out = data.outputs[0];
			const double scale = 6.283185307179586 / processSetup.sampleRate;
			const double alpha = 1 - std::exp (-scale * 20 * std::pow (1000., cutoff));
			int32 event = 0;
			Event e {};
			auto next = [&] { return data.inputEvents && event < data.inputEvents->getEventCount () &&
			                         data.inputEvents->getEvent (event++, e) == kResultOk; };
			bool pending = next ();
			for (int32 i = 0; i < data.numSamples; ++i)
			{
				while (pending && e.sampleOffset <= i)
				{
					// Reserve the low octave and keyswitches. Out-of-range phrases must
					// stay silent even though a probe at middle C can sound.
					if (e.type == Event::kNoteOnEvent && e.noteOn.pitch >= 36 && unsigned (e.noteOn.pitch) < voices.size ())
						voices[e.noteOn.pitch] = {0, 440 * scale * std::exp2 ((e.noteOn.pitch - 69) / 12.), e.noteOn.velocity};
					if (e.type == Event::kNoteOffEvent && unsigned (e.noteOff.pitch) < voices.size ())
						voices[e.noteOff.pitch] = {};
					pending = next ();
				}
				double sample = 0;
				for (auto& v : voices)
					if (v.gain) { sample += std::sin (v.phase) * v.gain; v.phase += v.step; }
				filtered += alpha * (sample - filtered);
				for (int32 ch = 0; ch < out.numChannels; ++ch)
					out.channelBuffers32[ch][i] = float (0.12 * level * std::tanh (filtered));
			}
			out.silenceFlags = 0;
		}
		return kResultOk;
	}
};

BEGIN_FACTORY_DEF ("MCP for Cubase Tests", "https://github.com/johannhartmann/cubase-mcp", "")
	DEF_CLASS2 (INLINE_UID (0xEF784950, 0xC71940A1, 0x981CA72C, 0xA1BCF30D), PClassInfo::kManyInstances,
	            kVstAudioEffectClass, "MCP Test Keys", Vst::kSimpleModeSupported, "Instrument|Synth",
	            "1.0.0", kVstVersionString, TestKeys::make)
	DEF_CLASS2 (INLINE_UID (0xEF784950, 0xC71940A1, 0x981CA72C, 0xA1BCF30E), PClassInfo::kManyInstances,
	            kVstAudioEffectClass, "MCP Test Spare", Vst::kSimpleModeSupported, "Instrument|Synth",
	            "1.0.0", kVstVersionString, TestKeys::make)
END_FACTORY
bool InitModule () { return true; }
bool DeinitModule () { return true; }
