#pragma once

#include "hdtPerf.h"

#include <BulletDynamics/Dynamics/btDiscreteDynamicsWorldMt.h>
#include <algorithm>

namespace hdt
{
	// Perf fork: the stock solver pool, except that an island made only of far-LOD bones (tagged by
	// ActorManager::markDistanceLod) is solved with perf.farLodIterations instead of solver.numIterations.
	// A batch that mixes far and near bones keeps the full count. farLodIterations 0 = stock.
	class FarLodSolverPool : public btConstraintSolverPoolMt
	{
	public:
		using btConstraintSolverPoolMt::btConstraintSolverPoolMt;

		btScalar solveGroup(btCollisionObject** bodies, int numBodies, btPersistentManifold** manifolds, int numManifolds,
			btTypedConstraint** constraints, int numConstraints, const btContactSolverInfo& info, btIDebugDraw* debugDrawer,
			btDispatcher* dispatcher) override
		{
			const int farIterations = g_perf.farLodDistance > 0.0f ? g_perf.farLodIterations : 0;  // tags go stale when off
			// Only ever fewer passes than near islands get: a larger value would make far actors cost more.
			const bool allFar = farIterations > 0 && farIterations < info.m_numIterations && numBodies > 0 &&
			                    std::all_of(bodies, bodies + numBodies, [](const btCollisionObject* b) { return b->getUserIndex2() == kFarLodTag; });
			if (!allFar)
				return btConstraintSolverPoolMt::solveGroup(bodies, numBodies, manifolds, numManifolds, constraints, numConstraints, info, debugDrawer, dispatcher);

			btContactSolverInfo farInfo = info;
			farInfo.m_numIterations = farIterations;
			return btConstraintSolverPoolMt::solveGroup(bodies, numBodies, manifolds, numManifolds, constraints, numConstraints, farInfo, debugDrawer, dispatcher);
		}
	};
}
