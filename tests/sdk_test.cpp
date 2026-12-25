// SPDX-License-Identifier: Apache-2.0
#include "sdk_dependency.h"
#include "base/source/updatehandler.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include <type_traits>
#include <cstdio>

using namespace Steinberg;
using Subscription = tresult (PLUGIN_API IUpdateHandler::*) (FUnknown*, IDependent*);
static_assert (std::is_same_v<decltype (&IUpdateHandler::addDependent), Subscription>);
static_assert (std::is_same_v<decltype (&IUpdateHandler::removeDependent), Subscription>);
static_assert (IDependent::kChanged == 1);

struct Observer final : CubaseMcp::StaticDependent
{
	int changes = 0;
	void PLUGIN_API update (FUnknown*, int32 message) override
	{
		if (message == IDependent::kChanged)
			++changes;
	}
};

#define CHECK(x) do { if (!(x)) { std::fprintf (stderr, "failed: %s\n", #x); return 1; } } while (false)

int main ()
{
	static Observer first, second, observer;
	UpdateHandler handler;
	IUpdateHandler& api = handler;
	void* result = nullptr;
	CHECK (observer.queryInterface (IDependent::iid, &result) == kResultOk && result == &observer);
	CHECK (observer.queryInterface (FUnknown::iid, &result) == kResultOk && result == &observer);
	CHECK (observer.queryInterface (INLINE_UID_OF (Vst::IEditController), &result) == kNoInterface && !result);
	for (auto* object : {&first, &second, &first})
	{
		int before = observer.changes;
		CHECK (api.addDependent (object, &observer) == kResultOk);
		api.triggerUpdates (object, IDependent::kWillChange);
		CHECK (observer.changes == before);
		api.triggerUpdates (object, IDependent::kChanged);
		CHECK (observer.changes == before + 1);
		CHECK (api.removeDependent (object, &observer) == kResultOk);
		api.triggerUpdates (object, IDependent::kChanged);
		CHECK (observer.changes == before + 1);
	}
	return 0;
}
