// SPDX-FileCopyrightText: 2026 Ivar Härnqvist
// SPDX-License-Identifier: MIT

#include <GREM/aliases.hpp>
#include <GREM/core/data/ArrayList.hpp>
#include <GREM/execution/Task.hpp>

#include "../../System.hpp"
#include "../../game_components.hpp"

class DestroyCountdownSystem final : public System { // NOLINT(misc-use-internal-linkage)
public:
	void addRequiredResources(ResourceRegistry& resources, Audio*, Graphics*, exec::Task::ParallelCount) override {
		resources.addSharedResource<ExpiredEntities>();
	}

	void removeResources(ResourceRegistry& resources, Audio*, Graphics*) noexcept override {
		resources.removeResource<ExpiredEntities>();
	}

	void scheduleTick(Scheduler& scheduler, const ResourceRegistry&, exec::Task::ParallelCount) override {
		scheduler.addTask<destroyExpiredEntities>("Destroy expired entities");
	}

private:
	struct ExpiredEntities : ArrayList<EntityID> {};

	static void destroyExpiredEntities(EntityRegistry& entities, ExpiredEntities& expiredEntities, TickIndex tickIndex) {
		expiredEntities.clear();

		for (auto&& [entityID, destroyCountdown] : entities.getEntities<DestroyCountdown>()) {
			if (tickIndex >= destroyCountdown.destroyOnTickIndex) {
				expiredEntities.push_back(entityID); // Defer destruction to avoid iterator invalidation.
			}
		}

		for (const EntityID entityID : expiredEntities) {
			entities.destroyEntity(entityID);
		}
	}
};

#ifdef GREM_SHARED_LIBRARY
extern "C" GREM_EXPORT System* ExampleFPS_createDestroyCountdownSystem() { // NOLINT(misc-use-internal-linkage)
	return new DestroyCountdownSystem{};                                   // NOLINT(cppcoreguidelines-owning-memory)
}
#endif
