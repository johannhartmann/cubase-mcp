// SPDX-License-Identifier: Apache-2.0
// Check the actual DLL, including the class that an older host might skip altogether.
#include "windows_status.h"
#include "projectplugin_iface.h"
#include "pluginterfaces/base/ipluginbase.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include <windows.h>
#include <cstdio>
#include <cstring>
#include <initializer_list>

using namespace Steinberg;

// Exercise the real DLL with a borrowed active project and track every acquired reference.
struct TestHost final : CubaseHost::IHostClasses, CubaseHost::IProjectInformation, IProjectPluginHost
{
	enum State { Unsupported, CreationFailed, NoProjects, Inactive, Active, ActiveWithService };
	State state = Unsupported;
	uint32 refs = 1;
	int queries = 0, creations = 0, counts = 0, lookups = 0, roots = 0;
	uint32 PLUGIN_API addRef () override { return ++refs; }
	uint32 PLUGIN_API release () override { return --refs; }
	tresult PLUGIN_API queryInterface (const TUID iid, void** obj) override
	{
		*obj = nullptr;
		if (FUnknownPrivate::iidEqual (iid, CubaseHost::hostClasses))
		{
			++queries;
			if (state != Unsupported)
				*obj = static_cast<IHostClasses*> (this);
		}
		else if (state == ActiveWithService && FUnknownPrivate::iidEqual (iid, IProjectPluginHost::iid))
			*obj = static_cast<IProjectPluginHost*> (this);
		else if (FUnknownPrivate::iidEqual (iid, CubaseHost::projectInfo))
			*obj = static_cast<IProjectInformation*> (this);
		else if (FUnknownPrivate::iidEqual (iid, CubaseHost::projectObject2))
		{
			++roots;
			*obj = static_cast<IProjectInformation*> (this);
		}
		else if (FUnknownPrivate::iidEqual (iid, FUnknown::iid))
			*obj = static_cast<IHostClasses*> (this);
		if (!*obj)
			return kNoInterface;
		addRef ();
		return kResultOk;
	}
	tresult PLUGIN_API createInstance (const TUID cid, FUnknown** obj) override
	{
		++creations;
		*obj = nullptr;
		if (state == CreationFailed || !FUnknownPrivate::iidEqual (cid, CubaseHost::projectInfo))
			return kNoInterface;
		addRef ();
		*obj = static_cast<IProjectInformation*> (this);
		return kResultOk;
	}
	tresult PLUGIN_API request (const char* const&, IProjectPluginRequestCallback*, uint64&) override
	{
		return kNotImplemented;
	}
	tresult PLUGIN_API lookupRequest (uint64) override { return kNotImplemented; }
	int32 PLUGIN_API projectCount () override { ++counts; return state == NoProjects ? 0 : 1; }
	FUnknown* PLUGIN_API projectAt (int32) override { return nullptr; }
	FUnknown* PLUGIN_API activeProject () override
	{
		++lookups;
		return state >= Active ? static_cast<IProjectInformation*> (this) : nullptr;
	}
};

static HWND localEndpoint ()
{
	using namespace CubaseMcp::Windows;
	for (HWND h = nullptr; (h = FindWindowExW (HWND_MESSAGE, h, L"Static", endpoint));)
	{
		DWORD pid = 0;
		GetWindowThreadProcessId (h, &pid);
		if (pid == GetCurrentProcessId ()) return h;
	}
	return nullptr;
}

static bool checkHost (Vst::IComponent* component, bool plugin, bool project)
{
	using namespace CubaseMcp::Windows;
	for (auto state : {TestHost::Unsupported, TestHost::CreationFailed, TestHost::NoProjects,
	                   TestHost::Inactive, TestHost::Active, TestHost::ActiveWithService})
	{
		TestHost host;
		host.state = state;
		if (component->initialize (static_cast<CubaseHost::IHostClasses*> (&host)) != kResultOk)
			return false;
        if (plugin) {
            Vst::IEditController* rawController = nullptr;
            component->queryInterface (INLINE_UID_OF (Vst::IEditController), (void**)&rawController);
            auto controller = owned (rawController);
            Vst::ParameterInfo bypass {};
            if (!controller || controller->getParameterCount () != 1 ||
                controller->getParameterInfo (0, bypass) != kResultOk ||
                !(bypass.flags & Vst::ParameterInfo::kIsBypass) ||
                controller->setParamNormalized (bypass.id, 1) != kResultOk ||
                controller->getParamNormalized (bypass.id) != 1 ||
                controller->setParamNormalized (bypass.id, 0) != kResultOk ||
                component->setActive (false) != kResultOk || component->setActive (true) != kResultOk)
                return false;
        }
		auto hwnd = localEndpoint ();
		bool ok = hwnd != nullptr;
		if (plugin && hwnd)
		{
			auto flags = SendMessageW (hwnd, getStatus, 0, 0);
			DWORD_PTR expected = Ready | (project ? ProjectPlugin : 0);
			if (state != TestHost::Unsupported) expected |= HostClasses;
			if (state >= TestHost::NoProjects) expected |= ProjectInfo | CountKnown;
			if (state >= TestHost::Inactive) expected |= 1 << countShift;
			if (state >= TestHost::Active) expected |= Active | Root;
			if (state == TestHost::ActiveWithService) expected |= ProjectHost;
			ok = DWORD_PTR (flags) == expected;
		}
		if (component->terminate () != kResultOk || !ok || localEndpoint () || host.refs != 1 || host.queries != 1 ||
		    host.creations != (state >= TestHost::CreationFailed) || host.counts != (state >= TestHost::NoProjects) ||
		    host.lookups != (state >= TestHost::Inactive) || host.roots != (state >= TestHost::Active))
		{
			std::printf ("host scenario %d failed, refs=%u queries=%d creations=%d counts=%d lookups=%d roots=%d\n",
			             int (state), host.refs, host.queries, host.creations, host.counts, host.lookups, host.roots);
			return false;
		}
	}
	return true;
}

static bool checkClasses (IPluginFactory* factory, bool plugin)
{
	bool project = false, insert = false;
	for (int32 i = 0; i < factory->countClasses (); ++i)
	{
		PClassInfo info {};
		if (factory->getClassInfo (i, &info) != kResultOk)
			return false;
		std::printf ("%s (%s)\n", info.name, info.category);
		Vst::IComponent* raw = nullptr;
		if (factory->createInstance (info.cid, INLINE_UID_OF (Vst::IComponent), (void**)&raw) != kResultOk || !raw)
			return false;
		auto component = owned (raw);
		if (!checkHost (raw, plugin, !std::strcmp (info.category, "Project Plugin Audio Class")))
			return false;
		if (!std::strcmp (info.category, "Project Plugin Audio Class"))
		{
			FUnknownPtr<IProjectPlugin> first (raw);
			FUnknownPtr<IProjectPlugin2> second (raw);
			project = first && second && second->projectPluginFlag () == (plugin ? 0 : 1);
		}
		else if (!std::strcmp (info.category, kVstAudioEffectClass))
			insert = true;
	}
	return project && insert;
}

int wmain (int argc, wchar_t** argv)
{
	if (argc != 2 && argc != 3)
		return 1;
	HMODULE dll = LoadLibraryW (argv[1]);
	if (!dll)
		return 1;
	auto init = reinterpret_cast<bool (*) ()> (GetProcAddress (dll, "InitDll"));
	auto exitDll = reinterpret_cast<bool (*) ()> (GetProcAddress (dll, "ExitDll"));
	auto getFactory = reinterpret_cast<IPluginFactory* (PLUGIN_API*) ()> (GetProcAddress (dll, "GetPluginFactory"));
	if (!init || !exitDll || !getFactory || !init ())
		return 1;
	auto* factory = getFactory ();
	bool ok = factory && checkClasses (factory, argc == 3);
	if (factory)
		factory->release ();
	ok = exitDll () && ok;
	FreeLibrary (dll);
	return ok ? 0 : 1;
}
