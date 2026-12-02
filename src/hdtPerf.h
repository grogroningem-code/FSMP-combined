#pragma once

#include <atomic>
#include <cmath>
#include <cstdint>

// Flobrim perf fork (2026-12-02): CPU savers, each behind a "perf" key in configs.json whose default keeps
// stock behavior. Kept out of the stock classes so no struct layout changes (closed-source plugins and
// Banner Physics read FSMP memory). Measurement plan: docs/research/fsmp-perf-1202/README.md (skyrim-modbuild).
namespace hdt
{
	struct PerfSettings
	{
		int windRayIntervalFrames = 1;
		int reservedThreads = 0;
		float farLodDistance = 0.0f;
		bool farLodSkipCollisions = false;
		int farLodIterations = 0;
		bool fastWindMath = false;
		bool cacheActiveState = false;

		bool operator==(const PerfSettings&) const = default;
	};

	// Written by applyConfig on the game thread; read there and by physics workers (plain values, as the
	// stock world/solver settings are).
	inline PerfSettings g_perf;

	// Bumped whenever a system enters or leaves the physics world (SkinnedMeshWorld add/remove). With
	// cacheActiveState on, updateActiveState() reruns only when this changed.
	inline std::atomic<std::uint32_t> g_systemsGeneration{ 0 };

	// btCollisionObject user index 2 value on bone rigs and mesh bodies of a skeleton marked far
	// (userIndex3 is taken by the seated-hug freeze; Bullet leaves index 2 to the application).
	inline constexpr int kFarLodTag = 0x0FA4;

	// Caps TBB parallelism (game thread included) at max(2, hardware threads - reserved), so physics leaves
	// about reserved + 1 threads to the game. The first call with reserved > 0 takes effect at once (startup or
	// smp reset); later changes need a game restart. Also caps FSMP's parallel XML builds at load.
	void applyThreadReservation(int reserved);

	// Called once per ActorManager frame pass: advances the wind-ray frame counter and prunes old cache rows.
	void perfBeginFrame();

	// Bhaskara-style parabola sine, max error about 0.001 over all x; used by applyWind when fastWindMath is on.
	inline float fastSin(float x)
	{
		constexpr float twoPi = 6.28318530718f;
		constexpr float B = 4.0f / 3.14159265359f;
		constexpr float C = -4.0f / (3.14159265359f * 3.14159265359f);
		x -= twoPi * std::floor(x / twoPi + 0.5f);  // wrap to [-pi, pi]
		const float y = B * x + C * x * std::abs(x);
		return 0.225f * (y * std::abs(y) - y) + y;
	}
}
