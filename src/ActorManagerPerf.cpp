// Flobrim perf fork (see hdtPerf.h): ActorManager's per-skeleton wind-shelter ray, with an optional
// every-N-frames cache, and the far-distance LOD marking. Split out of ActorManager.cpp, which is over the
// repository's file-size limit.
#include "ActorManager.h"

#include "hdtPerf.h"
#include "hdtSkyrimPhysicsWorld.h"

#include <tbb/global_control.h>
#include <tbb/info.h>

namespace hdt
{
	typedef RE::NiAVObject* (*_Actor_CalculateLOS)(RE::Actor* aActor, RE::NiPoint3* aTargetPosition, RE::NiPoint3* aRayHitPosition, float aViewCone);
	extern REL::Relocation<_Actor_CalculateLOS> Actor_CalculateLOS;  // defined in ActorManager.cpp

	namespace
	{
		// Last wind-shelter result per skeleton node. Only touched under ActorManager::m_lock, like m_skeletons.
		struct WindRay
		{
			std::uint32_t next = 0;  // frame of the next ray cast
			std::uint32_t seen = 0;  // last frame the skeleton asked (for pruning)
			const void* owner = nullptr;  // a new skeleton at a freed node's address must not inherit its row
			float target = 1.0f;     // cached target wind factor
		};
		std::unordered_map<const RE::NiNode*, WindRay> g_windRays;
		std::uint32_t g_frame = 0;
		constexpr std::uint32_t kForgetFrames = 600;

		// Never deleted: with TBB linked statically, a destructor at process exit could run after TBB's own.
		tbb::global_control* g_threadCap = nullptr;
		int g_appliedReserve = 0;
	}

	void perfBeginFrame()
	{
		if (++g_frame % kForgetFrames == 0)
			std::erase_if(g_windRays, [](const auto& e) { return g_frame - e.second.seen > kForgetFrames; });
	}

	void applyThreadReservation(int reserved)
	{
		if (g_threadCap || reserved <= 0) {
			if (reserved != g_appliedReserve)
				logger::info("perf: reservedThreads {} takes effect after a game restart (running with {})", reserved, g_appliedReserve);
			return;
		}
		const int total = tbb::info::default_concurrency();
		const int cap = std::max(2, total - reserved);  // 2 = the game thread plus at least one physics worker
		g_threadCap = new tbb::global_control(tbb::global_control::max_allowed_parallelism, cap);
		g_appliedReserve = reserved;
		logger::info("perf: physics parallelism capped at {} of {} hardware threads", cap, total);
	}

	void ActorManager::updateSkeletonWind(Skeleton& i, const RE::NiPoint3& wind)
	{
		const auto owner = skyrim_cast<RE::Actor*>(i.skeletonOwner.get());
		if (!owner) {
			logger::debug("{} is active skeleton, but failed to cast to Actor, no wind obstruction check possible.", i.name());
			return;
		}
		const auto world = SkyrimPhysicsWorld::get();
		const auto interval = static_cast<std::uint32_t>(g_perf.windRayIntervalFrames);

		// interval 1 = stock: no cache row, the ray is cast every frame.
		WindRay* row = nullptr;
		bool castNow = true;
		if (interval > 1) {
			auto [it, added] = g_windRays.try_emplace(i.skeleton.get());
			row = &it->second;
			if (!added && row->owner != owner)
				*row = {}, added = true;
			row->owner = owner;
			row->seen = g_frame;
			castNow = added || static_cast<std::int32_t>(g_frame - row->next) >= 0;
			if (castNow)  // first cast is immediate; the one after it is staggered by node address, so a crowd
						  // that appears together does not keep casting on the same frame
				row->next = g_frame + (added ? 1 + static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(it->first) >> 4) % interval : interval);
		}

		float targetWindFactor = row ? row->target : 1.0f;
		float dist = 0.0f;
		RE::NiAVObject* object = nullptr;
		if (castNow) {
			// Get the wind direction pointing TOWARDS the source of the wind, normalized for accurate math.
			auto reverseWindDir = wind * -1.0f;
			reverseWindDir.Unitize();

			// We project the ray forward by m_distanceForMaxWind. If possible, use the head for the origin:
			// hair is more likely to be affected, and it is more accurate in animations/height of the actor.
			RE::NiPoint3 origin;
			if (auto headNode = owner->GetNodeByName("NPC Head [Head]")) {
				origin = headNode->world.translate;
			} else {
				origin = owner->data.location;
				origin.z += 100.0f;  // Offset by 100 units so at least it's not their feet
			}

			RE::NiPoint3 targetPos = origin + reverseWindDir * world->m_distanceForMaxWind;
			RE::NiPoint3 hitLocation;
			object = Actor_CalculateLOS(owner, &targetPos, &hitLocation, std::numbers::pi_v<float> * 2.f);

			targetWindFactor = 1.0f;
			if (object) {
				auto diff = owner->data.location - hitLocation;
				diff.z = 0;  // remove z component difference
				dist = diff.Length();
				// windfactor = 0 when dist <= m_distanceForNoWind, = 1 when dist >= m_distanceForMaxWind, and is linear with dist between these 2 values.
				targetWindFactor = std::clamp((dist - world->m_distanceForNoWind) / (world->m_distanceForMaxWind - world->m_distanceForNoWind), 0.f, 1.f);
			}
			if (row)
				row->target = targetWindFactor;
		}

		if (const float current = i.getWindFactor(); !btFuzzyZero(targetWindFactor - current)) {
			const float next = std::lerp(current, targetWindFactor, 0.05f);
			const float newWindFactor = std::abs(targetWindFactor - next) < 0.01f ? targetWindFactor : next;

			if (object) {
				logger::debug("{} blocked by {} with distance {:.2f}; setting windFactor {:.2f}.", i.name(), object->name, dist, newWindFactor);
			}

			i.updateWindFactor(newWindFactor);
		}
	}

	void ActorManager::markDistanceLod(Skeleton& skel)
	{
		// Far = an actor (not the player, not a banner or other non-actor) beyond perf.farLodDistance. Off (0) =
		// no work and no writes; old tags may stay, but every reader ignores them while the distance is 0.
		const float d = g_perf.farLodDistance;
		if (d <= 0.0f)
			return;
		const bool farActor = !skel.isPlayerCharacter() && skyrim_cast<RE::Actor*>(skel.skeletonOwner.get());
		const float dist2 = skel.m_distanceFromCamera2;

		const auto mark = [farActor, dist2, d](PhysicsItem& item) {
			auto* system = item.m_physics.get();
			if (!system)
				return;
			auto& bones = system->getBones();
			const auto& meshes = system->meshes();
			// 10% margin: a far system turns near only inside 0.9 * d, so it does not flip every frame at d.
			const bool wasFar = !bones.empty() && bones[0]->m_rig.getUserIndex2() == kFarLodTag;
			const float edge = wasFar ? 0.9f * d : d;
			const int tag = farActor && dist2 > edge * edge ? kFarLodTag : -1;  // -1 is Bullet's default user index
			const bool bonesDone = bones.empty() || bones[0]->m_rig.getUserIndex2() == tag;
			const bool meshesDone = meshes.empty() || !meshes[0] || meshes[0]->getUserIndex2() == tag;
			if (bonesDone && meshesDone)
				return;  // unchanged since last frame
			for (auto& bone : bones)
				bone->m_rig.setUserIndex2(tag);
			for (auto& body : meshes)
				if (body)
					body->setUserIndex2(tag);
		};
		for (auto& armor : skel.getArmors())
			mark(armor);
		for (auto& part : skel.head.headParts)
			mark(part);
	}
}
