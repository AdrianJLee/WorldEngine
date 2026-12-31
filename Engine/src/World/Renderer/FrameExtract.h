#pragma once

#include "World/Core/Core.h"
#include "World/Renderer/Material.h"
#include "World/Renderer/MaterialSlotRuntime.h"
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
		bool AlphaMasked = false;
		bool Skinned = false;
		uint8_t SkinningMode = 0;
		uint8_t LodFadeByte = 0;
		bool ApplyMorphToShadow = true;
		bool WorldSpaceCloth = false;
		// Source identity survives a change of geometry (LOD, simulated garment).
		// A replacement garment draws static vertices even for a skinned source.
		bool SourceSkinned = false;
		bool DeformedSource = false;
		int32_t SourceMeshIndex = -1;
		int32_t SourceMaterialSlot = -1;
		const std::vector<glm::mat4>* Palette = nullptr;
		const std::vector<float>* MorphWeights = nullptr;
		glm::vec3 WorldMin { 0.0f };
		glm::vec3 WorldMax { 0.0f };

		void SetMaterial(const Ref<Material>& material)
		{
			MaterialAsset = material;
			Transparent = material ? IsTranslucentBlendMode(material->GetDesc().BlendMode) : Color.a < 0.999f;
			AlphaMasked = material && material->GetDesc().BlendMode == MaterialBlendMode::Masked;
		}

		void ApplySlotPreview(const SceneRenderer* view, const Scene* scene)
		{
			if (SourceMeshIndex < 0) return;
			if (auto preview = GetSlotPreview(view, scene, Entity, SourceSkinned, SourceMeshIndex, SourceMaterialSlot))
				SetMaterial(preview);
		}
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
