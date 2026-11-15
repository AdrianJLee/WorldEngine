#pragma once
#include "World/Core/Export.h"
#include "World/RHI/Rhi.h"
#include "World/RHI/Rhi.h"
#include "World/Renderer/EditorCamera.h"
#include "World/Scene/Components.h"

#include <string>
#include <vector>

namespace World
{
	class OrthographicCamera;
	class Shader;
	class VertexArray;
	class WLD_API Renderer2D
	{
	public:
		static void Init();
		static uint32_t ReloadShaders(std::string* error);
		static void Shutdown();
		static void BeginScene(const Camera& camera, const glm::mat4& transform, Rhi::Handle<Rhi::CommandBuffer> commandBuffer);

		static void EndScene();
		static void StartBatch();
		static void Flush();

		static void SetLight2DUniforms(const void* light2DUniforms, uint32_t byteSize);

		static void DrawQuadCore(const glm::mat4& transform, const Rhi::Handle<Rhi::Texture>& texture,
			const glm::vec4& color = glm::vec4(1.0f), const glm::vec2* texCoords = nullptr, float tilingFactor = 1.0f, int entityID = -1,
			const Rhi::Handle<Rhi::Texture>& normalTexture = nullptr, int32_t sortingLayer = 0, bool additive = false);
		static void DrawCircleCore(const glm::mat4& transform, const glm::vec4& color, float thickness = 1.0f, float fade = 0.005f, int entityID = -1);

		static void ComputeQuadPositions(const glm::mat4& transform, glm::vec3 outPositions[4]);
		static void DrawQuadPositions(const glm::vec3 positions[4], const Rhi::Handle<Rhi::Texture>& texture,
			const glm::vec4& color, const glm::vec2* texCoords, float tilingFactor, int entityID,
			const Rhi::Handle<Rhi::Texture>& normalTexture = nullptr, int32_t sortingLayer = 0, bool additive = false);
		static void ComputeCirclePositions(const glm::mat4& transform, glm::vec3 outPositions[4]);
		static void DrawCirclePositions(const glm::vec3 positions[4], const glm::vec4& color,
			float thickness, float fade, int entityID);

		static void DrawNavMeshQuadPositions(const glm::vec3 positions[4], const glm::vec4& color);

		static void DrawLineCore(const glm::vec3& p0, const glm::vec3& p1, const glm::vec4& color, int entityID = -1);
		static void DrawRectCore(const glm::mat4& transform, const glm::vec4& color, int entityID = -1);


		static void DrawQuad(const glm::vec2& position, const glm::vec2& size, const glm::vec4& color);
		static void DrawQuad(const glm::vec3& position, const glm::vec2& size, const glm::vec4& color);
		static void DrawQuad(const glm::vec2& position, const glm::vec2& size, const Rhi::Handle<Rhi::Texture>& texture, float tilingFactor = 1.0f);
		static void DrawQuad(const glm::vec3& position, const glm::vec2& size, const Rhi::Handle<Rhi::Texture>& texture, float tilingFactor = 1.0f);
		static void DrawQuad(const glm::mat4& transform, const Rhi::Handle<Rhi::Texture>& texture, float tilingFactor = 1.0f, const glm::vec4& tintColor = glm::vec4(1.0f));


		static void DrawRotatedQuad(const glm::vec2& position, const glm::vec2& size, float rotation, const glm::vec4& color);
		static void DrawRotatedQuad(const glm::vec3& position, const glm::vec2& size, float rotation, const glm::vec4& color);
		static void DrawRotatedQuad(const glm::vec2& position, const glm::vec2& size, float rotation, const Rhi::Handle<Rhi::Texture>& texture, float tilingFactor = 1.0f, const glm::vec4& tintColor = glm::vec4(1.0f));
		static void DrawRotatedQuad(const glm::vec3& position, const glm::vec2& size, float rotation, const Rhi::Handle<Rhi::Texture>& texture, float tilingFactor = 1.0f, const glm::vec4& tintColor = glm::vec4(1.0f));

		static void DrawRect(const glm::vec3& position, const glm::vec2& size, const glm::vec4& color, float rotation = 0);

		struct Statistics
		{
			uint32_t DrawCalls = 0;
			uint32_t QuadCount = 0;
			uint32_t CircleCount = 0;
			uint32_t LineCount = 0;
			uint32_t ParallelPreparedQuads = 0;
			uint32_t ParallelPreparedCircles = 0;
			uint32_t GetTotalVertexCount() const { return QuadCount * 4 + CircleCount * 4 + LineCount * 2; }
			uint32_t GetTotalIndexCount() const { return QuadCount * 6 + CircleCount * 6 + LineCount * 2; }
		};
		static Statistics GetStats();
		static void ResetStats();

	private:

		static void NextBatch();

	private:
		static Rhi::Handle<Rhi::CommandBuffer> s_CurrentCommandBuffer;
	};
}
