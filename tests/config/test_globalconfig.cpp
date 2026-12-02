// Behaviour tests for hdt::parseConfigJson / serializeConfigJson. The parser sits on a trust boundary
// (a user-editable file), so the cases below focus on the failure modes that must never crash or corrupt
// the simulation: malformed input, wrong types, out-of-range numbers, and missing keys all fall back to
// defaults / clamps. Round-trip identity guarantees the menu can save and reload without drift.
#include <doctest/doctest.h>

#include "GlobalConfig.h"
#include "hdtPerf.h"

#include <algorithm>
#include <cmath>

using hdt::GlobalConfig;
using hdt::parseConfigJson;
using hdt::serializeConfigJson;

TEST_CASE("defaults: empty/invalid input yields the default config")
{
	const GlobalConfig def;

	CHECK(parseConfigJson("") == def);
	CHECK(parseConfigJson("not json at all {{{") == def);
	CHECK(parseConfigJson("[]") == def);  // valid JSON, wrong root type
	CHECK(parseConfigJson("\"a string\"") == def);
	CHECK(parseConfigJson("{}") == def);  // object, no sections
}

TEST_CASE("round-trip: serialize then parse is identity for a clamped config")
{
	GlobalConfig c;  // all defaults are already in-range
	c.logLevel = 5;
	c.disableSMPHairWhenWigEquipped = true;
	c.hideSMPHairWhenInvisible = true;  // defaults to false, so flip it to exercise the round-trip
	c.useRealTime = true;
	c.guardDiscontinuities = false;  // defaults to true
	c.teleportSpeedLimit = 900.0f;
	c.teleportTurnLimit = 720.0f;
	c.poseSnapSpeedLimit = 2500.0f;
	c.settleSpeedLimit = 60.0f;
	c.settleTimeLimit = 0.75f;
	c.maximumActiveSkeletons = 42;
	c.budgetMs = 7.5f;
	c.erp = 0.33f;
	c.windEnabled = false;
	c.distanceForMaxWind = 1234.0f;
	c.modsDir = "C:/Mods/staging";
	c.backupNodeByName = { "Virtual Hands", "Virtual Body" };
	c.outputFontScale = 1.4f;
	c.overlayFontScale = 0.8f;

	const GlobalConfig round = parseConfigJson(serializeConfigJson(c));
	CHECK(round == c);
}

TEST_CASE("missing keys keep their defaults")
{
	// Only logLevel is supplied; every other field must stay at its default.
	const GlobalConfig c = parseConfigJson(R"({"smp":{"logLevel":2}})");
	const GlobalConfig def;

	CHECK(c.logLevel == 2);
	CHECK(c.hideSMPHairWhenInvisible == def.hideSMPHairWhenInvisible);
	CHECK(c.numIterations == def.numIterations);
	CHECK(c.windStrength == doctest::Approx(def.windStrength));
}

TEST_CASE("out-of-range numbers are clamped, not rejected")
{
	const GlobalConfig c = parseConfigJson(R"({
		"outputFontScale": 99.0, "overlayFontScale": 0.01,
		"smp": { "logLevel": 99, "budgetMs": 999.0, "sampleSize": 0, "minScreenSizePercent": -5, "rotationSpeedLimit": 999.0, "unclampedResetAngle": -30.0, "minCullingDistance": 99999.0, "maximumActiveSkeletons": 9999 },
		"solver": { "numIterations": 1, "erp": 5.0, "min-fps": 5000, "maxSubSteps": 0 },
		"wind": { "windStrength": -10.0, "distanceForMaxWind": 99999.0 }
	})");

	CHECK(c.logLevel == 5);                                                    // [0,5]
	CHECK(c.budgetMs == doctest::Approx(20.0f));                               // [0.1,20]
	CHECK(c.sampleSize == 1);                                                  // [1,50]
	CHECK(c.minScreenSizePercent == doctest::Approx(0.0f));                    // [0,100]
	CHECK(c.numIterations == 4);                                               // [4,128]
	CHECK(c.erp == doctest::Approx(1.0f));                                     // [0.01,1.0]
	CHECK(c.minFps == 300);                                                    // [1,300]
	CHECK(c.maxSubSteps == 1);                                                 // [1,60]
	CHECK(c.windStrength == doctest::Approx(0.0f));                            // [0,1000]
	CHECK(c.distanceForMaxWind == doctest::Approx(10000.0f));                  // [0,10000]
	CHECK(c.rotationSpeedLimit == doctest::Approx(100.0f));                    // [0,100]
	CHECK(c.unclampedResetAngle == doctest::Approx(0.0f));                     // [0,360]
	CHECK(c.minCullingDistance == doctest::Approx(10000.0f));                  // [0,10000]
	CHECK(c.maximumActiveSkeletons == 200);                                    // [0,200]
	CHECK(c.outputFontScale == doctest::Approx(GlobalConfig::maxFontScale));   // [0.6,2.0]
	CHECK(c.overlayFontScale == doctest::Approx(GlobalConfig::minFontScale));  // [0.6,2.0]
}

TEST_CASE("wrong-typed fields fall back to defaults")
{
	const GlobalConfig def;
	// numbers given as strings, bool given as number, string given as bool, array given as object.
	const GlobalConfig c = parseConfigJson(R"({
		"smp": { "logLevel": "high", "clampRotations": 1, "backupNodeByName": {} },
		"validation": { "mods-dir": true }
	})");

	CHECK(c.logLevel == def.logLevel);
	CHECK(c.clampRotations == def.clampRotations);
	CHECK(c.backupNodeByName.empty());
	CHECK(c.modsDir.empty());
}

TEST_CASE("string arrays drop non-string elements")
{
	const GlobalConfig c = parseConfigJson(R"({"smp":{"backupNodeByName":["A", 3, "B", null, "C"]}})");
	CHECK(c.backupNodeByName == std::vector<std::string>{ "A", "B", "C" });
}

TEST_CASE("unknown keys are ignored without affecting known ones")
{
	const GlobalConfig c = parseConfigJson(R"({
		"smp": { "logLevel": 4, "someRemovedField": true, "someFutureField": 123 },
		"totallyUnknownSection": { "x": 1 }
	})");
	CHECK(c.logLevel == 4);
}

TEST_CASE("layering: a user layer overrides base for present keys, keeps base otherwise")
{
	// base stands in for the shipped configs.json defaults.
	GlobalConfig base;
	base.logLevel = 3;
	base.windStrength = 7.0f;
	base.modsDir = "C:/base";

	// The user layer (userConfigs.json) sets only logLevel and mods-dir.
	const GlobalConfig layered =
		parseConfigJson(R"({"smp":{"logLevel":1},"validation":{"mods-dir":"C:/user"}})", base);

	CHECK(layered.logLevel == 1);                          // overridden by the user layer
	CHECK(layered.modsDir == "C:/user");                   // overridden by the user layer
	CHECK(layered.windStrength == doctest::Approx(7.0f));  // untouched -> keeps the base (shipped) value
}

TEST_CASE("layering: an empty or invalid user layer leaves base unchanged")
{
	GlobalConfig base;
	base.numIterations = 42;
	base.useRealTime = true;
	CHECK(parseConfigJson("", base) == base);
	CHECK(parseConfigJson("not json", base) == base);
}

TEST_CASE("equality distinguishes differing configs (Presets highlight)")
{
	GlobalConfig a;
	GlobalConfig b;
	CHECK(a == b);
	b.windStrength = a.windStrength + 1.0f;
	CHECK_FALSE(a == b);
}

TEST_CASE("actorVisibilityMode defaults to 0, round-trips, and is clamped to [0,2]")
{
	CHECK(GlobalConfig{}.actorVisibilityMode == 0);
	CHECK(parseConfigJson(R"({ "smp": { "actorVisibilityMode": 2 } })").actorVisibilityMode == 2);
	CHECK(parseConfigJson(R"({ "smp": { "actorVisibilityMode": 7 } })").actorVisibilityMode == 2);
	CHECK(parseConfigJson(R"({ "smp": { "actorVisibilityMode": -1 } })").actorVisibilityMode == 0);
}

TEST_CASE("cullNonActorSkeletons defaults to 0, round-trips, and is clamped to [0,1]")
{
	CHECK(GlobalConfig{}.cullNonActorSkeletons == 0);
	CHECK(parseConfigJson(R"({ "smp": { "cullNonActorSkeletons": 1 } })").cullNonActorSkeletons == 1);
	CHECK(parseConfigJson(R"({ "smp": { "cullNonActorSkeletons": 7 } })").cullNonActorSkeletons == 1);
	CHECK(parseConfigJson(R"({ "smp": { "cullNonActorSkeletons": -1 } })").cullNonActorSkeletons == 0);
}

TEST_CASE("perf section: stock defaults, round-trip, clamps")
{
	const GlobalConfig def;
	CHECK(def.perf.windRayIntervalFrames == 1);
	CHECK(def.perf.reservedThreads == 0);
	CHECK(def.perf.farLodDistance == doctest::Approx(0.0f));
	CHECK_FALSE(def.perf.farLodSkipCollisions);
	CHECK(def.perf.farLodIterations == 0);
	CHECK_FALSE(def.perf.fastWindMath);
	CHECK_FALSE(def.perf.cacheActiveState);

	GlobalConfig c;
	c.perf.windRayIntervalFrames = 8;
	c.perf.reservedThreads = 2;
	c.perf.farLodDistance = 2500.0f;
	c.perf.farLodSkipCollisions = true;
	c.perf.farLodIterations = 4;
	c.perf.fastWindMath = true;
	c.perf.cacheActiveState = true;
	CHECK(parseConfigJson(serializeConfigJson(c)) == c);

	const auto k = parseConfigJson(R"({ "perf": { "windRayIntervalFrames": 0, "reservedThreads": 99,
		"farLodDistance": -5.0, "farLodIterations": 500 } })");
	CHECK(k.perf.windRayIntervalFrames == 1);
	CHECK(k.perf.reservedThreads == 64);
	CHECK(k.perf.farLodDistance == doctest::Approx(0.0f));
	CHECK(k.perf.farLodIterations == 128);
	CHECK(parseConfigJson(R"({ "perf": { "farLodIterations": 2 } })").perf.farLodIterations == 4);

	// Presets carry no perf section: the menu keeps the live perf keys when applying one (FSMPMenu.cpp).
	CHECK(parseConfigJson(R"({ "solver": { "numIterations": 8 } })").perf == hdt::PerfSettings{});
}

TEST_CASE("fastSin stays within 0.0015 of std::sin")
{
	float worst = 0.0f;
	for (float x = -60.0f; x <= 60.0f; x += 0.001f)
		worst = std::max(worst, std::abs(hdt::fastSin(x) - std::sin(x)));
	CHECK(worst < 0.0015f);
}
