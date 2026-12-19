// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// cubase-mcp: a Cubase 16 project plug-in (extension) that runs an MCP server inside Cubase.
#include "projectplugin_iface.h"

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

#include <cstring>

using namespace Steinberg;
using namespace Steinberg::Vst;

namespace CubaseMcp {

static const FUID kPluginUID (0x5B7E2A11, 0x6C4D4F0A, 0x9E3B1C77, 0x0F1A2B3C);

static void logIID (const char* what, const TUID iid)
{
	char s[64];
	FUID::fromTUID (iid).toString (s);
	log ("%s %s", what, s);
}

//------------------------------------------------------------------------
class CubaseMcpPlugin : public SingleComponentEffect, public IProjectPlugin, public IProjectPlugin2
{
public:
	tresult PLUGIN_API initialize (FUnknown* context) override
	{
		tresult r = SingleComponentEffect::initialize (context);
		if (r != kResultOk)
			return r;
		addAudioInput (STR16 ("Stereo In"), SpeakerArr::kStereo);
		addAudioOutput (STR16 ("Stereo Out"), SpeakerArr::kStereo);

		log ("initialize, context=%p", context);
		Introspect::registerRoot ("context", context);
		Introspect::registerRoot ("plugin", static_cast<IAudioProcessor*> (this));
		IProjectPluginHost* host = nullptr;
		if (context && context->queryInterface (IProjectPluginHost::iid, (void**)&host) == kResultOk && host)
		{
			log ("IProjectPluginHost obtained from host context: %p", host);
			HostBridge::instance ().setHost (host);
			Introspect::registerRoot ("host", host);
			host->release ();
		}
		else
			log ("host context does not provide IProjectPluginHost");
		mcpServerAcquire ();
		acquired = true;
		if (++sInstances == 1)
			Introspect::heartbeat (true);
		Watch::start ();
		return kResultOk;
	}

	tresult PLUGIN_API setComponentHandler (IComponentHandler* handler) override
	{
		if (handler)
			Introspect::registerRoot ("handler", handler);
		return SingleComponentEffect::setComponentHandler (handler);
	}

	tresult PLUGIN_API terminate () override
	{
		log ("terminate");
		if (acquired)
		{ // terminate also comes after an initialize that failed: release only what was acquired
			acquired = false;
			// connections first: a tool call may be inside the watcher's before-change hook
			mcpServerRelease ();
			Watch::stop ();
			if (--sInstances == 0)
			{ // the last instance: nothing may use the host after this, and nothing may point into this code
				Introspect::forgetWatches ();
				Introspect::forgetHandles ();
				Introspect::heartbeat (false);
				Introspect::unregisterRoot ("host");
				HostBridge::instance ().setHost (nullptr);
			}
		}
		Introspect::unregisterRoot ("context");
		Introspect::unregisterRoot ("plugin");
		Introspect::unregisterRoot ("handler");
		return SingleComponentEffect::terminate ();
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
		if (FUnknownPrivate::iidEqual (_iid, IProjectPlugin::iid))
		{
			log ("QI IProjectPlugin");
			addRef ();
			*obj = static_cast<IProjectPlugin*> (this);
			return kResultOk;
		}
		if (FUnknownPrivate::iidEqual (_iid, IProjectPlugin2::iid))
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

	static FUnknown* createInstance (void*) { return (IAudioProcessor*)new CubaseMcpPlugin; }

private:
	bool acquired = false; // this instance holds a reference on the MCP server and the watcher
	static inline int sInstances = 0; // initialized instances (initialize and terminate run on the main thread)
};

} // namespace CubaseMcp

//------------------------------------------------------------------------
BEGIN_FACTORY_DEF (CUBASE_MCP_VENDOR, "https://github.com/johannhartmann/cubase-mcp", "")

	DEF_CLASS2 (INLINE_UID_FROM_FUID (CubaseMcp::kPluginUID),
	            PClassInfo::kManyInstances,
	            CUBASE_PROJECT_PLUGIN_CLASS,
	            CUBASE_MCP_NAME,
	            Vst::kDistributable,
	            "Fx",
	            CUBASE_MCP_VERSION_STR,
	            kVstVersionString,
	            CubaseMcp::CubaseMcpPlugin::createInstance)

END_FACTORY

bool InitModule () { return true; }
bool DeinitModule () { return true; }
