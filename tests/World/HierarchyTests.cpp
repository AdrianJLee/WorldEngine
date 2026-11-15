#include "World/Core/WorldContext.h"
#include "World/Scene/Components.h"
#include "World/Scene/Hierarchy.h"
#include "World/Scene/Scene.h"
#include "World/Scene/SceneSerializer.h"

#include <glm/gtc/matrix_transform.hpp>

#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <string>

namespace
{
	void Check(bool condition, const char* expression, int line)
	{
		if (!condition)
			throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + expression);
	}
#define CHECK(expression) Check(static_cast<bool>(expression), #expression, __LINE__)

	bool NearVec(const glm::vec3& a, const glm::vec3& b, float tolerance = 1e-4f)
	{
		return glm::length(a - b) < tolerance;
	}
}

int main()
{
	try
	{
		using namespace World;

		WorldContext context;
		Scene scene(context);
		auto& registry = scene.GetRegistry();

		{
			static_assert(sizeof(TransformComponent) == 48, "TransformComponent must be exactly 48 bytes");
			static_assert(std::is_trivially_copyable_v<TransformComponent>, "TransformComponent must be trivially copyable");
			CHECK(sizeof(TransformComponent) == 48);

			TransformComponent tc;
			CHECK(tc.IsDirty());
			tc.ClearDirty();
			CHECK(!tc.IsDirty());
			tc.SetLocation(glm::vec3(1.0f, 2.0f, 3.0f));
			CHECK(tc.IsDirty());

			const glm::mat4 m2d = TransformSystem::Compose2D(10.0f, 20.0f, 0.0f, 2.0f, 3.0f, 0.0f);
			CHECK(NearVec(glm::vec3(m2d[3]), glm::vec3(10.0f, 20.0f, 0.0f)));
			CHECK(NearVec(glm::vec3(m2d[0]), glm::vec3(2.0f, 0.0f, 0.0f)));
			CHECK(NearVec(glm::vec3(m2d[1]), glm::vec3(0.0f, 3.0f, 0.0f)));
		}

		const entt::entity parent = registry.create();
		registry.emplace<UUIDComponent>(parent, UUID());
		registry.emplace<TagComponent>(parent, "Parent");
		registry.emplace<TransformComponent>(parent,
			TransformComponent(glm::vec3(1.0f, 0.0f, 0.0f)));
		const entt::entity child = registry.create();
		registry.emplace<UUIDComponent>(child, UUID());
		registry.emplace<TagComponent>(child, "Child");
		registry.emplace<TransformComponent>(child,
			TransformComponent(glm::vec3(0.0f, 2.0f, 0.0f)));

		{
			CHECK(Hierarchy::SetParent(registry, child, parent));
			CHECK(Hierarchy::GetDepth(registry, child) == 1);
			CHECK(glm::length(glm::vec3(registry.get<HierarchyComponent>(child).Parent == parent
				? 1.0f : 0.0f)) > 0.5f);
			CHECK(Hierarchy::UpdateWorldTransforms(registry) == 2);
			const glm::vec3 childWorld = glm::vec3(registry.get<WorldTransformComponent>(child).Matrix[3]);
			CHECK(NearVec(childWorld, glm::vec3(1.0f, 2.0f, 0.0f)));
			const glm::vec3 parentWorld = glm::vec3(registry.get<WorldTransformComponent>(parent).Matrix[3]);
			CHECK(NearVec(parentWorld, glm::vec3(1.0f, 0.0f, 0.0f)));
		}

		{
			auto& parentTransform = registry.get<TransformComponent>(parent);
			parentTransform.SetTransform(glm::vec3(1.0f, 0.0f, 0.0f), glm::vec3(0.0f, 0.0f, 90.0f),
				glm::vec3(1.0f));
			auto& childTransform = registry.get<TransformComponent>(child);
			childTransform.SetTransform(glm::vec3(1.0f, 0.0f, 0.0f), glm::vec3(0.0f), glm::vec3(1.0f));

			Hierarchy::UpdateWorldTransforms(registry);
			const glm::mat4 expected = registry.get<WorldTransformComponent>(parent).Matrix *
				registry.get<TransformComponent>(child).GetLocalMatrix();
			const glm::vec3 childWorld = glm::vec3(registry.get<WorldTransformComponent>(child).Matrix[3]);
			CHECK(NearVec(childWorld, glm::vec3(expected[3]), 1e-4f));
			CHECK(!NearVec(childWorld, glm::vec3(1.0f, 0.0f, 0.0f), 1e-3f));
		}

		{
			registry.get<HierarchyComponent>(child).InheritTransform = false;
			Hierarchy::UpdateWorldTransforms(registry);
			const glm::vec3 childWorld = glm::vec3(registry.get<WorldTransformComponent>(child).Matrix[3]);
			CHECK(NearVec(childWorld, glm::vec3(1.0f, 0.0f, 0.0f)));
			registry.get<HierarchyComponent>(child).InheritTransform = true;
		}

		entt::entity other = entt::null;
		{
			CHECK(!Hierarchy::SetParent(registry, parent, child));
			CHECK(registry.get<HierarchyComponent>(parent).Parent == entt::null);
			CHECK(!Hierarchy::SetParent(registry, parent, parent));
			other = registry.create();
			registry.emplace<UUIDComponent>(other, UUID());
			registry.emplace<TagComponent>(other, "Other");
			registry.emplace<TransformComponent>(other, TransformComponent(glm::vec3(5.0f, 0.0f, 0.0f)));
			CHECK(Hierarchy::SetParent(registry, parent, other));
			CHECK(Hierarchy::GetDepth(registry, child) == 2);
			Hierarchy::UpdateWorldTransforms(registry);
			const glm::mat4 grandExpected = registry.get<WorldTransformComponent>(parent).Matrix *
				registry.get<TransformComponent>(child).GetLocalMatrix();
			const glm::vec3 grandChild = glm::vec3(registry.get<WorldTransformComponent>(child).Matrix[3]);
			CHECK(NearVec(grandChild, glm::vec3(grandExpected[3]), 1e-4f));
		}

		{
			Hierarchy::ClearParent(registry, parent);
			CHECK(registry.get<HierarchyComponent>(parent).Parent == entt::null);
			CHECK(Hierarchy::ChildrenOf(registry, other).empty());
			Hierarchy::UpdateWorldTransforms(registry);
			const glm::vec3 childWorld = glm::vec3(registry.get<WorldTransformComponent>(child).Matrix[3]);
			const glm::mat4 detachExpected = registry.get<WorldTransformComponent>(parent).Matrix *
				registry.get<TransformComponent>(child).GetLocalMatrix();
			CHECK(NearVec(childWorld, glm::vec3(detachExpected[3]), 1e-4f));
			const glm::vec3 parentWorld = glm::vec3(registry.get<WorldTransformComponent>(parent).Matrix[3]);
			CHECK(NearVec(parentWorld, glm::vec3(1.0f, 0.0f, 0.0f), 1e-4f));
		}

		{
			const std::filesystem::path path =
				std::filesystem::temp_directory_path() / "worldengine-hierarchy-test.wd";
			{
				SceneSerializer writer(Ref<Scene>(&scene, [](Scene*) {}));
				CHECK(writer.Serialize(path.string()));
			}

			Ref<Scene> loaded = CreateRef<Scene>(context);
			SceneSerializer loader(loaded);
			CHECK(loader.Deserialize(path.string()));
			CHECK(loader.GetLastError().empty());

			auto& loadedRegistry = loaded->GetRegistry();
			entt::entity loadedParent = entt::null;
			entt::entity loadedChild = entt::null;
			for (const auto entity : loadedRegistry.view<HierarchyComponent>())
			{
				const auto& hierarchy = loadedRegistry.get<HierarchyComponent>(entity);
				if (hierarchy.Parent == entt::null)
					loadedParent = entity;
				else
					loadedChild = entity;
			}
			CHECK(loadedParent != entt::null);
			CHECK(loadedChild != entt::null);
			CHECK(loadedRegistry.get<HierarchyComponent>(loadedChild).Parent == loadedParent);
			const auto& loadedChildren = Hierarchy::ChildrenOf(loadedRegistry, loadedParent);
			CHECK(loadedChildren.size() == 1);
			CHECK(loadedChildren[0] == loadedChild);
			const glm::mat4 expected = loadedRegistry.get<WorldTransformComponent>(loadedParent).Matrix *
				loadedRegistry.get<TransformComponent>(loadedChild).GetLocalMatrix();
			const glm::vec3 loadedChildWorld =
				glm::vec3(loadedRegistry.get<WorldTransformComponent>(loadedChild).Matrix[3]);
			CHECK(NearVec(loadedChildWorld, glm::vec3(expected[3]), 1e-3f));
			std::filesystem::remove(path);
		}
		{
			entt::entity previous = entt::null;
			entt::entity last = entt::null;
			for (int i = 0; i < 64; ++i)
			{
				const entt::entity node = registry.create();
				registry.emplace<TransformComponent>(node, TransformComponent(glm::vec3(0.0f, 1.0f, 0.0f)));
				if (previous != entt::null)
					CHECK(Hierarchy::SetParent(registry, node, previous));
				previous = node;
				last = node;
			}
			CHECK(Hierarchy::GetDepth(registry, last) == 63);
			CHECK(Hierarchy::UpdateWorldTransforms(registry) >= 66);
			const glm::vec3 lastWorld = glm::vec3(registry.get<WorldTransformComponent>(last).Matrix[3]);
			CHECK(NearVec(lastWorld, glm::vec3(0.0f, 64.0f, 0.0f), 1e-2f));

			registry.destroy(previous);
			CHECK(Hierarchy::UpdateWorldTransforms(registry) >= 1);
		}

		std::printf("World.Hierarchy: all checks passed\n");
		return 0;
	}
	catch (const std::exception& error)
	{
		std::fprintf(stderr, "World.Hierarchy FAILED: %s\n", error.what());
		return 1;
	}
}
