// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// Project plug-in and stereo insert entry points for Cubase 15 and 16.
#include "projectplugin_iface.h"

#include "host_classes.h"
#ifdef _WIN32
#include "windows_status.h"
#endif
#include "compat.h"
#include "host_bridge.h"
#include "introspect.h"
#include "watch.h"
#include "mcp_server.h"
#include "version.h"

#include "public.sdk/source/main/pluginfactory.h"
#include "public.sdk/source/vst/vstaudioprocessoralgo.h"
#include "public.sdk/source/vst/vstsinglecomponenteffect.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivstprocesscontext.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include <atomic>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <vector>

using namespace Steinberg;
using namespace Steinberg::Vst;

namespace CubaseMcp {

#ifdef __APPLE__
IPlugView* makeSettingsEditor ();
#endif

static const FUID kPluginUID (0x5B7E2A11, 0x6C4D4F0A, 0x9E3B1C77, 0x0F1A2B3C);

static void logIID (const char* what, const TUID iid)
{
	char s[64];
	FUID::fromTUID (iid).toString (s);
	log ("%s %s", what, s);
}

class CubaseMcpPlugin : public SingleComponentEffect, public IProjectPlugin, public IProjectPlugin2
{
    bool logging = false;
public:
#ifdef __APPLE__
    IPlugView* PLUGIN_API createView (FIDString name) override
    {
        if (!projectPlugin || !name || std::strcmp (name, ViewType::kEditor) != 0) return nullptr;
        return makeSettingsEditor ();
    }
#endif
	explicit CubaseMcpPlugin (bool project) : projectPlugin (project) {}
	tresult PLUGIN_API initialize (FUnknown* context) override
	{
		tresult r = SingleComponentEffect::initialize (context);
		if (r != kResultOk)
			return r;
        startLogging (); logging = true;
		addAudioInput (STR16 ("Stereo In"), SpeakerArr::kStereo);
		addAudioOutput (STR16 ("Stereo Out"), SpeakerArr::kStereo);
		parameters.addParameter (STR16 ("Bypass"), nullptr, 1, 0,
		                         ParameterInfo::kCanAutomate | ParameterInfo::kIsBypass, kBypass);

#ifdef _WIN32
		provider.start (context, projectPlugin);
		if (!projectPlugin || !Compat::build ().inCubase) return kResultOk;
#endif
		// Loading someone else's project containing an insert must not start an edit server.
		if (!projectPlugin)
		{
			const char* enable = std::getenv ("CUBASE_MCP_INSERT");
			if (!enable || std::strcmp (enable, "1") || !Compat::build ().inCubase)
				return kResultOk;
		}
		tresult result;
		auto classes = CubaseHost::query<CubaseHost::IHostClasses> (context, CubaseHost::hostClasses, result);
		hasClasses = classes != nullptr;
		host = CubaseHost::query<IProjectPluginHost> (context, IProjectPluginHost::iid, result);
		if (!projectPlugin && !host && !hasClasses)
			return kResultOk;
		instances.push_back (this);
		selectHost ();
		mcpServerAcquire ();
		if (instances.size () == 1)
			Introspect::heartbeat (true);
		Watch::start ();
		return kResultOk;
	}

    tresult PLUGIN_API setActive (TBool state) override
    {
        const auto result = SingleComponentEffect::setActive (state);
        if (result == kResultOk) {
            active = state != 0;
            updateWatcher ();
            log ("watch: host activation %s", active.load () ? "on" : "off");
        }
        return result;
    }

    tresult PLUGIN_API setProcessing (TBool state) override
    {
        processing = state != 0;
        updateWatcher ();
        log ("watch: host processing %s", processing.load () ? "on" : "off");
        return kResultOk;
    }

    tresult PLUGIN_API setParamNormalized (ParamID id, ParamValue value) override
    {
        const auto result = SingleComponentEffect::setParamNormalized (id, value);
        if (result == kResultOk && id == kBypass) {
            bypassed = value >= 0.5; updateWatcher ();
            log ("watch: host bypass %s", bypassed.load () ? "on" : "off");
        }
        return result;
    }

	tresult PLUGIN_API setComponentHandler (IComponentHandler* handler) override
	{
		auto result = SingleComponentEffect::setComponentHandler (handler);
		if (result == kResultOk && selected == this)
			setRoot ("handler", handler);
		return result;
	}

	tresult PLUGIN_API terminate () override
	{
#ifdef _WIN32
		provider.stop ();
#endif
		auto it = std::find (instances.begin (), instances.end (), this);
		if (it != instances.end ())
		{
			mcpServerRelease ();
			Watch::stop ();
			instances.erase (std::find (instances.begin (), instances.end (), this));
			if (instances.empty ())
			{
				Introspect::forgetWatches ();
				Introspect::forgetHandles ();
				Introspect::heartbeat (false);
			}
			selectHost ();
			host = nullptr;
		}
        auto result = SingleComponentEffect::terminate ();
        if (logging) { logging = false; stopLogging (); }
        return result;
	}

	tresult PLUGIN_API setBusArrangements (SpeakerArrangement* inputs, int32 numIns, SpeakerArrangement* outputs,
	                                       int32 numOuts) override
	{
		if (numIns == 1 && numOuts == 1 && inputs[0] == outputs[0])
			return SingleComponentEffect::setBusArrangements (inputs, numIns, outputs, numOuts);
		return kResultFalse;
	}

	tresult PLUGIN_API canProcessSampleSize (int32 symbolicSampleSize) override
	{
		return (symbolicSampleSize == kSample32 || symbolicSampleSize == kSample64) ? kResultTrue : kResultFalse;
	}

	tresult PLUGIN_API process (ProcessData& data) override
	{
        // Hosts can send standard bypass changes through a parameter flush.
        // Flush calls may contain the change without any audio buffers.
        if (data.inputParameterChanges)
            for (int32 i = 0; i < data.inputParameterChanges->getParameterCount (); ++i) {
                auto* queue = data.inputParameterChanges->getParameterData (i);
                if (!queue || queue->getPointCount () <= 0) continue;
                int32 offset = 0; ParamValue value = 0;
                if (queue->getPoint (queue->getPointCount () - 1, offset, value) == kResultOk) {
                    if (queue->getParameterId () == kBypass) { bypassed = value >= 0.5; updateWatcher (); }
                }
            }
		// pass-through
		if (data.numInputs < 1 || data.numOutputs < 1 || data.numSamples <= 0 || !data.inputs || !data.outputs)
			return kResultOk; // also a flush call without buffers
		auto& in = data.inputs[0];
		auto& out = data.outputs[0];
		const bool is64 = data.symbolicSampleSize == kSample64;
		if (is64 ? (!in.channelBuffers64 || !out.channelBuffers64) : (!in.channelBuffers32 || !out.channelBuffers32))
			return kResultOk;
		int32 ch = std::min (in.numChannels, out.numChannels);
		size_t bytes = (size_t)data.numSamples *
		               (data.symbolicSampleSize == kSample64 ? sizeof (Sample64) : sizeof (Sample32));
		for (int32 c = 0; c < ch; ++c)
		{
			void* src = data.symbolicSampleSize == kSample64 ? (void*)in.channelBuffers64[c] : (void*)in.channelBuffers32[c];
			void* dst = data.symbolicSampleSize == kSample64 ? (void*)out.channelBuffers64[c] : (void*)out.channelBuffers32[c];
			if (src && dst && src != dst)
				memcpy (dst, src, bytes);
		}
		out.silenceFlags = in.silenceFlags;
		return kResultOk;
	}

	// IProjectPlugin
	void PLUGIN_API projectPluginReserved0 () override { log ("IProjectPlugin[3] called"); }
	// IProjectPlugin2
	int32 PLUGIN_API projectPluginFlag () override
	{
		log ("IProjectPlugin2[3] called");
		return 0;
	}

	tresult PLUGIN_API queryInterface (const TUID _iid, void** obj) override
	{
		if (projectPlugin && FUnknownPrivate::iidEqual (_iid, IProjectPlugin::iid))
		{
			log ("QI IProjectPlugin");
			addRef ();
			*obj = static_cast<IProjectPlugin*> (this);
			return kResultOk;
		}
		if (projectPlugin && FUnknownPrivate::iidEqual (_iid, IProjectPlugin2::iid))
		{
			log ("QI IProjectPlugin2");
			addRef ();
			*obj = static_cast<IProjectPlugin2*> (this);
			return kResultOk;
		}
		tresult r = SingleComponentEffect::queryInterface (_iid, obj);
		if (r != kResultOk)
			logIID ("QI (not supported)", _iid);
		return r;
	}
	REFCOUNT_METHODS (SingleComponentEffect)

	static FUnknown* createInstance (void*) { return (IAudioProcessor*)new CubaseMcpPlugin (true); }
	static FUnknown* createInsert (void*) { return (IAudioProcessor*)new CubaseMcpPlugin (false); }

private:
	const bool projectPlugin;
#ifdef _WIN32
	Windows::StatusProvider provider;
#endif
	IPtr<IProjectPluginHost> host;
	bool hasClasses = false;
    static constexpr ParamID kBypass = 0;
    std::atomic<bool> active {true}, processing {true}, bypassed {false}, watchSelected {false};
    void updateWatcher () {
        if (watchSelected.load ()) Watch::setEnabled (active.load () && processing.load () && !bypassed.load ());
    }
	static inline std::vector<CubaseMcpPlugin*> instances;
	static inline CubaseMcpPlugin* selected = nullptr;
	static void setRoot (const char* key, FUnknown* value)
	{
		if (value) Introspect::registerRoot (key, value);
		else Introspect::unregisterRoot (key);
	}
	// Main thread only. The project object provider and JSON service may be
	// supplied by different instances. Rebind both when an insert is removed.
	static void selectHost ()
	{
		Watch::setEnabled (false); // Cancel queued reads before rebinding their host roots.
		for (auto* p : instances) p->watchSelected = false;
		selected = nullptr;
		IProjectPluginHost* jsonHost = nullptr;
		for (auto* p : instances)
		{
			if (p->host && (!jsonHost || p->projectPlugin))
				jsonHost = p->host;
			if (!selected || (p->hasClasses && (!selected->hasClasses || p->projectPlugin)))
				selected = p;
		}
		auto& bridge = HostBridge::instance ();
		bridge.setHost (jsonHost);
		bridge.setHostClasses (selected && selected->hasClasses);
		setRoot ("host", jsonHost);
		setRoot ("context", selected ? selected->getHostContext () : nullptr);
		setRoot ("plugin", selected ? static_cast<IAudioProcessor*> (selected) : nullptr);
		setRoot ("handler", selected ? selected->getComponentHandler () : nullptr);
		if (selected) { selected->watchSelected = true; selected->updateWatcher (); }
		else Watch::setEnabled (false);
	}
};

} // namespace CubaseMcp

//------------------------------------------------------------------------
BEGIN_FACTORY_DEF (CUBASE_MCP_VENDOR, "https://github.com/johannhartmann/cubase-mcp", "")

	DEF_CLASS2 (INLINE_UID_FROM_FUID (CubaseMcp::kPluginUID),
	            PClassInfo::kManyInstances,
	            CUBASE_PROJECT_PLUGIN_CLASS,
	            CUBASE_MCP_NAME,
	            0, // SingleComponentEffect is non-distributable (VST3 SDK contract).
	            "Fx",
	            CUBASE_MCP_VERSION_STR,
	            kVstVersionString,
	            CubaseMcp::CubaseMcpPlugin::createInstance)

	DEF_CLASS2 (INLINE_UID (0x48B8B8A0, 0x7FBF43C3, 0xAD197924, 0x61C40C5D),
	            PClassInfo::kManyInstances, kVstAudioEffectClass, "Cubase MCP Insert", 0, "Fx|Tools",
	            CUBASE_MCP_VERSION_STR, kVstVersionString, CubaseMcp::CubaseMcpPlugin::createInsert)

END_FACTORY

bool InitModule () { return true; }
bool DeinitModule () { return true; }
