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

		struct WireframeSegment3D
		{
			glm::vec3 A { 0.0f };
			glm::vec3 B { 0.0f };
		};

		static void SetViewProjectionAndViewport(const glm::mat4& viewProjection,
			const glm::vec3& cameraPosition, bool isOrthographic, const glm::vec3& cameraForward,
			uint32_t viewportWidth, uint32_t viewportHeight);

		static void DrawLineCore(const glm::vec3& p0, const glm::vec3& p1, const glm::vec4& color, int entityID = -1);
		static void DrawThickLine3D(const glm::vec3& p0, const glm::vec3& p1, const glm::vec4& color,
			float thicknessPx = 1.8f, int entityID = -1, float depthBiasMeters = 0.005f);
		static void DrawThickCircle3D(const glm::mat4& worldTransform, const glm::vec3& center, float radius,
			int axis, const glm::vec4& color, float thicknessPx = 1.5f, int segments = 24,
			int entityID = -1, float depthBiasMeters = 0.005f);
		static void BuildWireframeBoxSegments(const glm::mat4& worldTransform,
			const glm::vec3& localMin, const glm::vec3& localMax, bool frontFacesOnly,
			const glm::vec3& cameraPosition, bool isOrthographic, const glm::vec3& cameraForward,
			float outwardPadWorld, std::vector<WireframeSegment3D>& outSegments);
		static void DrawWireframeBox3D(const glm::mat4& worldTransform,
			const glm::vec3& localMin, const glm::vec3& localMax, const glm::vec4& color,
			float thicknessPx = 1.8f, bool frontFacesOnly = false, float outwardPadWorld = 0.005f,
			float depthBiasMeters = 0.004f, int entityID = -1);
		static void DrawWireframePlane3D(const glm::mat4& worldTransform,
			const glm::vec2& minXZ, const glm::vec2& maxXZ, const glm::vec4& color,
			float thicknessPx = 1.8f, float yOffset = 0.004f, float depthBiasMeters = 0.004f, int entityID = -1);
		static void BuildSphereSilhouetteSegments(const glm::mat4& worldTransform,
			const glm::vec3& localCenter, float localRadius,
			const glm::vec3& cameraPosition, bool isOrthographic, const glm::vec3& cameraForward,
			float outwardPadWorld, int segments, std::vector<WireframeSegment3D>& outSegments);
		static void DrawWireframeSphereSilhouette3D(const glm::mat4& worldTransform,
			const glm::vec3& localCenter, float localRadius, const glm::vec4& color,
			float thicknessPx = 1.8f, float outwardPadWorld = 0.004f,
			float depthBiasMeters = 0.006f, int entityID = -1, int segments = 64);
		static void BuildCylinderSilhouetteSegments(const glm::mat4& worldTransform,
			float localRadius, float halfHeight,
			const glm::vec3& cameraPosition, bool isOrthographic, const glm::vec3& cameraForward,
			float outwardPadWorld, int segments, std::vector<WireframeSegment3D>& outSegments);
		static void DrawWireframeCylinder3D(const glm::mat4& worldTransform,
			float localRadius, float halfHeight, const glm::vec4& color,
			float thicknessPx = 1.8f, float outwardPadWorld = 0.003f,
			float depthBiasMeters = 0.006f, int entityID = -1, int segments = 48);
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
			uint32_t ThickLineCount = 0;
			uint32_t ParallelPreparedQuads = 0;
			uint32_t ParallelPreparedCircles = 0;
			uint32_t GetTotalVertexCount() const { return QuadCount * 4 + CircleCount * 4 + LineCount * 2 + ThickLineCount * 4; }
			uint32_t GetTotalIndexCount() const { return QuadCount * 6 + CircleCount * 6 + LineCount * 2 + ThickLineCount * 6; }
		};
		static Statistics GetStats();
		static void ResetStats();

	private:

		static void NextBatch();

	private:
		static Rhi::Handle<Rhi::CommandBuffer> s_CurrentCommandBuffer;
	};
}
