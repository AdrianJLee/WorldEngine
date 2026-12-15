#pragma once

#include "World/RHI/RhiCore.h"
#include <memory>

namespace World
{
	namespace Rhi { class CommandBuffer; class Device; }
	class Scene;
	class SceneRenderer;
	struct FrameExtract;

	// One cache per view. Scene extraction may be shared by the editor view and
	// a camera preview, but their render detail and previous positions are not.
	class ClothRenderer
	{
	public:
		ClothRenderer();
		~ClothRenderer();
		void Extract(SceneRenderer& owner, Scene& scene, FrameExtract& extract);
		void Prepare(Scene& scene, FrameExtract& extract, const Rhi::Handle<Rhi::Device>& device,
			const glm::mat4& viewProjection, uint32_t height);
		void Dispatch(const Rhi::Handle<Rhi::CommandBuffer>& commandBuffer, bool emptyProbeGrid);
		enum class Pass : uint8_t { Shadow, Surface, Velocity, Reflection };
		// Bracket only cloth draws, even when they are interspersed with other
		// meshes or a shadow atlas is rendered in a single render pass.
		class DrawTimer
		{
		public:
			DrawTimer(ClothRenderer* renderer, Pass pass);
			~DrawTimer();
			DrawTimer(const DrawTimer&) = delete;
			DrawTimer& operator=(const DrawTimer&) = delete;
		private:
			ClothRenderer* m_Renderer = nullptr;
		};
		void EndTiming();
		static void DrawDebug(const Scene& scene, float uiScale);

	private:
		struct State;
		std::unique_ptr<State> m_State;
	};
}
