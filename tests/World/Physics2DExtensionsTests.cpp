#include "World/Scene/Components.h"
#include "World/Scene/Scene.h"
#include "World/Scene/Entity.h"
#include "World/Scene/Hierarchy.h"
#include "World/Physics/Physics2DUtils.h"
#include <box2d/box2d.h>
#include "World/Core/Log.h"
#include "World/Core/WorldContext.h"

#include <iostream>
#include <cassert>
#include <cmath>

using namespace World;

static void TestPolygonDecomposition()
{
	{
		std::vector<glm::vec2> quad = {
			{ -1.0f, -1.0f },
			{  1.0f, -1.0f },
			{  1.0f,  1.0f },
			{ -1.0f,  1.0f }
		};
		assert(Physics2D::IsPolygonConvex(quad));
		auto decomp = Physics2D::DecomposeOrTriangulatePolygon(quad);
		assert(decomp.size() == 1);
		assert(decomp[0].size() == 4);
	}

	{
		std::vector<glm::vec2> lShape = {
			{ 0.0f, 0.0f },
			{ 2.0f, 0.0f },
			{ 2.0f, 1.0f },
			{ 1.0f, 1.0f },
			{ 1.0f, 2.0f },
			{ 0.0f, 2.0f }
		};
		assert(!Physics2D::IsPolygonConvex(lShape));
		auto decomp = Physics2D::DecomposeOrTriangulatePolygon(lShape);
		assert(decomp.size() == 4);
		for (const auto& tri : decomp)
		{
			assert(tri.size() == 3);
			assert(Physics2D::ComputePolygonSignedArea(tri) > 0.0f);
		}
	}

	std::cout << "[PASS] TestPolygonDecomposition\n";
}

static void TestPolygonAndChainPhysicsSimulation()
{
	WorldContext context;
	Scene scene(context);

	Entity groundEntity = scene.CreateEntityShell("GroundChain");
	auto& groundTransform = groundEntity.AddComponent<TransformComponent>();
	groundTransform.Location = { 0.0f, 0.0f, 0.0f };
	auto& groundChain = groundEntity.AddComponent<ChainCollider2DComponent>();
	groundChain.SetPoints({
		{ -5.0f, 2.0f },
		{ -2.0f, 0.0f },
		{  2.0f, 0.0f },
		{  5.0f, 2.0f }
	});

	Entity boxEntity = scene.CreateEntityShell("DynamicPoly");
	auto& boxTransform = boxEntity.AddComponent<TransformComponent>();
	boxTransform.Location = { 0.0f, 4.0f, 0.0f };
	auto& boxRb = boxEntity.AddComponent<RigidBody2DComponent>();
	boxRb.Type = RigidBody2DComponent::BodyType::Dynamic;
	auto& boxPoly = boxEntity.AddComponent<PolygonCollider2DComponent>();
	boxPoly.SetPoints({
		{ -0.5f, -0.5f },
		{  0.5f, -0.5f },
		{  0.0f,  0.5f }
	});

	scene.OnRuntimeStart();
	assert(scene.IsPhysics2DRunning());

	assert(boxTransform.Location.y == 4.0f);

	for (int i = 0; i < 60; ++i)
	{
		scene.OnFixedUpdate(Timestep(0.016f));
	}

	assert(boxTransform.Location.y > -1.0f && boxTransform.Location.y < 2.0f);

	scene.OnRuntimeStop();
	assert(!scene.IsPhysics2DRunning());

	std::cout << "[PASS] TestPolygonAndChainPhysicsSimulation\n";
}

static void TestPlatformEffectorOneWay()
{
	WorldContext context;

	{
		const float surfaceArc = 180.0f;
		const float rotOffset = 0.0f;
		const float rotZ = 0.0f;
		const glm::vec2 normFromPlatformToOther { 0.0f, 1.0f };
		const glm::vec2 velMovingUp { 0.0f, 5.0f };
		bool collide = Physics2D::EvaluatePlatformEffector(surfaceArc, rotOffset, rotZ, normFromPlatformToOther, velMovingUp);
		assert(!collide);
	}

	{
		const float surfaceArc = 180.0f;
		const float rotOffset = 0.0f;
		const float rotZ = 0.0f;
		const glm::vec2 normFromPlatformToOther { 0.0f, 1.0f };
		const glm::vec2 velFallingDown { 0.0f, -2.0f };
		bool collide = Physics2D::EvaluatePlatformEffector(surfaceArc, rotOffset, rotZ, normFromPlatformToOther, velFallingDown);
		assert(collide);
	}

	{
		const float surfaceArc = 180.0f;
		const float rotOffset = 0.0f;
		const float rotZ = 0.0f;
		const glm::vec2 normFromBottom { 0.0f, -1.0f };
		const glm::vec2 velFallingDown { 0.0f, -2.0f };
		bool collide = Physics2D::EvaluatePlatformEffector(surfaceArc, rotOffset, rotZ, normFromBottom, velFallingDown);
		assert(!collide);
	}

	{
		Scene scene(context);

		Entity platform = scene.CreateEntityShell("Platform");
		auto& platT = platform.AddComponent<TransformComponent>();
		platT.Location = { 0.0f, 2.0f, 0.0f };
		auto& platBox = platform.AddComponent<BoxCollider2DComponent>();
		platBox.Size = { 3.0f, 0.2f };
		auto& effector = platform.AddComponent<PlatformEffector2DComponent>();
		effector.OneWay = true;
		effector.SurfaceArc = 180.0f;

		Entity jumper = scene.CreateEntityShell("Jumper");
		auto& jumperT = jumper.AddComponent<TransformComponent>();
		jumperT.Location = { 0.0f, 0.0f, 0.0f };
		auto& jumperRb = jumper.AddComponent<RigidBody2DComponent>();
		jumperRb.Type = RigidBody2DComponent::BodyType::Dynamic;
		auto& jumperBox = jumper.AddComponent<BoxCollider2DComponent>();
		jumperBox.Size = { 0.3f, 0.3f };

		scene.OnRuntimeStart();
		b2BodyId jumperBody = scene.GetPhysicsBody2D(jumper);
		assert(b2Body_IsValid(jumperBody));
		b2Body_SetLinearVelocity(jumperBody, { 0.0f, 15.0f });

		for (int i = 0; i < 15; ++i)
		{
			scene.OnFixedUpdate(Timestep(0.016f));
		}
		assert(jumperT.Location.y > 2.0f);

		scene.OnRuntimeStop();
	}

	std::cout << "[PASS] TestPlatformEffectorOneWay\n";
}

static void TestJoints2DComponentPODAndDefaults()
{
	static_assert(sizeof(DistanceJoint2DComponent) == 40, "DistanceJoint2DComponent size mismatch");
	static_assert(sizeof(RevoluteJoint2DComponent) == 40, "RevoluteJoint2DComponent size mismatch");
	static_assert(sizeof(PrismaticJoint2DComponent) == 48, "PrismaticJoint2DComponent size mismatch");
	static_assert(sizeof(WheelJoint2DComponent) == 56, "WheelJoint2DComponent size mismatch");

	static_assert(std::is_trivially_copyable_v<DistanceJoint2DComponent>, "DistanceJoint2DComponent must be trivially copyable");
	static_assert(std::is_trivially_copyable_v<RevoluteJoint2DComponent>, "RevoluteJoint2DComponent must be trivially copyable");
	static_assert(std::is_trivially_copyable_v<PrismaticJoint2DComponent>, "PrismaticJoint2DComponent must be trivially copyable");
	static_assert(std::is_trivially_copyable_v<WheelJoint2DComponent>, "WheelJoint2DComponent must be trivially copyable");

	{
		DistanceJoint2DComponent dist;
		assert(dist.ConnectedEntity == entt::null);
		assert(dist.AnchorSelf.x == 0.0f && dist.AnchorSelf.y == 0.0f);
		assert(dist.AnchorOther.x == 0.0f && dist.AnchorOther.y == 0.0f);
		assert(dist.MinDistance == -1.0f);
		assert(dist.MaxDistance == -1.0f);
		assert(dist.Hertz == 0.0f);
		assert(dist.DampingRatio == 0.7f);
		assert(!dist.EnableLimit);
		assert(!dist.EnableSpring);
		assert(!dist.EnableCollision);
	}

	{
		RevoluteJoint2DComponent rev;
		assert(rev.ConnectedEntity == entt::null);
		assert(rev.AnchorSelf.x == 0.0f && rev.AnchorSelf.y == 0.0f);
		assert(rev.AnchorOther.x == 0.0f && rev.AnchorOther.y == 0.0f);
		assert(rev.LowerAngle == 0.0f);
		assert(rev.UpperAngle == 0.0f);
		assert(rev.MotorSpeed == 0.0f);
		assert(rev.MaxMotorTorque == 10.0f);
		assert(!rev.EnableLimit);
		assert(!rev.EnableMotor);
		assert(!rev.EnableCollision);
	}

	{
		PrismaticJoint2DComponent prism;
		assert(prism.ConnectedEntity == entt::null);
		assert(prism.AnchorSelf.x == 0.0f && prism.AnchorSelf.y == 0.0f);
		assert(prism.AnchorOther.x == 0.0f && prism.AnchorOther.y == 0.0f);
		assert(prism.Axis.x == 1.0f && prism.Axis.y == 0.0f);
		assert(prism.LowerTranslation == -1.0f);
		assert(prism.UpperTranslation == 1.0f);
		assert(prism.MotorSpeed == 0.0f);
		assert(prism.MaxMotorForce == 50.0f);
		assert(!prism.EnableLimit);
		assert(!prism.EnableMotor);
		assert(!prism.EnableCollision);
	}

	{
		WheelJoint2DComponent wheel;
		assert(wheel.ConnectedEntity == entt::null);
		assert(wheel.AnchorSelf.x == 0.0f && wheel.AnchorSelf.y == 0.0f);
		assert(wheel.AnchorOther.x == 0.0f && wheel.AnchorOther.y == 0.0f);
		assert(wheel.SuspensionAxis.x == 0.0f && wheel.SuspensionAxis.y == 1.0f);
		assert(wheel.Hertz == 4.0f);
		assert(wheel.DampingRatio == 0.7f);
		assert(wheel.LowerTranslation == -0.2f);
		assert(wheel.UpperTranslation == 0.2f);
		assert(wheel.MotorSpeed == 0.0f);
		assert(wheel.MaxMotorTorque == 20.0f);
		assert(wheel.EnableLimit);
		assert(!wheel.EnableMotor);
		assert(!wheel.EnableCollision);
	}

	std::cout << "[PASS] TestJoints2DComponentPODAndDefaults\n";
}

static void TestRevoluteJoint2DPendulumSimulation()
{
	WorldContext context;
	Scene scene(context);

	Entity anchor = scene.CreateEntityShell("AnchorPin");
	auto& anchorT = anchor.AddComponent<TransformComponent>();
	anchorT.Location = { 0.0f, 5.0f, 0.0f };
	auto& anchorRb = anchor.AddComponent<RigidBody2DComponent>();
	anchorRb.Type = RigidBody2DComponent::BodyType::Static;
	auto& anchorBox = anchor.AddComponent<BoxCollider2DComponent>();
	anchorBox.Size = { 0.5f, 0.5f };

	Entity bob = scene.CreateEntityShell("PendulumBob");
	auto& bobT = bob.AddComponent<TransformComponent>();
	bobT.Location = { 2.0f, 5.0f, 0.0f };
	auto& bobRb = bob.AddComponent<RigidBody2DComponent>();
	bobRb.Type = RigidBody2DComponent::BodyType::Dynamic;
	auto& bobBox = bob.AddComponent<BoxCollider2DComponent>();
	bobBox.Size = { 0.5f, 0.5f };
	bobBox.Density = 1.0f;

	auto& revJoint = bob.AddComponent<RevoluteJoint2DComponent>();
	revJoint.ConnectedEntity = static_cast<entt::entity>(anchor);
	revJoint.AnchorSelf = { -2.0f, 0.0f };
	revJoint.AnchorOther = { 0.0f, 0.0f };
	revJoint.EnableCollision = false;

	scene.OnRuntimeStart();
	assert(scene.IsPhysics2DRunning());

	b2JointId jointId = scene.GetPhysicsJoint2D(bob);
	assert(b2Joint_IsValid(jointId));

	const float initialDist = glm::distance(glm::vec2(bobT.Location), glm::vec2(anchorT.Location));
	assert(std::abs(initialDist - 2.0f) < 0.01f);

	const float initialBobX = bobT.Location.x;
	for (int i = 0; i < 60; ++i)
	{
		scene.OnFixedUpdate(Timestep(0.016f));

		float curDist = glm::distance(glm::vec2(bobT.Location), glm::vec2(anchorT.Location));
		assert(std::abs(curDist - 2.0f) < 0.08f);
	}

	assert(bobT.Location.y < 4.95f);
	assert(bobT.Location.x != initialBobX);

	scene.OnRuntimeStop();
	assert(!scene.IsPhysics2DRunning());
	assert(!b2Joint_IsValid(scene.GetPhysicsJoint2D(bob)));

	std::cout << "[PASS] TestRevoluteJoint2DPendulumSimulation\n";
}

static void TestDistanceJoint2DSimulation()
{
	WorldContext context;

	{
		Scene scene(context);

		Entity anchor = scene.CreateEntityShell("DistAnchor");
		auto& anchorT = anchor.AddComponent<TransformComponent>();
		anchorT.Location = { 0.0f, 0.0f, 0.0f };
		auto& anchorRb = anchor.AddComponent<RigidBody2DComponent>();
		anchorRb.Type = RigidBody2DComponent::BodyType::Static;
		auto& anchorBox = anchor.AddComponent<BoxCollider2DComponent>();
		anchorBox.Size = { 0.5f, 0.5f };

		Entity weight = scene.CreateEntityShell("DistWeight");
		auto& weightT = weight.AddComponent<TransformComponent>();
		weightT.Location = { 0.0f, -2.0f, 0.0f };
		auto& weightRb = weight.AddComponent<RigidBody2DComponent>();
		weightRb.Type = RigidBody2DComponent::BodyType::Dynamic;
		auto& weightBox = weight.AddComponent<BoxCollider2DComponent>();
		weightBox.Size = { 0.5f, 0.5f };
		weightBox.Density = 1.0f;

		auto& distJoint = weight.AddComponent<DistanceJoint2DComponent>();
		distJoint.ConnectedEntity = static_cast<entt::entity>(anchor);
		distJoint.AnchorSelf = { 0.0f, 0.0f };
		distJoint.AnchorOther = { 0.0f, 0.0f };

		scene.OnRuntimeStart();
		assert(scene.IsPhysics2DRunning());

		b2JointId jointId = scene.GetPhysicsJoint2D(weight);
		assert(b2Joint_IsValid(jointId));

		for (int i = 0; i < 60; ++i)
		{
			scene.OnFixedUpdate(Timestep(0.016f));
		}

		const float finalDist = glm::distance(glm::vec2(weightT.Location), glm::vec2(anchorT.Location));
		assert(std::abs(finalDist - 2.0f) < 0.06f);
		assert(weightT.Location.y > -2.15f && weightT.Location.y < -1.85f);

		scene.OnRuntimeStop();
		assert(!scene.IsPhysics2DRunning());
		assert(!b2Joint_IsValid(scene.GetPhysicsJoint2D(weight)));
	}

	{
		Scene scene(context);

		Entity anchor = scene.CreateEntityShell("SpringAnchor");
		auto& anchorT = anchor.AddComponent<TransformComponent>();
		anchorT.Location = { 0.0f, 0.0f, 0.0f };
		auto& anchorRb = anchor.AddComponent<RigidBody2DComponent>();
		anchorRb.Type = RigidBody2DComponent::BodyType::Static;
		auto& anchorBox = anchor.AddComponent<BoxCollider2DComponent>();
		anchorBox.Size = { 0.5f, 0.5f };

		Entity bob = scene.CreateEntityShell("SpringBob");
		auto& bobT = bob.AddComponent<TransformComponent>();
		bobT.Location = { 0.0f, -1.0f, 0.0f };
		auto& bobRb = bob.AddComponent<RigidBody2DComponent>();
		bobRb.Type = RigidBody2DComponent::BodyType::Dynamic;
		auto& bobBox = bob.AddComponent<BoxCollider2DComponent>();
		bobBox.Size = { 0.5f, 0.5f };
		bobBox.Density = 1.0f;

		auto& distJoint = bob.AddComponent<DistanceJoint2DComponent>();
		distJoint.ConnectedEntity = static_cast<entt::entity>(anchor);
		distJoint.AnchorSelf = { 0.0f, 0.0f };
		distJoint.AnchorOther = { 0.0f, 0.0f };
		distJoint.EnableSpring = true;
		distJoint.Hertz = 3.0f;
		distJoint.DampingRatio = 0.5f;

		scene.OnRuntimeStart();
		assert(scene.IsPhysics2DRunning());
		b2JointId jointId = scene.GetPhysicsJoint2D(bob);
		assert(b2Joint_IsValid(jointId));

		for (int i = 0; i < 40; ++i)
		{
			scene.OnFixedUpdate(Timestep(0.016f));
		}

		const float springDist = glm::distance(glm::vec2(bobT.Location), glm::vec2(anchorT.Location));
		assert(springDist > 1.0f && springDist < 4.0f);

		scene.OnRuntimeStop();
		assert(!scene.IsPhysics2DRunning());
	}

	std::cout << "[PASS] TestDistanceJoint2DSimulation\n";
}

static void TestPrismaticAndWheelJointsLifecycle()
{
	WorldContext context;
	Scene scene(context);

	// Prismatic joint
	Entity track = scene.CreateEntityShell("Track");
	auto& trackT = track.AddComponent<TransformComponent>();
	trackT.Location = { 0.0f, 0.0f, 0.0f };
	auto& trackRb = track.AddComponent<RigidBody2DComponent>();
	trackRb.Type = RigidBody2DComponent::BodyType::Static;
	track.AddComponent<BoxCollider2DComponent>().Size = { 1.0f, 0.2f };

	Entity slider = scene.CreateEntityShell("Slider");
	auto& sliderT = slider.AddComponent<TransformComponent>();
	sliderT.Location = { 0.0f, 0.0f, 0.0f };
	auto& sliderRb = slider.AddComponent<RigidBody2DComponent>();
	sliderRb.Type = RigidBody2DComponent::BodyType::Dynamic;
	slider.AddComponent<BoxCollider2DComponent>().Size = { 0.4f, 0.4f };

	auto& prism = slider.AddComponent<PrismaticJoint2DComponent>();
	prism.ConnectedEntity = static_cast<entt::entity>(track);
	prism.Axis = { 1.0f, 0.0f };
	prism.EnableLimit = true;
	prism.LowerTranslation = -2.0f;
	prism.UpperTranslation = 2.0f;

	// Wheel joint
	Entity carBody = scene.CreateEntityShell("CarBody");
	auto& carT = carBody.AddComponent<TransformComponent>();
	carT.Location = { 10.0f, 0.0f, 0.0f };
	auto& carRb = carBody.AddComponent<RigidBody2DComponent>();
	carRb.Type = RigidBody2DComponent::BodyType::Dynamic;
	carBody.AddComponent<BoxCollider2DComponent>().Size = { 2.0f, 0.5f };

	Entity wheelEnt = scene.CreateEntityShell("Wheel");
	auto& wheelT = wheelEnt.AddComponent<TransformComponent>();
	wheelT.Location = { 9.0f, -0.5f, 0.0f };
	auto& wheelRb = wheelEnt.AddComponent<RigidBody2DComponent>();
	wheelRb.Type = RigidBody2DComponent::BodyType::Dynamic;
	wheelEnt.AddComponent<CircleCollider2DComponent>().Radius = 0.3f;

	auto& wheel = wheelEnt.AddComponent<WheelJoint2DComponent>();
	wheel.ConnectedEntity = static_cast<entt::entity>(carBody);
	wheel.SuspensionAxis = { 0.0f, 1.0f };
	wheel.Hertz = 5.0f;
	wheel.DampingRatio = 0.7f;

	scene.OnRuntimeStart();
	assert(scene.IsPhysics2DRunning());

	b2JointId prismId = scene.GetPhysicsJoint2D(slider);
	b2JointId wheelId = scene.GetPhysicsJoint2D(wheelEnt);
	assert(b2Joint_IsValid(prismId));
	assert(b2Joint_IsValid(wheelId));

	for (int i = 0; i < 20; ++i)
	{
		scene.OnFixedUpdate(Timestep(0.016f));
	}

	scene.OnRuntimeStop();
	assert(!scene.IsPhysics2DRunning());
	assert(!b2Joint_IsValid(scene.GetPhysicsJoint2D(slider)));
	assert(!b2Joint_IsValid(scene.GetPhysicsJoint2D(wheelEnt)));

	std::cout << "[PASS] TestPrismaticAndWheelJointsLifecycle\n";
}


static void TestEffectors2DComponentPODAndDefaults()
{
	static_assert(sizeof(AreaEffector2DComponent) == 28, "AreaEffector2DComponent must be exactly 28 bytes");
	static_assert(std::is_trivially_copyable_v<AreaEffector2DComponent>, "AreaEffector2DComponent must be trivially copyable");

	static_assert(sizeof(BuoyancyEffector2DComponent) == 32, "BuoyancyEffector2DComponent must be exactly 32 bytes");
	static_assert(std::is_trivially_copyable_v<BuoyancyEffector2DComponent>, "BuoyancyEffector2DComponent must be trivially copyable");

	static_assert(sizeof(SurfaceEffector2DComponent) == 16, "SurfaceEffector2DComponent must be exactly 16 bytes");
	static_assert(std::is_trivially_copyable_v<SurfaceEffector2DComponent>, "SurfaceEffector2DComponent must be trivially copyable");

	// 1. AreaEffector2DComponent defaults
	{
		AreaEffector2DComponent area;
		assert(area.ForceDirection.x == 0.0f && area.ForceDirection.y == 1.0f);
		assert(area.ForceMagnitude == 10.0f);
		assert(area.LinearDrag == 0.5f);
		assert(area.AngularDrag == 0.5f);
		assert(area.ForceMode == 0);
		assert(!area.UseGlobalCoordinates);
		assert(!area.AffectsInertia);
		assert(area.Enabled);
	}

	// 2. BuoyancyEffector2DComponent defaults
	{
		BuoyancyEffector2DComponent buoy;
		assert(buoy.Density == 2.0f);
		assert(buoy.SurfaceLevel == 0.0f);
		assert(buoy.LinearDrag == 2.5f);
		assert(buoy.AngularDrag == 1.5f);
		assert(buoy.FlowVelocity.x == 0.0f && buoy.FlowVelocity.y == 0.0f);
		assert(buoy.Enabled);
	}

	// 3. SurfaceEffector2DComponent defaults
	{
		SurfaceEffector2DComponent surf;
		assert(surf.Speed == 3.0f);
		assert(surf.ForceScale == 1.0f);
		assert(surf.Enabled);
	}

	std::cout << "[PASS] TestEffectors2DComponentPODAndDefaults\n";
}

static void TestAreaEffector2DWindSimulation()
{
	WorldContext context;
	Scene scene(context);

	Entity windArea = scene.CreateEntityShell("WindArea");
	auto& windT = windArea.AddComponent<TransformComponent>();
	windT.Location = { 0.0f, 0.0f, 0.0f };
	auto& windRb = windArea.AddComponent<RigidBody2DComponent>();
	windRb.Type = RigidBody2DComponent::BodyType::Static;
	auto& windBox = windArea.AddComponent<BoxCollider2DComponent>();
	windBox.Size = { 5.0f, 5.0f };
	windBox.IsSensor = true;
	auto& area = windArea.AddComponent<AreaEffector2DComponent>();
	area.ForceDirection = { 0.0f, 1.0f };
	area.ForceMagnitude = 30.0f;
	area.ForceMode = 0; // Directional
	area.LinearDrag = 0.5f;

	Entity floater = scene.CreateEntityShell("Floater");
	auto& floaterT = floater.AddComponent<TransformComponent>();
	floaterT.Location = { 0.0f, 0.0f, 0.0f };
	auto& floaterRb = floater.AddComponent<RigidBody2DComponent>();
	floaterRb.Type = RigidBody2DComponent::BodyType::Dynamic;
	auto& floaterBox = floater.AddComponent<BoxCollider2DComponent>();
	floaterBox.Size = { 0.4f, 0.4f };
	floaterBox.Density = 1.0f;

	scene.OnRuntimeStart();
	assert(scene.IsPhysics2DRunning());

	for (int i = 0; i < 40; ++i)
	{
		scene.OnFixedUpdate(Timestep(0.016f));
	}

	assert(floaterT.Location.y > 1.0f);

	scene.OnRuntimeStop();
	assert(!scene.IsPhysics2DRunning());

	std::cout << "[PASS] TestAreaEffector2DWindSimulation\n";
}

static void TestBuoyancyEffector2DFloatingSimulation()
{
	WorldContext context;
	Scene scene(context);

	Entity water = scene.CreateEntityShell("WaterPool");
	auto& waterT = water.AddComponent<TransformComponent>();
	waterT.Location = { 0.0f, -2.0f, 0.0f };
	auto& waterRb = water.AddComponent<RigidBody2DComponent>();
	waterRb.Type = RigidBody2DComponent::BodyType::Static;
	auto& waterBox = water.AddComponent<BoxCollider2DComponent>();
	waterBox.Size = { 10.0f, 2.0f };
	waterBox.IsSensor = true;
	auto& buoy = water.AddComponent<BuoyancyEffector2DComponent>();
	buoy.Density = 2.5f;
	buoy.SurfaceLevel = 2.0f;
	buoy.LinearDrag = 3.0f;

	Entity boat = scene.CreateEntityShell("Boat");
	auto& boatT = boat.AddComponent<TransformComponent>();
	boatT.Location = { 0.0f, 1.0f, 0.0f };
	auto& boatRb = boat.AddComponent<RigidBody2DComponent>();
	boatRb.Type = RigidBody2DComponent::BodyType::Dynamic;
	auto& boatBox = boat.AddComponent<BoxCollider2DComponent>();
	boatBox.Size = { 0.4f, 0.4f };
	boatBox.Density = 1.0f;

	scene.OnRuntimeStart();
	assert(scene.IsPhysics2DRunning());

	for (int i = 0; i < 60; ++i)
	{
		scene.OnFixedUpdate(Timestep(0.016f));
	}

	assert(boatT.Location.y > -1.5f && boatT.Location.y < 0.5f);

	scene.OnRuntimeStop();
	assert(!scene.IsPhysics2DRunning());

	std::cout << "[PASS] TestBuoyancyEffector2DFloatingSimulation\n";
}

static void TestSurfaceEffector2DConveyorSimulation()
{
	WorldContext context;
	Scene scene(context);

	Entity conveyor = scene.CreateEntityShell("Conveyor");
	auto& convT = conveyor.AddComponent<TransformComponent>();
	convT.Location = { 0.0f, 0.0f, 0.0f };
	auto& convRb = conveyor.AddComponent<RigidBody2DComponent>();
	convRb.Type = RigidBody2DComponent::BodyType::Static;
	auto& convBox = conveyor.AddComponent<BoxCollider2DComponent>();
	convBox.Size = { 10.0f, 0.5f };
	convBox.Friction = 0.8f;
	convBox.IsSensor = false;
	auto& surf = conveyor.AddComponent<SurfaceEffector2DComponent>();
	surf.Speed = 5.0f;
	surf.ForceScale = 1.0f;

	Entity cargo = scene.CreateEntityShell("Cargo");
	auto& cargoT = cargo.AddComponent<TransformComponent>();
	cargoT.Location = { 0.0f, 1.2f, 0.0f };
	auto& cargoRb = cargo.AddComponent<RigidBody2DComponent>();
	cargoRb.Type = RigidBody2DComponent::BodyType::Dynamic;
	auto& cargoBox = cargo.AddComponent<BoxCollider2DComponent>();
	cargoBox.Size = { 0.3f, 0.3f };
	cargoBox.Friction = 0.8f;
	cargoBox.Density = 1.0f;

	scene.OnRuntimeStart();
	assert(scene.IsPhysics2DRunning());

	for (int i = 0; i < 40; ++i)
	{
		scene.OnFixedUpdate(Timestep(0.016f));
	}

	b2BodyId cargoBody = scene.GetPhysicsBody2D(cargo);
	assert(b2Body_IsValid(cargoBody));
	const b2Vec2 vel = b2Body_GetLinearVelocity(cargoBody);
	assert(vel.x > 0.0f);
	assert(cargoT.Location.x > 0.0f);

	scene.OnRuntimeStop();
	assert(!scene.IsPhysics2DRunning());

	std::cout << "[PASS] TestSurfaceEffector2DConveyorSimulation\n";
}

static void TestPlatformDropThrough()
{
	WorldContext context;
	Scene scene(context);

	Entity platform = scene.CreateEntityShell("OneWayPlatform");
	auto& platT = platform.AddComponent<TransformComponent>();
	platT.Location = { 0.0f, 2.0f, 0.0f };
	auto& platRb = platform.AddComponent<RigidBody2DComponent>();
	platRb.Type = RigidBody2DComponent::BodyType::Static;
	auto& platBox = platform.AddComponent<BoxCollider2DComponent>();
	platBox.Size = { 3.0f, 0.2f };
	auto& effector = platform.AddComponent<PlatformEffector2DComponent>();
	effector.OneWay = true;
	effector.SurfaceArc = 180.0f;

	Entity character = scene.CreateEntityShell("Player");
	auto& charT = character.AddComponent<TransformComponent>();
	charT.Location = { 0.0f, 2.35f, 0.0f };
	auto& charRb = character.AddComponent<RigidBody2DComponent>();
	charRb.Type = RigidBody2DComponent::BodyType::Dynamic;
	auto& charBox = character.AddComponent<BoxCollider2DComponent>();
	charBox.Size = { 0.3f, 0.3f };
	charBox.Density = 1.0f;

	assert(!scene.IsPlatformDropThroughActive(platform, character));

	scene.RegisterPlatformDropThrough(platform, character, 0.5f);
	assert(scene.IsPlatformDropThroughActive(platform, character));

	scene.OnRuntimeStart();
	assert(scene.IsPhysics2DRunning());

	for (int i = 0; i < 10; ++i)
	{
		scene.OnFixedUpdate(Timestep(0.016f));
	}
	assert(scene.IsPlatformDropThroughActive(platform, character));

	for (int i = 0; i < 30; ++i)
	{
		scene.OnFixedUpdate(Timestep(0.016f));
	}
	assert(!scene.IsPlatformDropThroughActive(platform, character));

	assert(charT.Location.y < 2.0f);

	scene.OnRuntimeStop();
	assert(!scene.IsPhysics2DRunning());

	std::cout << "[PASS] TestPlatformDropThrough\n";
}

static void TestCompositeCollider2D()
{
	WorldContext context;
	Scene scene(context);

	Entity parent = scene.CreateEntityShell("CompositeParent");
	auto& parentT = parent.AddComponent<TransformComponent>();
	parentT.Location = { 0.0f, 5.0f, 0.0f };
	auto& parentRb = parent.AddComponent<RigidBody2DComponent>();
	parentRb.Type = RigidBody2DComponent::BodyType::Dynamic;
	auto& comp = parent.AddComponent<CompositeCollider2DComponent>();
	comp.Density = 2.0f;
	comp.Friction = 0.7f;
	comp.Restitution = 0.3f;
	comp.IsSensor = false;

	Entity childBox = scene.CreateEntityShell("ChildBox");
	auto& c1T = childBox.AddComponent<TransformComponent>();
	c1T.Location = { 1.5f, 0.0f, 0.0f };
	auto& c1Rb = childBox.AddComponent<RigidBody2DComponent>();
	c1Rb.Type = RigidBody2DComponent::BodyType::Dynamic;
	auto& c1Box = childBox.AddComponent<BoxCollider2DComponent>();
	c1Box.Size = { 0.5f, 0.5f };
	Hierarchy::SetParent(scene.GetRegistry(), childBox, parent);

	Entity childCircle = scene.CreateEntityShell("ChildCircle");
	auto& c2T = childCircle.AddComponent<TransformComponent>();
	c2T.Location = { -1.5f, 0.0f, 0.0f };
	auto& c2Circle = childCircle.AddComponent<CircleCollider2DComponent>();
	c2Circle.Radius = 0.5f;
	Hierarchy::SetParent(scene.GetRegistry(), childCircle, parent);

	Entity childPoly = scene.CreateEntityShell("ChildPoly");
	auto& c3T = childPoly.AddComponent<TransformComponent>();
	c3T.Location = { 0.0f, 1.0f, 0.0f };
	auto& c3Poly = childPoly.AddComponent<PolygonCollider2DComponent>();
	c3Poly.SetPoints({
		{ -0.5f, -0.5f },
		{  0.5f, -0.5f },
		{  0.0f,  0.5f }
	});
	Hierarchy::SetParent(scene.GetRegistry(), childPoly, parent);

	scene.OnRuntimeStart();
	assert(scene.IsPhysics2DRunning());

	b2BodyId parentBody = scene.GetPhysicsBody2D(parent);
	assert(b2Body_IsValid(parentBody));

	assert(!b2Body_IsValid(scene.GetPhysicsBody2D(childBox)));
	assert(!b2Body_IsValid(scene.GetPhysicsBody2D(childCircle)));
	assert(!b2Body_IsValid(scene.GetPhysicsBody2D(childPoly)));

	const int shapeCount = b2Body_GetShapeCount(parentBody);
	assert(shapeCount == 3);

	b2ShapeId shapes[4];
	const int fetched = b2Body_GetShapes(parentBody, shapes, 4);
	assert(fetched == 3);
	for (int i = 0; i < fetched; ++i)
	{
		assert(std::fabs(b2Shape_GetDensity(shapes[i]) - comp.Density) < 1e-4f);
		assert(std::fabs(b2Shape_GetFriction(shapes[i]) - comp.Friction) < 1e-4f);
		assert(std::fabs(b2Shape_GetRestitution(shapes[i]) - comp.Restitution) < 1e-4f);
	}

	for (int i = 0; i < 10; ++i)
	{
		scene.OnFixedUpdate(Timestep(0.016f));
	}
	assert(parentT.Location.y < 5.0f);

	scene.OnRuntimeStop();
	assert(!scene.IsPhysics2DRunning());

	std::cout << "[PASS] TestCompositeCollider2D\n";
}

int main()
{
	Log::Init();
	std::cout << "Running WorldPhysics2DExtensionsTests...\n";

	TestPolygonDecomposition();
	TestPolygonAndChainPhysicsSimulation();
	TestPlatformEffectorOneWay();
	TestJoints2DComponentPODAndDefaults();
	TestRevoluteJoint2DPendulumSimulation();
	TestDistanceJoint2DSimulation();
	TestPrismaticAndWheelJointsLifecycle();
	TestEffectors2DComponentPODAndDefaults();
	TestAreaEffector2DWindSimulation();
	TestBuoyancyEffector2DFloatingSimulation();
	TestSurfaceEffector2DConveyorSimulation();
	TestPlatformDropThrough();
	TestCompositeCollider2D();

	std::cout << "All WorldPhysics2DExtensionsTests passed successfully.\n";
	return 0;
}
