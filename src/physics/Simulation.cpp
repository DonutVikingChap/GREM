// SPDX-FileCopyrightText: 2026 Ivar Härnqvist
// SPDX-License-Identifier: MIT

#include <GREM/build_config.hpp>

#include <GREM/core/algorithms.hpp>
#include <GREM/core/assertions.hpp>
#include <GREM/core/attributes.hpp>
#include <GREM/core/data/Color.hpp>
#include <GREM/core/data/Optional.hpp>
#include <GREM/core/data/Pair.hpp>
#include <GREM/core/data/Span.hpp>
#include <GREM/core/data/String.hpp>
#include <GREM/core/formatting.hpp>
#include <GREM/core/fundamentals.hpp>
#include <GREM/execution/EntityRegistry.hpp>
#include <GREM/execution/Executor.hpp>
#include <GREM/execution/ResourceRegistry.hpp>
#include <GREM/execution/Scheduler.hpp>
#include <GREM/physics/Broadphase.hpp>
#include <GREM/physics/EntityID.hpp>
#include <GREM/physics/Simulation.hpp>
#include <GREM/physics/collision.hpp>
#include <GREM/physics/joints.hpp>
#include <GREM/physics/objects.hpp>
#include <GREM/physics/quantities.hpp>

#include "simulation_tasks.hpp"

#include <utility> // std::move

#ifdef GREM_PHYSICS_USE_DEBUG_VISUALIZATION
#include <GREM/physics/DebugVisualization.hpp>
#endif

namespace grem::physics {

template <size_t N>
void Simulation<N>::addRequiredResources(ResourceRegistry<N>& resources, const SimulationOptions<N>& options) {
	resources.template getResource<SimulationOptions<N>>() = options;
	resources.template getResource<CollisionEvents<N>>().clear();
	resources.template getResource<SeparationEvents<N>>().clear();
	resources.template getResource<Broadphase<N>>() = {};
	resources.template getResource<Contacts<N>>().clear();
	resources.template addResourceIfMissing<detail::ActiveContactList>();
	resources.template addResourceIfMissing<detail::ContactColorGraph<N>>();
	resources.template addResourceIfMissing<detail::ContactColorOverflow>();
	resources.template addResourceIfMissing<detail::ContactManifoldInvalidation<N>>();
}

template <size_t N>
void Simulation<N>::removeResources(ResourceRegistry<N>& resources) noexcept {
	resources.template getResource<SimulationOptions<N>>() = {};
	resources.template getResource<CollisionEvents<N>>().clear();
	resources.template getResource<SeparationEvents<N>>().clear();
	resources.template getResource<Broadphase<N>>() = {};
	resources.template getResource<Contacts<N>>().clear();
	resources.template removeResource<detail::ActiveContactList>();
	resources.template removeResource<detail::ContactColorGraph<N>>();
	resources.template removeResource<detail::ContactColorOverflow>();
	resources.template removeResource<detail::ContactManifoldInvalidation<N>>();
}

template <size_t N>
void Simulation<N>::addObjectComponents(EntityRegistry<N>& entities, const ResourceRegistry<N>& resources, EntityID entityID,
	ObjectOptions<N>&& options) { // NOLINT(cppcoreguidelines-rvalue-reference-param-not-moved)
	entities.template addComponentIfMissing<Force<N>>(entityID, Force<N>{});
	entities.template addComponentIfMissing<Torque<N>>(entityID, Torque<N>{});
	entities.template addComponentIfMissing<Position<N>>(entityID, options.position);
	entities.template addComponentIfMissing<Orientation<N>>(entityID, options.orientation);
	entities.template addComponentIfMissing<Scale<N>>(entityID, options.scale);
	entities.template addComponentIfMissing<LinearVelocity<N>>(entityID, options.linearVelocity);
	entities.template addComponentIfMissing<AngularVelocity<N>>(entityID, options.angularVelocity);
	entities.template addComponentIfMissing<LinearAcceleration<N>>(entityID, options.gravityAcceleration);
	entities.template addComponentIfMissing<FluidDensity>(entityID, options.surroundingFluidDensity);
	entities.template addComponentIfMissing<CenterOfBuoyancy<N>>(entityID, options.centerOfBuoyancy);
	entities.template addComponentIfMissing<Collider<N>>(entityID, std::move(options.collider));
	if (Volume* const volume = entities.template addComponentIfMissing<Volume>(entityID, Volume{})) {
		*volume = entities.template getComponent<Collider<N>>(entityID).shape.calculateVolume();
	}
	Mass mass{};
	if (const InverseMass* const inverseMass = entities.template findComponent<InverseMass>(entityID)) {
		mass = calculateMass(*inverseMass);
	} else {
		mass = options.mass;
	}
	if (mass <= 0) {
		mass = entities.template getComponent<Volume>(entityID) * (Scalar{0.5} * GRAMS_PER_CUBIC_CENTIMETER);
		if (mass <= 0) {
			mass = Mass::INF;
		}
	}
	entities.template addOrAssignComponent<InverseMass>(entityID, calculateInverseMass(mass));
	PrincipalMomentsOfInertia<N> principalMomentsOfInertia{};
	if (const InversePrincipalMomentsOfInertia<N>* const inversePrincipalMomentsOfInertia = entities.template findComponent<InversePrincipalMomentsOfInertia<N>>(entityID)) {
		principalMomentsOfInertia = calculateMomentOfInertia(*inversePrincipalMomentsOfInertia);
	} else {
		principalMomentsOfInertia = options.principalMomentsOfInertia;
	}
	if (any(equal(principalMomentsOfInertia, 0))) {
		const PrincipalMomentsOfInertia<N> calculatedPrincipalMomentsOfInertia =
			calculatePrincipalMomentsOfInertia(entities.template getComponent<Collider<N>>(entityID).shape, mass);
		if constexpr (N == 3) {
			meta::forEachIndex<3>([&](auto index) -> void {
				if (principalMomentsOfInertia[index] == 0) {
					principalMomentsOfInertia[index] = calculatedPrincipalMomentsOfInertia[index];
				}
			});
		} else {
			principalMomentsOfInertia = calculatedPrincipalMomentsOfInertia;
		}
	}
	const InversePrincipalMomentsOfInertia<N> inversePrincipalMomentsOfInertia = calculateInverseMomentOfInertia(principalMomentsOfInertia);
	entities.template addOrAssignComponent<InversePrincipalMomentsOfInertia<N>>(entityID, inversePrincipalMomentsOfInertia);
	entities.template addComponentIfMissing<LocalInertiaOrientation<N>>(entityID, options.localInertiaOrientation);
	entities.template addComponentIfMissing<Orientation<N>>(entityID, options.orientation);
	const LocalInertiaOrientation<N> localInertiaOrientation = entities.template getComponent<LocalInertiaOrientation<N>>(entityID);
	const Orientation<N> orientation = entities.template getComponent<Orientation<N>>(entityID);
	const MomentOfInertiaTensor<N> momentOfInertiaTensor =
		calculateMomentOfInertiaTensor(calculateMomentOfInertia(inversePrincipalMomentsOfInertia), localInertiaOrientation, orientation);
	const InverseMomentOfInertiaTensor<N> inverseMomentOfInertiaTensor =
		calculateInverseMomentOfInertiaTensor(inversePrincipalMomentsOfInertia, localInertiaOrientation, orientation);
	entities.template addComponentIfMissing<MomentOfInertiaTensor<N>>(entityID, momentOfInertiaTensor);
	entities.template addComponentIfMissing<InverseMomentOfInertiaTensor<N>>(entityID, inverseMomentOfInertiaTensor);
	entities.template addComponentIfMissing<Material>(entityID, options.material);
	entities.template addComponentIfMissing<ObjectFlags>(entityID,
		ObjectFlags{
			.emitsCollisionEvents = options.emitsCollisionEvents,
			.emitsSeparationEvents = options.emitsSeparationEvents,
			.enableResting = options.enableResting,
		});
	entities.template addComponentIfMissing<ObjectContacts<N>>(entityID);
	if (ObjectActivity* const activity = entities.template addComponentIfMissing<ObjectActivity>(entityID)) {
		if (entities.template getComponent<InverseMass>(entityID) != 0 || entities.template getComponent<InversePrincipalMomentsOfInertia<N>>(entityID) != 0) {
			activity->isCorrectable = true;
			activity->isActive = true;
		} else if (!options.enableResting || entities.template getComponent<LinearVelocity<N>>(entityID) != 0 ||
				   entities.template getComponent<AngularVelocity<N>>(entityID) != 0 || entities.template getComponent<LinearAcceleration<N>>(entityID) != 0) {
			activity->isActive = true;
		}
	}
	if (ObjectBounds<N>* const bounds = entities.template addComponentIfMissing<ObjectBounds<N>>(entityID)) {
		const Position<N> position = entities.template getComponent<Position<N>>(entityID);
		const Scale<N> scale = entities.template getComponent<Scale<N>>(entityID);
		const Transformation<N> transformation = translateRotateScale(position, orientation, scale);
		if (const Optional<Box<N>> shapeAABB = entities.template getComponent<Collider<N>>(entityID).shape.getBoundingBox(transformation)) {
			if (entities.template getComponent<ObjectActivity>(entityID).isCorrectable) {
				const SimulationOptions<N>& simulationOptions = resources.template getResource<SimulationOptions<N>>();
				const Distance minAABBExpansion = simulationOptions.collisionAlgorithmOptions.maxCollisionTouchingDistance * Scalar{2};
				const Time stepInterval = simulationOptions.stepInterval;
				const LinearVelocity<N> linearVelocity = entities.template getComponent<LinearVelocity<N>>(entityID);
				const AngularVelocity<N> angularVelocity = entities.template getComponent<AngularVelocity<N>>(entityID);
				const Distance approximateRadius = distance(shapeAABB->min, shapeAABB->max) * Scalar{0.5};
				const Distance expansion =
					minAABBExpansion + length(linearVelocity) * stepInterval + min(length(angularVelocity) * approximateRadius * stepInterval, approximateRadius);
				bounds->boundingBox = shapeAABB->getExpanded(expansion);
			} else {
				bounds->boundingBox = *shapeAABB;
			}
		} else {
			bounds->boundingBox = {.min{Position<N>::MIN}, .max{Position<N>::MAX}};
		}
	}
	entities.template createComponentPool<ObjectActiveTag>();
	entities.template addComponentIfMissing<BroadphaseID>(entityID);
}

template <size_t N>
void Simulation<N>::removeObjectComponents(EntityRegistry<N>& entities, EntityID entityID) noexcept {
	entities.template removeComponent<Force<N>>(entityID);
	entities.template removeComponent<Torque<N>>(entityID);
	entities.template removeComponent<Position<N>>(entityID);
	entities.template removeComponent<Orientation<N>>(entityID);
	entities.template removeComponent<LinearVelocity<N>>(entityID);
	entities.template removeComponent<AngularVelocity<N>>(entityID);
	entities.template removeComponent<LinearAcceleration<N>>(entityID);
	entities.template removeComponent<FluidDensity>(entityID);
	entities.template removeComponent<CenterOfBuoyancy<N>>(entityID);
	entities.template removeComponent<Volume>(entityID);
	entities.template removeComponent<InverseMass>(entityID);
	entities.template removeComponent<Scale<N>>(entityID);
	entities.template removeComponent<InversePrincipalMomentsOfInertia<N>>(entityID);
	entities.template removeComponent<LocalInertiaOrientation<N>>(entityID);
	entities.template removeComponent<MomentOfInertiaTensor<N>>(entityID);
	entities.template removeComponent<InverseMomentOfInertiaTensor<N>>(entityID);
	entities.template removeComponent<Collider<N>>(entityID);
	entities.template removeComponent<Material>(entityID);
	entities.template removeComponent<ObjectFlags>(entityID);
	entities.template removeComponent<ObjectContacts<N>>(entityID);
	entities.template removeComponent<ObjectBounds<N>>(entityID);
	entities.template removeComponent<ObjectActivity>(entityID);
	entities.template removeComponent<ObjectActiveTag>(entityID);
	entities.template removeComponent<BroadphaseID>(entityID);
}

template <size_t N>
void Simulation<N>::updateObjectMomentOfInertiaTensor(EntityRegistry<N>& entities, const ResourceRegistry<N>&, EntityID objectID) {
	const InversePrincipalMomentsOfInertia<N> inversePrincipalMomentsOfInertia = entities.template getComponent<InversePrincipalMomentsOfInertia<N>>(objectID);
	const PrincipalMomentsOfInertia<N> principalMomentsOfInertia = calculateMomentOfInertia(inversePrincipalMomentsOfInertia);
	const LocalInertiaOrientation<N> localInertiaOrientation = entities.template getComponent<LocalInertiaOrientation<N>>(objectID);
	const Orientation<N> orientation = entities.template getComponent<Orientation<N>>(objectID);
	entities.template getComponent<MomentOfInertiaTensor<N>>(objectID) = calculateMomentOfInertiaTensor(principalMomentsOfInertia, localInertiaOrientation, orientation);
	entities.template getComponent<InverseMomentOfInertiaTensor<N>>(objectID) =
		calculateInverseMomentOfInertiaTensor(inversePrincipalMomentsOfInertia, localInertiaOrientation, orientation);
}

template <size_t N>
void Simulation<N>::updateObjectBounds(EntityRegistry<N>& entities, const ResourceRegistry<N>& resources, EntityID objectID) {
	const Collider<N>& collider = entities.template getComponent<Collider<N>>(objectID);
	const Position<N> position = entities.template getComponent<Position<N>>(objectID);
	const Orientation<N> orientation = entities.template getComponent<Orientation<N>>(objectID);
	const Scale<N> scale = entities.template getComponent<Scale<N>>(objectID);
	GREM_ASSERT(all(isfinite(position)));
	GREM_ASSERT(all(isfinite(orientation)));
	GREM_ASSERT(all(isfinite(scale)));
	Box<N> newBoundingBox{};
	const Transformation<N> transformation = translateRotateScale(position, orientation, scale);
	if (const Optional<Box<N>> shapeAABB = collider.shape.getBoundingBox(transformation)) {
		const LinearVelocity<N> linearVelocity = entities.template getComponent<LinearVelocity<N>>(objectID);
		const AngularVelocity<N> angularVelocity = entities.template getComponent<AngularVelocity<N>>(objectID);
		if (entities.template getComponent<ObjectActivity>(objectID).isCorrectable) {
			const SimulationOptions<N>& simulationOptions = resources.template getResource<SimulationOptions<N>>();
			const Distance minAABBExpansion = simulationOptions.collisionAlgorithmOptions.maxCollisionTouchingDistance * Scalar{2};
			const Time stepInterval = simulationOptions.stepInterval;
			const Distance approximateRadius = distance(shapeAABB->min, shapeAABB->max) * Scalar{0.5};
			const Distance expansion =
				minAABBExpansion + length(linearVelocity) * stepInterval + min(length(angularVelocity) * approximateRadius * stepInterval, approximateRadius);
			newBoundingBox = shapeAABB->getExpanded(expansion);
		} else {
			newBoundingBox = *shapeAABB;
		}
	} else {
		newBoundingBox = {.min{Position<N>::MIN}, .max{Position<N>::MAX}};
	}
	entities.template getComponent<ObjectBounds<N>>(objectID).boundingBox = newBoundingBox;
	entities.template getComponent<BroadphaseID>(objectID) = {};
}

template <size_t N>
void Simulation<N>::updateBroadphase(EntityRegistry<N>& entities, ResourceRegistry<N>& resources) {
	if constexpr (N == 2) {
		detail::updateBroadphase2D(entities, resources);
	} else if constexpr (N == 3) {
		detail::updateBroadphase3D(entities, resources);
	}
}

template <size_t N>
void Simulation<N>::addGenericJointComponents(EntityRegistry<N>& entities, const ResourceRegistry<N>&, EntityID entityID, Pair<EntityID> objectIDs,
	const GenericJointOptions<N>& options) {
	entities.template addComponentIfMissing<JointConnectedObjects>(entityID, objectIDs);
	entities.template addComponentIfMissing<JointAttachmentOffsets<N>>(entityID, options.attachmentOffsets);
	entities.template addComponentIfMissing<JointAttachmentOrientations<N>>(entityID, options.attachmentOrientations);
	if (options.linearConstraint) {
		entities.template addComponentIfMissing<JointLinearConstraint<N>>(entityID, *options.linearConstraint);
		entities.template addComponentIfMissing<JointLinearConstraintImpulses<N>>(entityID);
	}
	if (options.distanceConstraint) {
		entities.template addComponentIfMissing<JointDistanceConstraint<N>>(entityID, *options.distanceConstraint);
		entities.template addComponentIfMissing<JointDistanceConstraintImpulses<N>>(entityID);
	}
	if constexpr (N == 3) {
		if (options.coneConstraint) {
			entities.template addComponentIfMissing<JointConeConstraint3D>(entityID, *options.coneConstraint);
			entities.template addComponentIfMissing<JointConeConstraintImpulses3D>(entityID);
		}
		if (options.twistConstraint) {
			entities.template addComponentIfMissing<JointTwistConstraint3D>(entityID, *options.twistConstraint);
			entities.template addComponentIfMissing<JointTwistConstraintImpulses3D>(entityID);
		}
	}
	if (options.angularConstraint) {
		entities.template addComponentIfMissing<JointAngularConstraint<N>>(entityID, *options.angularConstraint);
		entities.template addComponentIfMissing<JointAngularConstraintImpulses<N>>(entityID);
	}
	entities.template addComponentIfMissing<JointFlags<N>>(entityID, options.flags);
	entities.template createComponentPool<JointActiveTag>();
}

template <size_t N>
void Simulation<N>::addWeldComponents(EntityRegistry<N>& entities, const ResourceRegistry<N>& resources, EntityID entityID, Pair<EntityID> objectIDs,
	const WeldOptions<N>& options) {
	addGenericJointComponents(entities, resources, entityID, objectIDs,
		{
			.attachmentOffsets = options.attachmentOffsets,
			.attachmentOrientations = options.attachmentOrientations,
			.linearConstraint =
				JointLinearConstraint<N>{
					.minOffsets{},
					.maxOffsets{},
					.limitStiffnesses{options.linearStiffness},
					.limitDampingRatios{options.linearDampingRatio},
				},
			.angularConstraint =
				JointAngularConstraint<N>{
					.minAngles{},
					.maxAngles{},
					.limitStiffnesses{options.angularStiffness},
					.limitDampingRatios{options.angularDampingRatio},
				},
			.flags = options.flags,
		});
}

template <size_t N>
void Simulation<N>::addHingeJointComponents(EntityRegistry<N>& entities, const ResourceRegistry<N>& resources, EntityID entityID, Pair<EntityID> objectIDs,
	const HingeJointOptions<N>& options) {
	GenericJointOptions<N> genericJointOptions{
		.attachmentOffsets = options.attachmentOffsets,
		.attachmentOrientations = options.attachmentOrientations,
		.linearConstraint =
			JointLinearConstraint<N>{
				.minOffsets{},
				.maxOffsets{},
				.limitStiffnesses{options.linearAttachmentStiffness},
				.limitDampingRatios{options.linearAttachmentDampingRatio},
			},
		.flags = options.flags,
	};
	if constexpr (N == 2) {
		if (options.minAngle > Angle::MIN || options.maxAngle < Angle::MAX || options.driveMaxTorque > 0) {
			genericJointOptions.angularConstraint = JointAngularConstraint2D{
				.driveTargetVelocities = options.driveTargetVelocity,
				.driveMaxTorques = options.driveMaxTorque,
				.minAngles = options.minAngle,
				.maxAngles = options.maxAngle,
				.limitStiffnesses = options.angularLimitStiffness,
				.limitDampingRatios = options.angularLimitDampingRatio,
			};
		}
	} else {
		genericJointOptions.coneConstraint = JointConeConstraint3D{
			.minAngle{},
			.maxAngle{},
			.limitStiffness = options.angularAttachmentStiffness,
			.limitDampingRatio = options.angularAttachmentDampingRatio,
		};
		if (options.minAngle > Angle::MIN || options.maxAngle < Angle::MAX || options.driveMaxTorque > 0) {
			genericJointOptions.twistConstraint = JointTwistConstraint3D{
				.driveTargetVelocity = options.driveTargetVelocity,
				.driveMaxTorque = options.driveMaxTorque,
				.minAngle = options.minAngle,
				.maxAngle = options.maxAngle,
				.limitStiffness = options.angularLimitStiffness,
				.limitDampingRatio = options.angularLimitDampingRatio,
			};
		}
	}
	addGenericJointComponents(entities, resources, entityID, objectIDs, genericJointOptions);
}

template <size_t N>
void Simulation<N>::addBallJointComponents(EntityRegistry<N>& entities, const ResourceRegistry<N>& resources, EntityID entityID, Pair<EntityID> objectIDs,
	const BallJointOptions<N>& options) {
	GenericJointOptions<N> genericJointOptions{
		.attachmentOffsets = options.attachmentOffsets,
		.attachmentOrientations = options.attachmentOrientations,
		.linearConstraint =
			JointLinearConstraint<N>{
				.minOffsets{},
				.maxOffsets{},
				.limitStiffnesses{options.linearAttachmentStiffness},
				.limitDampingRatios{options.linearAttachmentDampingRatio},
			},
		.flags = options.flags,
	};
	if (options.minSwingAngle > Angle::MIN || options.maxSwingAngle < Angle::MAX) {
		if constexpr (N == 2) {
			genericJointOptions.angularConstraint = JointAngularConstraint2D{
				.minAngles = options.minSwingAngle,
				.maxAngles = options.maxSwingAngle,
				.limitStiffnesses{options.swingLimitStiffness},
				.limitDampingRatios{options.swingLimitDampingRatio},
			};
		} else {
			genericJointOptions.coneConstraint = JointConeConstraint3D{
				.minAngle = options.minSwingAngle,
				.maxAngle = options.maxSwingAngle,
				.limitStiffness = options.swingLimitStiffness,
				.limitDampingRatio = options.swingLimitDampingRatio,
			};
		}
	}
	if constexpr (N == 3) {
		if (options.minTwistAngle > Angle::MIN || options.maxTwistAngle < Angle::MAX || options.twistDriveMaxTorque > 0) {
			genericJointOptions.twistConstraint = JointTwistConstraint3D{
				.driveTargetVelocity = options.twistDriveTargetVelocity,
				.driveMaxTorque = options.twistDriveMaxTorque,
				.minAngle = options.minTwistAngle,
				.maxAngle = options.maxTwistAngle,
				.limitStiffness = options.twistLimitStiffness,
				.limitDampingRatio = options.twistLimitDampingRatio,
			};
		}
	}
	addGenericJointComponents(entities, resources, entityID, objectIDs, genericJointOptions);
}

template <size_t N>
void Simulation<N>::addPrismaticJointComponents(EntityRegistry<N>& entities, const ResourceRegistry<N>& resources, EntityID entityID, Pair<EntityID> objectIDs,
	const PrismaticJointOptions<N>& options) {
	GenericJointOptions<N> genericJointOptions{
		.attachmentOffsets = options.attachmentOffsets,
		.attachmentOrientations = options.attachmentOrientations,
		.linearConstraint =
			JointLinearConstraint<N>{
				.minOffsets{},
				.maxOffsets{},
				.limitStiffnesses{options.linearAttachmentStiffness},
				.limitDampingRatios{options.linearAttachmentDampingRatio},
			},
		.flags = options.flags,
	};
	genericJointOptions.linearConstraint->minOffsets[X] = options.minOffset;
	genericJointOptions.linearConstraint->maxOffsets[X] = options.maxOffset;
	genericJointOptions.linearConstraint->limitStiffnesses[X] = options.linearLimitStiffness;
	genericJointOptions.linearConstraint->limitDampingRatios[X] = options.linearLimitDampingRatio;
	genericJointOptions.linearConstraint->driveTargetVelocities[X] = options.driveTargetVelocity;
	genericJointOptions.linearConstraint->driveMaxForces[X] = options.driveMaxForce;
	if constexpr (N == 2) {
		genericJointOptions.angularConstraint = JointAngularConstraint2D{
			.minAngles{},
			.maxAngles{},
			.limitStiffnesses = options.angularAttachmentStiffness,
			.limitDampingRatios = options.angularAttachmentDampingRatio,
		};
	} else {
		genericJointOptions.coneConstraint = JointConeConstraint3D{
			.minAngle{},
			.maxAngle{},
			.limitStiffness = options.angularAttachmentStiffness,
			.limitDampingRatio = options.angularAttachmentDampingRatio,
		};
		genericJointOptions.twistConstraint = JointTwistConstraint3D{
			.minAngle = options.restAngle,
			.maxAngle = options.restAngle,
			.limitStiffness = options.angularLimitStiffness,
			.limitDampingRatio = options.angularLimitDampingRatio,
		};
	}
	addGenericJointComponents(entities, resources, entityID, objectIDs, genericJointOptions);
}

template <size_t N>
void Simulation<N>::addCylinderJointComponents(EntityRegistry<N>& entities, const ResourceRegistry<N>& resources, EntityID entityID, Pair<EntityID> objectIDs,
	const CylinderJointOptions<N>& options) {
	GenericJointOptions<N> genericJointOptions{
		.attachmentOffsets = options.attachmentOffsets,
		.attachmentOrientations = options.attachmentOrientations,
		.linearConstraint =
			JointLinearConstraint<N>{
				.minOffsets{},
				.maxOffsets{},
				.limitStiffnesses{options.linearAttachmentStiffness},
				.limitDampingRatios{options.linearAttachmentDampingRatio},
			},
		.flags = options.flags,
	};
	genericJointOptions.linearConstraint->minOffsets[X] = options.minOffset;
	genericJointOptions.linearConstraint->maxOffsets[X] = options.maxOffset;
	genericJointOptions.linearConstraint->limitStiffnesses[X] = options.linearLimitStiffness;
	genericJointOptions.linearConstraint->limitDampingRatios[X] = options.linearLimitDampingRatio;
	genericJointOptions.linearConstraint->driveTargetVelocities[X] = options.linearDriveTargetVelocity;
	genericJointOptions.linearConstraint->driveMaxForces[X] = options.linearDriveMaxForce;
	if constexpr (N == 2) {
		genericJointOptions.angularConstraint = JointAngularConstraint2D{
			.minAngles{},
			.maxAngles{},
			.limitStiffnesses = options.angularAttachmentStiffness,
			.limitDampingRatios = options.angularAttachmentDampingRatio,
		};
	} else {
		genericJointOptions.coneConstraint = JointConeConstraint3D{
			.minAngle{},
			.maxAngle{},
			.limitStiffness = options.angularAttachmentStiffness,
			.limitDampingRatio = options.angularAttachmentDampingRatio,
		};
		if (options.minAngle > Angle::MIN || options.maxAngle < Angle::MAX || options.angularDriveMaxTorque > 0) {
			genericJointOptions.twistConstraint = JointTwistConstraint3D{
				.driveTargetVelocity = options.angularDriveTargetVelocity,
				.driveMaxTorque = options.angularDriveMaxTorque,
				.minAngle = options.minAngle,
				.maxAngle = options.maxAngle,
				.limitStiffness = options.angularLimitStiffness,
				.limitDampingRatio = options.angularLimitDampingRatio,
			};
		}
	}
	addGenericJointComponents(entities, resources, entityID, objectIDs, genericJointOptions);
}

template <size_t N>
void Simulation<N>::removeJointComponents(EntityRegistry<N>& entities, EntityID entityID) noexcept {
	entities.template removeComponent<JointConnectedObjects>(entityID);
	entities.template removeComponent<JointAttachmentOffsets<N>>(entityID);
	entities.template removeComponent<JointAttachmentOrientations<N>>(entityID);
	entities.template removeComponent<JointLinearConstraint<N>>(entityID);
	entities.template removeComponent<JointLinearConstraintImpulses<N>>(entityID);
	entities.template removeComponent<JointDistanceConstraint<N>>(entityID);
	entities.template removeComponent<JointDistanceConstraintImpulses<N>>(entityID);
	entities.template removeComponent<JointConeConstraint3D>(entityID);
	entities.template removeComponent<JointConeConstraintImpulses3D>(entityID);
	entities.template removeComponent<JointTwistConstraint3D>(entityID);
	entities.template removeComponent<JointTwistConstraintImpulses3D>(entityID);
	entities.template removeComponent<JointAngularConstraint<N>>(entityID);
	entities.template removeComponent<JointAngularConstraintImpulses<N>>(entityID);
	entities.template removeComponent<JointFlags<N>>(entityID);
	entities.template removeComponent<JointActiveTag>(entityID);
}

template <size_t N>
void Simulation<N>::scheduleStep(Scheduler<N>& scheduler, const SimulationOptions<N>& simulationOptions, const ScheduleStepOptions<N>& scheduleStepOptions) {
	if constexpr (N == 2) {
		detail::scheduleStep2D(scheduler, simulationOptions, scheduleStepOptions);
	} else if constexpr (N == 3) {
		detail::scheduleStep3D(scheduler, simulationOptions, scheduleStepOptions);
	}
}

template <size_t N>
void Simulation<N>::scheduleBroadphaseUpdate(Scheduler<N>& scheduler, const SimulationOptions<N>& simulationOptions) {
	if constexpr (N == 2) {
		detail::scheduleBroadphaseUpdate2D(scheduler, simulationOptions);
	} else if constexpr (N == 3) {
		detail::scheduleBroadphaseUpdate3D(scheduler, simulationOptions);
	}
}

template <size_t N>
void Simulation<N>::scheduleCollisionDetection(Scheduler<N>& scheduler, const SimulationOptions<N>& simulationOptions) {
	if constexpr (N == 2) {
		detail::scheduleCollisionDetection2D(scheduler, simulationOptions);
	} else if constexpr (N == 3) {
		detail::scheduleCollisionDetection3D(scheduler, simulationOptions);
	}
}

template <size_t N>
void Simulation<N>::drawDebugVisualization([[maybe_unused]] DebugVisualization<N>& debugVisualization, [[maybe_unused]] const EntityRegistry<N>& entities,
	[[maybe_unused]] const ResourceRegistry<N>& resources) {
#ifdef GREM_PHYSICS_USE_DEBUG_VISUALIZATION
	// Draw broadphase.
	resources.template getResource<Broadphase<N>>().traverseNodes(
		[&](const Box<N>& boundingBox, typename Broadphase<N>::const_local_iterator first, typename Broadphase<N>::const_local_iterator last) -> void {
			debugVisualization.drawWorldAABBWireframe(boundingBox, (first == last) ? Color::DARK_MAGENTA : Color::MAGENTA);
		});

	// Draw contacts.
	const Contacts<N>& contacts = resources.template getResource<Contacts<N>>();
	for (const auto& [objectIDs, contact] : contacts) {
		const auto [objectIDA, objectIDB] = objectIDs;
		if (!entities.template hasComponent<Position<N>>(objectIDA) || !entities.template hasComponent<Collider<N>>(objectIDA) ||
			!entities.template hasComponent<Position<N>>(objectIDB) || !entities.template hasComponent<Collider<N>>(objectIDB)) {
			continue;
		}

		const Position<N> positionA = entities.template getComponent<Position<N>>(objectIDA);
		const Position<N> positionB = entities.template getComponent<Position<N>>(objectIDB);
		if (entities.template getComponent<Collider<N>>(objectIDA).shape.template is<InfiniteHalfSpaceShape<N>>() ||
			entities.template getComponent<Collider<N>>(objectIDB).shape.template is<InfiniteHalfSpaceShape<N>>()) {
			continue;
		}

		if constexpr (N == 3) {
			if (entities.template getComponent<Collider<N>>(objectIDA).shape.template is<InfinitePlaneShape3D>() ||
				entities.template getComponent<Collider<N>>(objectIDB).shape.template is<InfinitePlaneShape3D>()) {
				continue;
			}
		}
		debugVisualization.drawWorldLineSegment(positionA, positionB, Color::WHITE);
	}

	// Draw color summary.
	const detail::ContactColorGraph<N>& contactColorGraph = resources.template getResource<detail::ContactColorGraph<N>>();
	const SimulationOptions<N>& simulationOptions = resources.template getResource<SimulationOptions<N>>();
	const size_t activeColorCount = countIf(contactColorGraph, [&](const detail::ContactColor& contactColor) -> bool { return !contactColor.getContactIndices().empty(); });
	String colorDebugString = formatString("Contact colors: {}/{}", activeColorCount, simulationOptions.contactColorCount);
	size_t colorIndex = 0;
	for (const detail::ContactColor& contactColor : Span{contactColorGraph}.first(simulationOptions.contactColorCount)) {
		colorDebugString.append(formatString("\n  {}: {}", colorIndex, contactColor.getContactIndices().size()));
		++colorIndex;
	}
	colorDebugString.append(formatString("\n  Overflow: {}", resources.template getResource<detail::ContactColorOverflow>().size()));
	debugVisualization.drawUIText(vec2{4.0f, 48.0f + 9.0f * static_cast<float>(simulationOptions.contactColorCount + 1)}, 8, Color::LIGHT_GRAY, colorDebugString);

	// Draw collisions.
	const detail::ActiveContactList& activeContacts = resources.template getResource<detail::ActiveContactList>();
	for (const detail::ContactIndex contactIndex : activeContacts) {
		const auto& [objectIDs, contact] = contacts.getAtIndex(contactIndex);
		const auto [objectIDA, objectIDB] = objectIDs;
		if (!entities.template hasComponent<Position<N>>(objectIDA) || !entities.template hasComponent<Position<N>>(objectIDB)) {
			continue;
		}

		for (const ContactManifold<N>& manifold : contact.manifolds) {
			const Direction<N> normal = manifold.normal;
			for (const ContactPoint<N>& point : manifold.points) {
				const Position<N> positionA = entities.template getComponent<Position<N>>(objectIDA);
				const Position<N> positionB = entities.template getComponent<Position<N>>(objectIDB);
				const Position<N> pointA = positionA + point.offsets.first;
				const Position<N> pointB = positionB + point.offsets.second;
				debugVisualization.drawWorldPoint(pointA, Color::LIME);
				debugVisualization.drawWorldPoint(pointB, Color::YELLOW);
				debugVisualization.drawWorldVector(pointA, normal, Color::DARK_ORANGE);
				debugVisualization.drawWorldVector(pointB, -normal, Color::ORANGE);
				if (getNormalComponent(point.momentumInTangentSpace) != 0) {
					debugVisualization.drawWorldVector(pointA, normal, Color::MEDIUM_AQUA_MARINE, getNormalComponent(point.momentumInTangentSpace).in(Momentum::UNIT), Scalar{1.5});
					debugVisualization.drawWorldVector(pointB, -normal, Color::AQUA, getNormalComponent(point.momentumInTangentSpace).in(Momentum::UNIT), Scalar{1.5});
				}
				if (getTangentialComponent(point.momentumInTangentSpace) != 0) {
					if constexpr (N == 2) {
						debugVisualization.drawWorldVector(pointA, point.tangent, Color::CRIMSON, point.momentumInTangentSpace.getX().in(Momentum::UNIT), Scalar{1.5});
					} else if constexpr (N == 3) {
						const Direction3D bitangent = Direction3D::reinterpret(cross(normal, point.tangent));
						debugVisualization.drawWorldVector(pointA, point.tangent, Color::CRIMSON, point.momentumInTangentSpace.getX().in(Momentum::UNIT), Scalar{1.5});
						debugVisualization.drawWorldVector(pointA, bitangent, Color::FOREST_GREEN, point.momentumInTangentSpace.getY().in(Momentum::UNIT), Scalar{1.5});
					}
				}
			}
		}
	}

	// Draw bounding boxes.
	const CollisionAlgorithmOptions<N>& collisionAlgorithmOptions = resources.template getResource<SimulationOptions<N>>().collisionAlgorithmOptions;
	for (auto&& [objectID, bounds, collider, position, orientation, scale] :
		entities.template getEntities<const ObjectBounds<N>, const Collider<N>, const Position<N>, const Orientation<N>, const Scale<N>>()) {
		if (const LocallyTransformedShape<N>* const locallyTransformedShape = collider.shape.template get_if<LocallyTransformedShape<N>>()) {
			const Transformation<N> transformation = translateRotateScale(position, orientation, scale);
			const LocalTransformation<N> localTransformation =
				translateRotateScale(locallyTransformedShape->localOffset, locallyTransformedShape->localOrientation, locallyTransformedShape->localScale);
			const Transformation<N> globalTransformation = transformation * localTransformation;
			if (const Optional<Box<N>> boundingBox = locallyTransformedShape->shape->getBoundingBox(globalTransformation)) {
				debugVisualization.drawWorldAABBWireframe(boundingBox->getExpanded(collisionAlgorithmOptions.maxCollisionTouchingDistance),
					((entities.template hasComponent<ObjectActiveTag>(objectID)) ? Color::BLUE : Color::DIM_GRAY) * Color::fromLinear(0.7f));
			}
		} else if (const CompoundColliderShape<N>* const compoundColliderShape = collider.shape.template get_if<CompoundColliderShape<N>>()) {
			for (const SubCollider<N>& subCollider : compoundColliderShape->getSubColliders()) {
				const Transformation<N> transformation = translateRotateScale(position, orientation, scale);
				const LocalTransformation<N> localTransformation = translateRotateScale(subCollider.localOffset, subCollider.localOrientation, subCollider.localScale);
				const Transformation<N> globalTransformation = transformation * localTransformation;
				if (const Optional<Box<N>> boundingBox = subCollider.collider.shape.getBoundingBox(globalTransformation)) {
					debugVisualization.drawWorldAABBWireframe(boundingBox->getExpanded(collisionAlgorithmOptions.maxCollisionTouchingDistance),
						((entities.template hasComponent<ObjectActiveTag>(objectID)) ? Color::BLUE : Color::DIM_GRAY) * Color::fromLinear(0.7f));
				}
			}
		}
		debugVisualization.drawWorldAABBWireframe(bounds.boundingBox, (entities.template hasComponent<ObjectActiveTag>(objectID)) ? Color::BLUE : Color::DIM_GRAY);
	}

	// Draw velocities.
	for (auto&& [objectID, position, linearVelocity] : entities.template getEntities<const Position<N>, const LinearVelocity<N>>()) {
		debugVisualization.drawWorldVector(position, linearVelocity / LinearVelocity<N>::UNIT, Color::RED, Scalar{2.5}, Scalar{2});
	}
#endif
}

template <size_t N>
Simulation<N>::Simulation(const SimulationOptions<N>& options, const ScheduleStepOptions<N>& scheduleStepOptions)
	: Simulation(options, [&](EntityRegistry<N>&, ResourceRegistry<N>&, const SimulationOptions<N>&) -> Schedule<N> {
		Scheduler<N> scheduler{};
		scheduleStep(scheduler, options, scheduleStepOptions);
		return scheduler.buildSchedule("Step physics simulation");
	}) {}

template <size_t N>
Simulation<N>::Simulation(const SimulationOptions<N>& options,
	FunctionView<Schedule<N>(EntityRegistry<N>& entities, ResourceRegistry<N>& resources, const SimulationOptions<N>& simulationOptions)> scheduleStep) {
	addRequiredResources(resources, options);
	stepSchedule = scheduleStep(entities, resources, options); // NOLINT(cppcoreguidelines-prefer-member-initializer)
}

template <size_t N>
void Simulation<N>::step(execution::Executor& executor) {
	executor.executeSchedule(stepSchedule, entities, resources);
}

template <size_t N>
void Simulation<N>::step() {
	execution::SequentialExecutor executor{};
	step(executor);
}

template struct Simulation<2>;
template struct Simulation<3>;

} // namespace grem::physics
