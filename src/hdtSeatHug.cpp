#include "hdtSeatHug.h"

#include "ActorManager.h"
#include "DynamicHDT.h"
#include "hdtSkinnedMesh/hdtGeneric6DofConstraint.h"
#include "hdtSkyrimPhysicsWorld.h"
#include "hdtSkyrimSystem.h"

#include <algorithm>
#include <cctype>
#include <cfloat>
#include <cstring>
#include <functional>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace hdt::seathug
{
	namespace
	{
		struct ItemResult
		{
			std::uint32_t constraints = 0;
			std::string report;
		};

		struct ActorState
		{
			bool on = false;
			world::HugParams params;
			std::unordered_set<std::string> skip;  // lower-case physics paths left alone (seat-swapped or ignored)
			std::unordered_map<std::string, ItemResult> built;  // physics path -> last build result while on
			std::vector<RE::BSTSmartPointer<Generic6DofConstraint>> constraints;  // hug constraints built while on
		};

		std::mutex g_lock;
		std::unordered_map<std::uint32_t, ActorState> g_actors;

		// per-outfit parameter overrides, keyed by lower-case physics XML path (IWorldCollision v5)
		std::unordered_map<std::string, world::HugParams> g_overrides;

		std::string lower(std::string s)
		{
			for (auto& ch : s)
				ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
			return s;
		}

		// physics paths that got 0 hug constraints with g_noHugParams: not rebuilt again while those params stay
		std::unordered_set<std::string> g_noHug;
		world::HugParams g_noHugParams;

		bool sameParams(const world::HugParams& a, const world::HugParams& b)
		{
			return a.tMin == b.tMin && a.tMax == b.tMax && a.maxDist == b.maxDist && a.linearLimit == b.linearLimit &&
			       a.angularLimit == b.angularLimit && a.linearStiffness == b.linearStiffness && a.angularStiffness == b.angularStiffness &&
			       a.damping == b.damping && a.backLift == b.backLift && a.pull == b.pull && a.surface == b.surface && a.debug == b.debug &&
			       a.shinMax == b.shinMax && a.shinSurface == b.shinSurface && a.pullFraction == b.pullFraction && a.kneeT == b.kneeT && a.centerBand == b.centerBand && a.pullMode == b.pullMode &&
			       a.frontArc == b.frontArc && a.centerBlend == b.centerBlend && a.longSkirt == b.longSkirt &&
			       a.relaxStiffness == b.relaxStiffness && a.relaxAngle == b.relaxAngle && a.groundOff == b.groundOff;
		}

		// Rebuilds the actor's SMP armor items whose current physics path passes `want`, keeping poses.
		// Same procedure as DynamicHDT.SwapPhysicsFile without the path change.
		// keepUnhugged (Settle 1.1.4): when turning the hug on, an item whose new system got no hug constraints
		// (capes, cloaks, long skirts, anything the hug skips) keeps its ORIGINAL system untouched: rebuilding
		// such items while the actor sits could leave them stretched (a guard's cape pulled into a long band).
		// prevHugged (combined build): items hugged before this call. Their old system carries leg ties, so it is
		// never kept; a params update that leaves such an item unhugged adopts the new, plain build instead.
		std::uint32_t rebuild(std::uint32_t formID, const std::function<bool(const std::string&)>& want, std::vector<std::string>& rebuilt, bool keepUnhugged,
			const std::unordered_set<std::string>& prevHugged)
		{
			const auto& AM = hdt::ActorManager::instance();
			auto guard = AM->lockGuard();
			std::uint32_t n = 0;
			for (auto& skeleton : AM->getSkeletons()) {
				if (!skeleton.skeleton)
					continue;
				auto owner = skeleton.skeleton->GetUserData();
				if (!owner || owner->formID != formID)
					continue;
				for (auto& armor : skeleton.getArmors()) {
					if (!armor.hasPhysics())
						continue;
					const std::string path = armor.physicsFile.first;
					if (path.empty() || !want(path))
						continue;

					const bool wasActive = armor.state() == hdt::ActorManager::ItemState::e_Active;
					RE::BSTSmartPointer<SkyrimSystem> oldSystem = armor.m_physics;
					armor.clearPhysics();

					auto renameMap = armor.renameMap;
					auto system = SkyrimSystemCreator().createOrUpdateSystem(skeleton.npc.get(), armor.armorWorn.get(), &armor.physicsFile, std::move(renameMap), oldSystem.get());
					if (system && oldSystem && keepUnhugged && !prevHugged.contains(path)) {
						bool hugged = false;
						{
							std::lock_guard l(g_lock);
							auto it = g_actors.find(formID);
							if (it != g_actors.end()) {
								auto b = it->second.built.find(path);
								hugged = b != it->second.built.end() && b->second.constraints > 0;
								if (!hugged && b != it->second.built.end())
									b->second.report += " (original physics kept)";
							}
						}
						if (!hugged)
							system = nullptr;  // discard the new system, put the old one back below
					}
					if (!system && oldSystem && keepUnhugged) {
						oldSystem->block_resetting = true;
						armor.setPhysics(oldSystem, wasActive);
						oldSystem->block_resetting = false;
						if (prevHugged.contains(path)) {
							// the rebuild failed and the old system still carries leg ties: mark the path hugged so
							// turning the hug off rebuilds it plain
							std::lock_guard l(g_lock);
							auto it = g_actors.find(formID);
							if (it != g_actors.end()) {
								auto& r = it->second.built[path];
								if (r.constraints == 0)
									r = ItemResult{ 1, "rebuild failed, previous hug kept" };
							}
						}
					} else if (system) {
						system->block_resetting = true;
						if (oldSystem)
							hdt::util::transferCurrentPosesBetweenSystems(oldSystem.get(), system.get());
						armor.setPhysics(system, wasActive);
						system->block_resetting = false;
					}
					rebuilt.push_back(path);
					++n;
				}
			}
			return n;
		}
	}

	bool lookup(std::uint32_t actorFormID, const std::string& path, world::HugParams& out)
	{
		std::lock_guard l(g_lock);
		auto it = g_actors.find(actorFormID);
		if (it == g_actors.end() || !it->second.on || it->second.skip.contains(lower(path)))
			return false;
		out = it->second.params;
		if (auto o = g_overrides.find(lower(path)); o != g_overrides.end()) {
			auto log = out.log;
			out = o->second;
			out.log = log;  // keep the caller's log sink
		}
		return true;
	}

	void noteBuilt(std::uint32_t actorFormID, const std::string& path, std::uint32_t constraints, std::string report)
	{
		std::lock_guard l(g_lock);
		auto it = g_actors.find(actorFormID);
		if (it == g_actors.end() || !it->second.on)
			return;
		if (!constraints && sameParams(it->second.params, g_noHugParams))
			g_noHug.insert(path);
		it->second.built[path] = { constraints, std::move(report) };
	}

	void setOverride(const char* path, const world::HugParams* params)
	{
		if (!path || !*path)
			return;
		std::lock_guard l(g_lock);
		if (params) {
			world::HugParams p{};
			std::memcpy(&p, params, std::min<std::size_t>(sizeof(world::HugParams), params->size ? params->size : sizeof(world::HugParams)));
			p.size = sizeof(world::HugParams);
			g_overrides[lower(path)] = p;
		} else {
			g_overrides.erase(lower(path));
		}
		g_noHug.clear();
	}

	void clearOverrides()
	{
		std::lock_guard l(g_lock);
		g_overrides.clear();
		g_noHug.clear();
	}

	void noteConstraint(std::uint32_t actorFormID, const RE::BSTSmartPointer<Generic6DofConstraint>& constraint)
	{
		std::lock_guard l(g_lock);
		auto it = g_actors.find(actorFormID);
		if (it != g_actors.end() && it->second.on)
			it->second.constraints.push_back(constraint);
	}

	std::uint32_t freeze(std::uint32_t actorFormID)
	{
		auto world = SkyrimPhysicsWorld::get();
		if (!world)
			return 0;
		// The stored constraints hold raw bone pointers. If an item's system was rebuilt or removed since hug-on
		// (re-equip, cell change), its bones are gone, so only constraints still listed in a system the actor
		// currently owns are used. The ActorManager lock keeps those systems alive until the loop ends
		// (lock order as elsewhere: ActorManager, then g_lock or the simulation lock).
		const auto& AM = hdt::ActorManager::instance();
		auto guard = AM->lockGuard();
		std::unordered_set<const BoneScaleConstraint*> live;
		auto addLive = [&](const RE::BSTSmartPointer<SkyrimSystem>& system) {
			if (system)
				for (auto& c : system->getConstraints())
					live.insert(c.get());
		};
		for (auto& skeleton : AM->getSkeletons()) {
			if (!skeleton.skeleton)
				continue;
			auto owner = skeleton.skeleton->GetUserData();
			if (!owner || owner->formID != actorFormID)
				continue;
			for (auto& armor : skeleton.getArmors())
				addLive(armor.m_physics);
			for (auto& part : skeleton.head.headParts)
				addLive(part.m_physics);
		}
		std::vector<RE::BSTSmartPointer<Generic6DofConstraint>> list;
		{
			std::lock_guard l(g_lock);
			auto it = g_actors.find(actorFormID);
			if (it == g_actors.end() || !it->second.on)
				return 0;
			std::erase_if(it->second.constraints, [&](const auto& c) { return !c || !live.contains(c.get()); });  // drop stale ones
			list = it->second.constraints;
		}
		auto simLock = world->lockSimulation();  // no physics step while frames change
		std::uint32_t n = 0;
		for (auto& c : list) {
			if (!c->m_boneA || !c->m_boneB)
				continue;
			// Re-anchor at the current relative pose (cloth rig A vs leg rig B), then lock all six axes:
			// the cloth bone stays exactly where it settled relative to the leg and stops moving on its own.
			// Use the rigid bodies' world transforms: outside a step both are in true world space.
			// (m_currentTransform is NOT safe here: the leg's is refreshed by readTransform in world space
			// while the cloth's still holds the last step's translation-offset space -> huge bogus offset.)
			const btTransform& rigA = c->m_boneA->m_rig.getWorldTransform();
			const btTransform& rigB = c->m_boneB->m_rig.getWorldTransform();
			c->setFrames(btTransform::getIdentity(), rigB.inverse() * rigA);
			const btVector3 zero(0, 0, 0);
			c->setLinearLowerLimit(zero);
			c->setLinearUpperLimit(zero);
			c->setAngularLowerLimit(zero);
			c->setAngularUpperLimit(zero);
			for (int i = 0; i < 6; ++i)
				c->setEquilibriumPoint(i, 0.f);
			// the seat/horse collider stops pushing the locked cloth bone (a contact against a lock only shakes it)
			if (!c->m_boneA->m_rig.isStaticOrKinematicObject())
				c->m_boneA->m_rig.setUserIndex3(kHugFrozenBone);
			if (!c->m_boneB->m_rig.isStaticOrKinematicObject())
				c->m_boneB->m_rig.setUserIndex3(kHugFrozenBone);
			++n;
		}
		return n;
	}

	std::uint32_t set(std::uint32_t actorFormID, const world::HugParams* params, const char* const* skipPaths, std::uint32_t skipCount)
	{
		if (!actorFormID)
			return 0;

		void (*log)(const char*) = nullptr;
		std::function<bool(const std::string&)> want;
		std::unordered_set<std::string> prevHugged;  // hugged before a params update: always rebuilt, never kept

		{
			std::lock_guard l(g_lock);
			auto& st = g_actors[actorFormID];
			if (params) {
				st.on = true;
				st.params = world::HugParams{};
				// copy only the part of the caller's struct both sides know
				std::memcpy(&st.params, params, std::min<std::size_t>(sizeof(world::HugParams), params->size ? params->size : sizeof(world::HugParams)));
				st.params.size = sizeof(world::HugParams);
				st.skip.clear();
				for (std::uint32_t i = 0; skipPaths && i < skipCount; ++i)
					if (skipPaths[i])
						st.skip.insert(lower(skipPaths[i]));
				for (auto& [p, r] : st.built)
					if (r.constraints)
						prevHugged.insert(p);
				st.built.clear();
				st.constraints.clear();
				log = st.params.log;
				if (!sameParams(st.params, g_noHugParams)) {
					g_noHug.clear();
					g_noHugParams = st.params;
				}
				auto skip = st.skip;
				auto noHug = g_noHug;
				// a previously hugged item is rebuilt even if it is now skipped, so its leg ties go away
				want = [skip, noHug, prevHugged](const std::string& p) { return prevHugged.contains(p) || (!skip.contains(lower(p)) && !noHug.contains(p)); };
			} else {
				if (!st.on) {
					g_actors.erase(actorFormID);
					return 0;
				}
				std::unordered_set<std::string> hugged;
				for (auto& [p, r] : st.built)
					if (r.constraints)
						hugged.insert(p);
				log = st.params.log;
				g_actors.erase(actorFormID);  // off before rebuilding, so the rebuild has no hug
				want = [hugged](const std::string& p) { return hugged.contains(p); };
			}
		}

		std::vector<std::string> rebuilt;
		rebuild(actorFormID, want, rebuilt, params != nullptr, prevHugged);

		std::uint32_t total = 0;
		std::lock_guard l(g_lock);
		auto it = g_actors.find(actorFormID);
		for (const auto& path : rebuilt) {
			std::string line;
			if (it != g_actors.end()) {
				auto b = it->second.built.find(path);
				if (b != it->second.built.end()) {
					total += b->second.constraints;
					line = fmt::format("hug {:08X} '{}': {}", actorFormID, path, b->second.report);
				} else {
					line = fmt::format("hug {:08X} '{}': rebuilt, no hug (build failed?)", actorFormID, path);
				}
			} else {
				line = fmt::format("hug {:08X} '{}': hug removed", actorFormID, path);
			}
			if (log)
				log(line.c_str());
		}
		return total;
	}
}
