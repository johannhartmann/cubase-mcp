// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "pluginterfaces/base/iupdatehandler.h"

namespace CubaseMcp {

// The caller owns this observer for the entire process and explicitly unregisters it.
struct StaticDependent : Steinberg::IDependent
{
	Steinberg::tresult PLUGIN_API queryInterface (const Steinberg::TUID id, void** obj) override
	{
		using namespace Steinberg;
		if (!obj)
			return kInvalidArgument;
		*obj = nullptr;
		if (!FUnknownPrivate::iidEqual (id, IDependent::iid) && !FUnknownPrivate::iidEqual (id, FUnknown::iid))
			return kNoInterface;
		*obj = static_cast<IDependent*> (this);
		addRef ();
		return kResultOk;
	}
	Steinberg::uint32 PLUGIN_API addRef () override { return 1; }
	Steinberg::uint32 PLUGIN_API release () override { return 1; }
};

} // namespace CubaseMcp
