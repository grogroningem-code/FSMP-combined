// Shape Physics "Smooth SMP Transitions" natives by ddumaa (ddumaa/hdtSMP64 bfe6004, GPLv3 with the upstream
// exceptions). Moved out of dhdtPapyrusFunctions.cpp. Changes: the registration is a function of its own, and
// findLiveSystem reads the cached first-person flag (PR 317) instead of walking the scene graph off the main thread.
#include "ShapePhysicsLivePapyrus.h"
#include "ActorManager.h"
#include "hdtSkyrimPhysicsWorld.h"
#include <cmath>

namespace
{
	using hdt::LiveProfileKind;

	struct LiveSystem
	{
		RE::BSTSmartPointer<hdt::SkyrimSystem> system;
		std::string path;
		bool ambiguous = false;
	};

	// Match the actor and ArmorAddon IDs as DynamicHDT does, then restrict the
	// result to a single third-person system in the requested profile family.
	// Call with the actor manager lock held.
	LiveSystem findLiveSystem(hdt::ActorManager& manager, RE::FormID actor, RE::FormID addon,
		LiveProfileKind kind, std::string_view requestedFamily = {})
	{
		LiveSystem result;
		const auto addonId = hdt::util::UInt32toString(addon);
		for (auto& skeleton : manager.getSkeletons()) {
			if (!skeleton.skeleton)
				continue;
			const auto* owner = skeleton.skeleton->GetUserData();
			if (!owner || owner->formID != actor || skeleton.m_isFirstPerson)
				continue;
			for (auto& armor : skeleton.getArmors()) {
				if (!armor.armorWorn || !armor.hasPhysics() ||
				    std::string_view(armor.armorWorn->name.c_str()).find(addonId) == std::string_view::npos)
					continue;
				const auto family = hdt::SkyrimSystemCreator::liveProfileFamily(armor.physicsFile.first);
				if (family.kind != kind || (!requestedFamily.empty() && family.key != requestedFamily))
					continue;
				if (result.system)
					return { {}, {}, true };
				result = { armor.m_physics, armor.physicsFile.first };
			}
		}
		return result;
	}

	int shapePhysicsLiveVersion(RE::StaticFunctionTag*)
	{
		return 3;
	}

	template <LiveProfileKind Kind>
	RE::BSFixedString getLiveTarget(RE::StaticFunctionTag*, RE::Actor* actor, RE::TESObjectARMA* addon)
	{
		if (!actor || !addon)
			return "";
		auto& manager = *hdt::ActorManager::instance();
		auto guard = manager.lockGuard();
		auto current = findLiveSystem(manager, actor->formID, addon->formID, Kind);
		if (!current.system)
			return "";
		auto simulation = hdt::SkyrimPhysicsWorld::get()->lockSimulation();
		return current.system->liveTarget().c_str();
	}

	template <LiveProfileKind Kind>
	bool blendLiveTarget(RE::StaticFunctionTag*, RE::Actor* actor, RE::TESObjectARMA* addon,
		RE::BSFixedString targetXml, float seconds)
	{
		if (!actor || !addon || !std::isfinite(seconds) || seconds < 0.05f || seconds > 5.f)
			return false;
		const std::string target(targetXml.c_str());
		const auto family = hdt::SkyrimSystemCreator::liveProfileFamily(target);
		const auto* profileName = hdt::liveProfileName(Kind);
		if (family.kind != Kind) {
			logger::warn("[ShapePhysicsLive] Unsupported {} parameter target path {}", profileName, target);
			return false;
		}

		auto& manager = *hdt::ActorManager::instance();
		auto& world = *hdt::SkyrimPhysicsWorld::get();
		LiveSystem original;
		std::string previous;
		{
			auto guard = manager.lockGuard();
			original = findLiveSystem(manager, actor->formID, addon->formID, Kind, family.key);
			if (!original.system) {
				if (original.ambiguous) {
					logger::warn("[ShapePhysicsLive] Multiple attached {} systems match for actor {:08X}, ArmorAddon {:08X}, target {}",
						profileName, actor->formID, addon->formID, target);
				} else {
					logger::warn("[ShapePhysicsLive] No attached {} system matches for actor {:08X}, ArmorAddon {:08X}, target {}",
						profileName, actor->formID, addon->formID, target);
				}
				return false;
			}
			auto simulation = world.lockSimulation();
			previous = original.system->liveTarget();
			if (previous == target)
				return true;
		}

		// The XML is only a coefficient source. No model or Bullet object is
		// created by this parser, and it runs outside the simulation lock.
		auto profile = hdt::SkyrimSystemCreator().readLiveProfile(target, Kind);
		if (!profile) {
			logger::warn("[ShapePhysicsLive] Could not read {} parameter target {}", profileName, target);
			return false;
		}

		auto guard = manager.lockGuard();
		auto current = findLiveSystem(manager, actor->formID, addon->formID, Kind, family.key);
		if (current.system.get() != original.system.get() || current.path != original.path) {
			logger::info("[ShapePhysicsLive] {} attachment changed while reading target {}", profileName, target);
			return false;
		}
		auto simulation = world.lockSimulation();
		if (current.system->liveTarget() != previous)
			return current.system->liveTarget() == target;
		if (!current.system->blendLiveProfile(*profile, target, seconds)) {
			logger::warn("[ShapePhysicsLive] Rejected {} parameter target {} for the attached system", profileName, target);
			return false;
		}
		return true;
	}
}

void hdt::papyrus::RegisterShapePhysicsLive(RE::BSScript::IVirtualMachine* registry)
{
	registry->RegisterFunction("GetVersion", "ShapePhysicsLive", shapePhysicsLiveVersion);
	registry->RegisterFunction("GetTargetGT", "ShapePhysicsLive", getLiveTarget<LiveProfileKind::GT>);
	registry->RegisterFunction("BlendGT", "ShapePhysicsLive", blendLiveTarget<LiveProfileKind::GT>);
	registry->RegisterFunction("GetTarget3BA", "ShapePhysicsLive", getLiveTarget<LiveProfileKind::ThreeBA>);
	registry->RegisterFunction("Blend3BA", "ShapePhysicsLive", blendLiveTarget<LiveProfileKind::ThreeBA>);
}
