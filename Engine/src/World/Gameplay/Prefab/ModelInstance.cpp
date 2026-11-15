#include "wldpch.h"
#include "World/Core/StringPool.h"
#include "World/Gameplay/Prefab/ModelInstance.h"

#include "World/Renderer/Mesh.h"
#include "World/Scene/Components.h"
#include "World/Scene/Hierarchy.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

namespace World::Gameplay
{
	ModelInstanceResult InstantiateModelDetailed(const std::string& modelPath, Scene& scene,
		entt::entity parent, std::string* error)
	{
		ModelInstanceResult result;
		const Ref<Mesh> mesh = Mesh::LoadWModel(modelPath, error);
		if (!mesh)
			return result;

		entt::registry& registry = scene.GetRegistry();
		const std::vector<MeshNode>& nodes = mesh->GetNodes();

		if (nodes.empty())
		{
			const entt::entity handle = registry.create();
			registry.emplace_or_replace<UUIDComponent>(handle, UUID());
			registry.emplace_or_replace<TagComponent>(handle, mesh->GetDesc().DebugName);
			registry.emplace_or_replace<TransformComponent>(handle, TransformComponent());
			MeshRendererComponent renderer;
			renderer.Mesh.Path = StringPool::Get().InternPath(modelPath);
			renderer.MeshIndex = 0;
			registry.emplace_or_replace<MeshRendererComponent>(handle, renderer);
			if (parent != entt::null && registry.valid(parent))
				Hierarchy::SetParent(registry, handle, parent);
			Hierarchy::UpdateWorldTransforms(registry);
			result.Root = Entity(&scene, handle);
			result.EntityCount = 1;
			return result;
		}

		std::vector<entt::entity> handles(nodes.size(), static_cast<entt::entity>(entt::null));
		for (size_t index = 0; index < nodes.size(); ++index)
		{
			const MeshNode& node = nodes[index];
			const entt::entity handle = registry.create();
			handles[index] = handle;
			registry.emplace_or_replace<UUIDComponent>(handle, UUID());
			registry.emplace_or_replace<TagComponent>(handle,
				node.Name.empty() ? ("Node " + std::to_string(index)) : node.Name);

			TransformComponent transform;
			transform.Location = node.Translation;
			transform.Rotation = node.Rotation;
			transform.Scale = node.Scale;
			transform.RecalculateTransform();
			registry.emplace_or_replace<TransformComponent>(handle, transform);

			if (node.MeshIndex >= 0)
			{
				MeshRendererComponent renderer;
				renderer.Mesh.Path = StringPool::Get().InternPath(modelPath);
				renderer.MeshIndex = node.MeshIndex;
				registry.emplace_or_replace<MeshRendererComponent>(handle, renderer);
			}
		}

		for (size_t index = 0; index < nodes.size(); ++index)
		{
			const int32_t parentIndex = nodes[index].Parent;
			if (parentIndex < 0 || static_cast<size_t>(parentIndex) >= handles.size())
				continue;
			Hierarchy::SetParent(registry, handles[index], handles[static_cast<size_t>(parentIndex)]);
		}
		if (parent != entt::null && registry.valid(parent))
		{
			for (size_t index = 0; index < nodes.size(); ++index)
				if (nodes[index].Parent < 0)
					Hierarchy::SetParent(registry, handles[index], parent);
		}
		Hierarchy::UpdateWorldTransforms(registry);

		for (size_t index = 0; index < nodes.size(); ++index)
		{
			if (nodes[index].Parent < 0)
			{
				result.Root = Entity(&scene, handles[index]);
				break;
			}
		}
		if (!result.Root.IsValid())
			result.Root = Entity(&scene, handles.front());
		result.EntityCount = static_cast<uint32_t>(handles.size());
		return result;
	}

	uint32_t InstantiateModel(const std::string& modelPath, Scene& scene, entt::entity parent,
		std::string* error)
	{
		return InstantiateModelDetailed(modelPath, scene, parent, error).EntityCount;
	}
}
