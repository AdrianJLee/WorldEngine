//
#include "wldpch.h"
#include "World/Core/WorldContext.h"
#include "World/Gameplay/Runtime/GameApp.h"
#include "World/Physics/PhysicsEvents.h"
#include "World/Renderer/TransformInterpolation.h"
#include "World/Scene/Hierarchy.h"
#include "World/Renderer/FrameExtract.h"
#include "World/Renderer/SceneRenderer.h"
#include "World/Scene/Components.h"
#include "World/Scene/Entity.h"
#include "World/Scene/Scene.h"

#include <box2d/box2d.h>

#include <glm/gtc/quaternion.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <string>

namespace
{
	using namespace World;

	void Check(bool condition, const char* expression, int line)
	{
		if (!condition)
			throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + expression);
	}
#define CHECK(expression) Check(static_cast<bool>(expression), #expression, __LINE__)

	constexpr float kFixedStep = 1.0f / 60.0f;

	WorldContext& TestContext()
	{
		static WorldContext context;
		return context;
	}

	bool NearlyEqual(const glm::mat4& a, const glm::mat4& b, float epsilon = 1e-5f)
	{
		for (int column = 0; column < 4; ++column)
			for (int row = 0; row < 4; ++row)
				if (std::fabs(a[column][row] - b[column][row]) > epsilon) return false;
		return true;
	}

	Entity AddBox2D(Scene& scene, const char* name, const glm::vec3& location, RigidBody2DComponent::BodyType type,
		const glm::vec2& halfExtents)
	{
		Entity entity = Entity::CreateEntity(&scene, name);
		entity.AddComponent<TransformComponent>(location, glm::vec3(0.0f), glm::vec3(1.0f));
		RigidBody2DComponent& body = entity.AddComponent<RigidBody2DComponent>();
		body.Type = type;
		BoxCollider2DComponent& collider = entity.AddComponent<BoxCollider2DComponent>();
		collider.Size = halfExtents;
		collider.Restitution = 0.0f;
		return entity;
	}

	void InterpolationMathIsCorrect()
	{
		const glm::mat4 start = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 10.0f, 0.0f));
		const glm::mat4 end = glm::translate(glm::mat4(1.0f), glm::vec3(4.0f, 2.0f, 0.0f));

		CHECK(InterpolateRigidTransform(start, end, 0.0f) == start);
		CHECK(InterpolateRigidTransform(start, end, 1.0f) == end);
		CHECK(InterpolateRigidTransform(start, end, -3.0f) == start);
		CHECK(InterpolateRigidTransform(start, end, 7.0f) == end);

		const glm::mat4 middle = InterpolateRigidTransform(start, end, 0.5f);
		CHECK(NearlyEqual(middle, glm::translate(glm::mat4(1.0f), glm::vec3(2.0f, 6.0f, 0.0f))));

		const glm::mat4 rotatedEnd = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, 0.0f))
			* glm::mat4_cast(glm::angleAxis(glm::radians(90.0f), glm::vec3(0.0f, 1.0f, 0.0f)));
		const glm::mat4 halfRotation = InterpolateRigidTransform(glm::mat4(1.0f), rotatedEnd, 0.5f);
		const glm::vec3 forward = glm::vec3(halfRotation * glm::vec4(0.0f, 0.0f, 1.0f, 0.0f));
		CHECK(std::fabs(forward.x - 0.70710678f) < 1e-4f);
		CHECK(std::fabs(forward.z - 0.70710678f) < 1e-4f);

		glm::mat4 scaledEnd = glm::translate(glm::mat4(1.0f), glm::vec3(4.0f, 0.0f, 0.0f));
		scaledEnd[0] *= 3.0f;
		scaledEnd[1] *= 3.0f;
		scaledEnd[2] *= 3.0f;
		const glm::mat4 scaledMiddle = InterpolateRigidTransform(glm::mat4(1.0f), scaledEnd, 0.5f);
		CHECK(std::fabs(glm::length(glm::vec3(scaledMiddle[0])) - 3.0f) < 1e-4f);
		CHECK(std::fabs(scaledMiddle[3][0] - 2.0f) < 1e-5f);
	}

	void InterpolationDoesNotChangeAuthoritativeState()
	{
		const auto run = [](bool interpolation) -> std::pair<glm::vec2, glm::mat4>
		{
			Ref<Scene> scene = CreateRef<Scene>(TestContext());
			Entity ground = AddBox2D(*scene, "Ground", { 0.0f, 0.0f, 0.0f }, RigidBody2DComponent::BodyType::Static, { 2.0f, 0.5f });
			Entity box = AddBox2D(*scene, "Box", { 0.0f, 4.0f, 0.0f }, RigidBody2DComponent::BodyType::Dynamic, { 0.25f, 0.25f });
			(void)ground;
			scene->SetPhysicsInterpolationEnabled(interpolation);
			scene->OnRuntimeStart();
			for (int step = 0; step < 120; ++step)
			{
				scene->SetFixedStepAlpha(static_cast<float>(step % 2) * 0.5f);
				scene->OnFixedUpdate(Timestep(kFixedStep));
				scene->OnUpdateRuntime(Timestep(kFixedStep));
			}
			const b2Vec2 position = b2Body_GetPosition(scene->GetPhysicsBody2D(box));
			const glm::mat4 transform = box.GetComponent<TransformComponent>().GetLocalMatrix();
			scene->OnRuntimeStop();
			return { glm::vec2(position.x, position.y), transform };
		};

		const auto withInterpolation = run(true);
		const auto withoutInterpolation = run(false);
		std::printf("[info] authoritative: y %.9g vs %.9g\n",
			static_cast<double>(withInterpolation.first.y), static_cast<double>(withoutInterpolation.first.y));
		CHECK(withInterpolation.first == withoutInterpolation.first);
		CHECK(withInterpolation.second == withoutInterpolation.second);
	}

	void InterpolationStateIsRecordedOnlyWhenEnabled()
	{
		const auto stateCount = [](bool interpolation) -> int
		{
			Ref<Scene> scene = CreateRef<Scene>(TestContext());
			AddBox2D(*scene, "Box", { 0.0f, 4.0f, 0.0f }, RigidBody2DComponent::BodyType::Dynamic, { 0.25f, 0.25f });
			scene->SetPhysicsInterpolationEnabled(interpolation);
			scene->OnRuntimeStart();
			for (int step = 0; step < 5; ++step)
				scene->OnFixedUpdate(Timestep(kFixedStep));
			const Scene& readOnlyScene = *scene;
			int count = 0;
			for (const entt::entity entity : readOnlyScene.GetRegistry().view<PhysicsInterpolationState>())
			{
				(void)entity;
				++count;
			}
			scene->OnRuntimeStop();
			return count;
		};

		const int enabled = stateCount(true);
		const int disabled = stateCount(false);
		std::printf("[info] interpolation state: enabled=%d disabled=%d\n", enabled, disabled);
		CHECK(enabled >= 1);
		CHECK(disabled == 0);
	}

	void HierarchyInterpolationComposesLocals()
	{
		Ref<Scene> scene = CreateRef<Scene>(TestContext());
		scene->SetPhysicsInterpolationEnabled(true);

		Entity parent = Entity::CreateEntity(scene.get(), "PhysicsParent");
		parent.AddComponent<TransformComponent>(glm::vec3(0.0f, 5.0f, 0.0f), glm::vec3(0.0f), glm::vec3(1.0f));
		RigidBody3DComponent& body = parent.AddComponent<RigidBody3DComponent>();
		body.Type = RigidBody3DComponent::MotionType::Dynamic;
		parent.AddComponent<BoxCollider3DComponent>().HalfExtents = { 0.5f, 0.5f, 0.5f };

		Entity child = Entity::CreateEntity(scene.get(), "Child");
		child.AddComponent<TransformComponent>(glm::vec3(1.0f, 0.0f, 0.0f), glm::vec3(0.0f), glm::vec3(1.0f));
		CHECK(Hierarchy::SetParent(scene->GetRegistry(), static_cast<entt::entity>(child),
			static_cast<entt::entity>(parent)));

		scene->OnRuntimeStart();
		for (int step = 0; step < 20; ++step)
			scene->OnFixedUpdate(Timestep(kFixedStep));

		const entt::entity parentHandle = static_cast<entt::entity>(parent);
		const entt::entity childHandle = static_cast<entt::entity>(child);
		const entt::registry& registry = static_cast<const Scene&>(*scene).GetRegistry();
		const auto* parentState = registry.try_get<PhysicsInterpolationState>(parentHandle);
		CHECK(parentState != nullptr && parentState->Valid);
		const TransformComponent& parentTransform = registry.get<TransformComponent>(parentHandle);
		const glm::mat4 parentCurLocal = parentTransform.GetLocalMatrix();
		const glm::mat4 childLocal = registry.get<TransformComponent>(childHandle).GetLocalMatrix();

		scene->BeginFrame();
		scene->EnsureInterpolatedWorldTransforms(0.5f);

		const FrameExtract& extract = scene->RenderExtract();
		const auto found = extract.InterpolatedIndex.find(childHandle);
		CHECK(found != extract.InterpolatedIndex.end());
		const glm::mat4 childRender = extract.InterpolatedModels[found->second];

		const glm::mat4 expected = InterpolateRigidTransform(parentState->PreviousLocation,
			parentState->PreviousRotation, parentState->PreviousScale, parentTransform.Location,
			parentTransform.Rotation, parentTransform.Scale, 0.5f) * childLocal;
		const auto* parentWorld = registry.try_get<WorldTransformComponent>(parentHandle);
		const glm::mat4 naive = (parentWorld ? parentWorld->Matrix : parentCurLocal) * childLocal;
		std::printf("[info] hierarchy interp: child matches composed=%d, differs from naive=%d\n",
			NearlyEqual(childRender, expected) ? 1 : 0, NearlyEqual(childRender, naive) ? 0 : 1);
		CHECK(NearlyEqual(childRender, expected));
		CHECK(!NearlyEqual(childRender, naive));

		scene->OnRuntimeStop();
	}

	//
	//
	void SpriteResolveUsesInterpolation2D()
	{
		Ref<Scene> scene = CreateRef<Scene>(TestContext());
		scene->SetPhysicsInterpolationEnabled(true);

		Entity sprite = Entity::CreateEntity(scene.get(), "PhysicsSprite");
		sprite.AddComponent<TransformComponent>(glm::vec3(0.0f, 10.0f, 0.0f), glm::vec3(0.0f), glm::vec3(1.0f));
		sprite.AddComponent<SpriteComponent>();
		const entt::entity handle = static_cast<entt::entity>(sprite);

		entt::registry& registry = scene->GetRegistry();
		PhysicsInterpolationState& state = registry.emplace<PhysicsInterpolationState>(handle);
		state.PreviousLocation = glm::vec3(0.0f, 0.0f, 0.0f);
		state.PreviousRotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
		state.PreviousScale = glm::vec3(1.0f);
		state.Valid = true;

		const glm::mat4 local = registry.get<TransformComponent>(handle).GetLocalMatrix();
		scene->BeginFrame();
		scene->EnsureInterpolatedWorldTransforms(0.5f);

		const glm::mat4* resolved = SceneRenderer::ResolveSpriteRenderMatrix(*scene, handle, local);
		CHECK(resolved != nullptr);
		std::printf("[info] 2D sprite resolve: y=%.4f (expect 5.0; authoritative=10)\n",
			static_cast<double>((*resolved)[3][1]));
		CHECK(std::fabs((*resolved)[3][1] - 5.0f) < 1e-4f);
		CHECK(std::fabs((*resolved)[3][1] - local[3][1]) > 1.0f);

		scene->SetPhysicsInterpolationEnabled(false);
		scene->BeginFrame();
		const glm::mat4* plain = SceneRenderer::ResolveSpriteRenderMatrix(*scene, handle, local);
		CHECK(std::fabs((*plain)[3][1] - 10.0f) < 1e-4f);
	}

	void GameAppAlphaMatchesAccumulatorRemainder()
	{
		Gameplay::GameAppDesc desc;
		desc.ProjectId = "peks-p6";
		desc.FixedStepHz = 60;
		desc.MaxFixedStepsPerFrame = 4;
		Gameplay::GameApp::Create(desc);
		Gameplay::GameApp& app = Gameplay::GameApp::Get();
		app.SetPhaseCallbacks(Gameplay::GameApp::PhaseCallback(), Gameplay::GameApp::PhaseCallback(),
			Gameplay::GameApp::PhaseCallback());

		app.Tick(Timestep(1.0f / 60.0f));
		const float exact = app.LastFixedStepAlpha();
		app.Tick(Timestep(1.0f / 120.0f));
		const float half = app.LastFixedStepAlpha();
		std::printf("[info] alpha: exact=%.6f half=%.6f\n", static_cast<double>(exact), static_cast<double>(half));
		CHECK(std::fabs(exact) < 1e-5f);
		CHECK(std::fabs(half - 0.5f) < 1e-3f);

		Gameplay::GameApp::Shutdown();
	}
}

int main()
{
	try
	{
		const std::pair<const char*, void (*)()> tests[] = {
			{ "interpolation math (endpoints/midpoint/rotation/scale)", InterpolationMathIsCorrect },
			{ "interpolation does not change authoritative state", InterpolationDoesNotChangeAuthoritativeState },
			{ "interpolation state recorded only when enabled", InterpolationStateIsRecordedOnlyWhenEnabled },
			{ "hierarchy: interpolated local composes into child render matrix", HierarchyInterpolationComposesLocals },
			{ "2D sprite resolve uses physics interpolation", SpriteResolveUsesInterpolation2D },
			{ "GameApp alpha matches accumulator remainder", GameAppAlphaMatchesAccumulatorRemainder },
		};
		int failures = 0;
		for (const auto& [name, test] : tests)
		{
			try { test(); std::printf("[PASS] %s\n", name); }
			catch (const std::exception& error) { ++failures; std::fprintf(stderr, "[FAIL] %s: %s\n", name, error.what()); }
			catch (...) { ++failures; std::fprintf(stderr, "[FAIL] %s: unknown exception\n", name); }
		}
		if (failures == 0)
			std::printf("World.TransformInterpolation: all checks passed\n");
		else
			std::fprintf(stderr, "World.TransformInterpolation: %d group(s) failed\n", failures);
		return failures == 0 ? 0 : 1;
	}
	catch (const std::exception& error)
	{
		std::fprintf(stderr, "World.TransformInterpolation: fatal: %s\n", error.what());
		return 1;
	}
}
