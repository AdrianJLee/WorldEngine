#pragma once

#include "World/Core/Core.h"
#include "World/Renderer/Material.h"
#include "World/Renderer/Mesh.h"
#include "World/Renderer/Renderer3D.h"

#include <cstdint>
#include <entt.hpp>
#include <glm/glm.hpp>
#include <unordered_map>
#include <vector>

namespace World
{
	struct FrameMeshDraw
	{
		entt::entity Entity = entt::null;
		const glm::mat4* Model = nullptr;
		Ref<Mesh> MeshAsset;
		uint32_t SubmeshIndex = UINT32_MAX;
		Ref<Material> MaterialAsset;
		glm::vec4 Color { 1.0f };
		bool Transparent = false;
		bool Skinned = false;
		const std::vector<glm::mat4>* Palette = nullptr;
		glm::vec3 WorldMin { 0.0f };
		glm::vec3 WorldMax { 0.0f };
	};

	struct FrameExtract
	{
		std::vector<FrameMeshDraw> Draws;
		LightRig Lights;
		std::vector<glm::mat4> InterpolatedModels;
		std::unordered_map<entt::entity, uint32_t> InterpolatedIndex;
		glm::vec3 BoundsMin { 0.0f };
		glm::vec3 BoundsMax { 0.0f };
		bool HasBounds = false;

		void Clear()
		{
			Draws.clear();
			InterpolatedModels.clear();
			InterpolatedIndex.clear();
			Lights = LightRig {};
			BoundsMin = glm::vec3(0.0f);
			BoundsMax = glm::vec3(0.0f);
			HasBounds = false;
		}
	};
}
