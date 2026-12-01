#pragma once

#include "DynamicHDT.h"

// Shape Physics "Smooth SMP Transitions" bridge (ddumaa/hdtSMP64 bfe6004): ShapePhysicsLive natives.
namespace hdt::papyrus
{
	void RegisterShapePhysicsLive(RE::BSScript::IVirtualMachine* registry);
}
