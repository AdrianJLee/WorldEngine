#pragma once

namespace World
{
	class Scene;
	struct FrameExtract;

	//
	//
	class IRenderExtractSink
	{
	public:
		virtual ~IRenderExtractSink() = default;
		virtual void ExtractScene(Scene& scene, float deltaSeconds) = 0;

		virtual void OnExtractSceneDestroyed(Scene& scene) { (void)scene; }
	};
}
