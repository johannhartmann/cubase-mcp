// SPDX-License-Identifier: Apache-2.0
// Independent project class and ordinary insert control. No server or project edits.
#include "windows_status.h"
#include "projectplugin_iface.h"
#include "version.h"
#include "public.sdk/source/main/pluginfactory.h"
#include "public.sdk/source/vst/vstsinglecomponenteffect.h"
#include "pluginterfaces/vst/ivsthostapplication.h"
#include <windows.h>
#include <algorithm>
#include <cstdio>
#include <cstring>

using namespace Steinberg;
using namespace Steinberg::Vst;

namespace {

void record (const char* role, const char* event, tresult result = kResultOk)
{
	wchar_t path[MAX_PATH], exe[MAX_PATH] = {};
	DWORD n = GetTempPathW (MAX_PATH, path);
	if (!n || n >= MAX_PATH || wcscat_s (path, L"CubaseMCPProbe.log") != 0)
		return;
	GetModuleFileNameW (nullptr, exe, MAX_PATH - 1);
	const wchar_t* name = wcsrchr (exe, L'\\');
	SYSTEMTIME t;
	GetSystemTime (&t);
	FILE* f = nullptr;
	if (_wfopen_s (&f, path, L"a") == 0)
	{
		fprintf (f, "%04u-%02u-%02uT%02u:%02u:%02uZ %ls pid=%lu %s %s 0x%08X\n",
		         t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond,
		         name ? name + 1 : exe, GetCurrentProcessId (), role, event, unsigned (result));
		fclose (f);
	}
}

class Probe final : public SingleComponentEffect, public IProjectPlugin, public IProjectPlugin2
{
	const char* role;
	CubaseMcp::Windows::StatusProvider provider;
	explicit Probe (const char* role) : role (role) { record (role, "created"); }

public:
	static FUnknown* project (void*) { return static_cast<IAudioProcessor*> (new Probe ("project")); }
	static FUnknown* control (void*) { return static_cast<IAudioProcessor*> (new Probe ("insert")); }

	tresult PLUGIN_API initialize (FUnknown* context) override
	{
		auto r = SingleComponentEffect::initialize (context);
		record (role, "initialize", r);
		if (r != kResultOk)
			return r;
		addAudioInput (STR16 ("In"), SpeakerArr::kStereo);
		addAudioOutput (STR16 ("Out"), SpeakerArr::kStereo);
		if (context)
		{
			check<IHostApplication> (context, "IHostApplication");
			check<IProjectPluginHost> (context, "IProjectPluginHost");
			checkProject (context, "initialize.IHostClasses");
			provider.start (context, !std::strcmp (role, "project"));
		}
		else
			record (role, "no-context", kInvalidArgument);
		return kResultOk;
	}

	tresult PLUGIN_API setComponentHandler (IComponentHandler* handler) override
	{
		auto result = SingleComponentEffect::setComponentHandler (handler);
		if (result == kResultOk && handler)
			checkProject (handler, "handler.IHostClasses");
		return result;
	}

	IPlugView* PLUGIN_API createView (FIDString name) override
	{
		// During project restore, initialize may run before the project becomes active.
		if (getHostContext () && name && !std::strcmp (name, ViewType::kEditor))
			checkProject (getHostContext (), "editor.IHostClasses");
		return SingleComponentEffect::createView (name);
	}

	tresult PLUGIN_API terminate () override
	{
		provider.stop ();
		return SingleComponentEffect::terminate ();
	}

	void checkProject (FUnknown* context, const char* event)
	{
		auto status = CubaseHost::readProject (context, [&] (const char* step, tresult result) {
			record (role, std::strcmp (step, "IHostClasses") ? step : event, result);
		});
		if (status.information)
		{
			char countEvent[64];
			std::snprintf (countEvent, sizeof countEvent, "projectCount=%d", int (status.count));
			record (role, countEvent, status.count < 0 ? kInternalError : kResultOk);
		}
	}

	template<class T> void check (FUnknown* context, const char* what)
	{
		tresult result;
		CubaseHost::query<T> (context, T::iid, result);
		record (role, what, result);
	}

	tresult PLUGIN_API queryInterface (const TUID iid, void** obj) override
	{
		if (FUnknownPrivate::iidEqual (iid, IProjectPlugin::iid))
		{
			record (role, "host-queried-IProjectPlugin");
			*obj = static_cast<IProjectPlugin*> (this);
		}
		else if (FUnknownPrivate::iidEqual (iid, IProjectPlugin2::iid))
		{
			record (role, "host-queried-IProjectPlugin2");
			*obj = static_cast<IProjectPlugin2*> (this);
		}
		else
			return SingleComponentEffect::queryInterface (iid, obj);
		addRef ();
		return kResultOk;
	}
	REFCOUNT_METHODS (SingleComponentEffect)
	void PLUGIN_API projectPluginReserved0 () override {}
	int32 PLUGIN_API projectPluginFlag () override { return 1; }

	tresult PLUGIN_API process (ProcessData& data) override
	{
		if (!data.numInputs || !data.numOutputs || data.numSamples <= 0)
			return kResultOk;
		auto& in = data.inputs[0];
		auto& out = data.outputs[0];
		if (data.symbolicSampleSize != kSample32)
			return kResultFalse;
		for (int32 c = 0; c < std::min (in.numChannels, out.numChannels); ++c)
			if (in.channelBuffers32[c] != out.channelBuffers32[c])
				std::memcpy (out.channelBuffers32[c], in.channelBuffers32[c], data.numSamples * sizeof (Sample32));
		out.silenceFlags = in.silenceFlags;
		return kResultOk;
	}
};
} // namespace

BEGIN_FACTORY_DEF (CUBASE_MCP_VENDOR, "https://github.com/johannhartmann/cubase-mcp", "")
	DEF_CLASS2 (INLINE_UID (0x55DA4009, 0x104A4BCA, 0xA72A7FDC, 0x52CC1F93), PClassInfo::kManyInstances,
	            CUBASE_PROJECT_PLUGIN_CLASS, "MCP Project Probe", Vst::kDistributable, "Fx",
	            CUBASE_MCP_VERSION_STR, kVstVersionString, Probe::project)
	DEF_CLASS2 (INLINE_UID (0x08DB20A3, 0x63234104, 0xABB749EE, 0x038E53B1), PClassInfo::kManyInstances,
	            kVstAudioEffectClass, "MCP Insert Probe", Vst::kDistributable, "Fx|Tools",
	            CUBASE_MCP_VERSION_STR, kVstVersionString, Probe::control)
END_FACTORY

bool InitModule () { record ("module", "loaded"); return true; }
bool DeinitModule () { return true; }
