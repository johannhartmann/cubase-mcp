// SPDX-License-Identifier: Apache-2.0
// Private interfaces reconstructed on macOS, see docs/internals.md sections 3 and 4.
// The SDK selects the platform GUID layout. Always use the returned interface pointer.
#pragma once

#include "interface_ids.h"

namespace Steinberg::CubaseHost {

struct IHostClasses : FUnknown
{
	virtual tresult PLUGIN_API createInstance (const TUID cid, FUnknown** obj) = 0;
};

struct IProjectInformation : FUnknown
{
	virtual int32 PLUGIN_API projectCount () = 0;
	virtual FUnknown* PLUGIN_API projectAt (int32 index) = 0;
	virtual FUnknown* PLUGIN_API activeProject () = 0;
};

template<class T> IPtr<T> query (FUnknown* context, const TUID iid, tresult& result)
{
	void* p = nullptr;
	result = context ? context->queryInterface (iid, &p) : kInvalidArgument;
	if (result == kResultOk && !p)
		result = kInternalError;
	return owned (result == kResultOk ? static_cast<T*> (p) : nullptr);
}

struct ProjectStatus
{
	bool classes = false, information = false, active = false, root = false;
	int32 count = -1;
};

// Called only on the host's UI thread. The active project is borrowed.
template<class Log> ProjectStatus readProject (FUnknown* context, Log log)
{
	ProjectStatus status;
	tresult r;
	auto classes = query<IHostClasses> (context, hostClasses, r);
	log ("IHostClasses", r);
	if (!classes)
		return status;
	status.classes = true;
	FUnknown* raw = nullptr;
	r = classes->createInstance (projectInfo, &raw);
	log ("createInstance.IProjectInformation", r == kResultOk && !raw ? kInternalError : r);
	if (r != kResultOk || !raw)
		return status;
	auto object = owned (raw);
	auto info = query<IProjectInformation> (object, projectInfo, r);
	log ("IProjectInformation", r);
	if (!info)
		return status;
	status.information = true;
	status.count = info->projectCount ();
	if (status.count <= 0)
		return status;
	auto* active = info->activeProject ();
	log ("activeProject", active ? kResultOk : kResultFalse);
	if (active)
	{
		status.active = true;
		auto root = query<FUnknown> (active, projectObject2, r);
		status.root = root != nullptr;
		log ("activeProject.IProjectObject2", r);
	}
	return status;
}

} // namespace Steinberg::CubaseHost
