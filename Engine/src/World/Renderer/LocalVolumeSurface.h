#pragma once

#include "World/Renderer/Mesh.h"
#include <entt.hpp>

namespace World
{
	class Scene;
	struct FrameExtract;
	struct LocalVolumeFrame;

	// The scene extracts once, even when independent renderers submit several
	// cameras. Keep the instance ring with the scene and identity on the mesh.
	class LocalVolumeSurface
	{
	public:
		static void Extract(const Scene& scene, entt::registry& registry, FrameExtract& extract);
		static void MarkSubmitted(entt::registry& registry);
		static bool Clear(entt::registry& registry);
		static const MeshBounds* FindBounds(const entt::registry& registry, entt::entity owner);
		static const Ref<Mesh>& Source(const Mesh& mesh) { return mesh.m_LocalVolumeSource; }
		static bool IsInstance(const Ref<Mesh>& mesh) { return mesh && Source(*mesh); }

	private:
		struct Instance;
		struct Cache;
		using VertexRanges = std::vector<std::pair<size_t, size_t>>; // [first, end)
		static Ref<Mesh> Resolve(Instance& instance, const Ref<Mesh>& source, const LocalVolumeFrame& frame);
		static bool Upload(const Ref<Mesh>& mesh, const VertexRanges& ranges);
	};
}
