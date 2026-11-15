#include "wldpch.h"
#include "World/Renderer/HLODManager.h"

namespace World
{
	void HLODManager::EvaluateCluster(
		float distanceToCamera,
		float transitionDistance,
		float cullDistance,
		bool& outDrawProxy,
		bool& outDrawChildren)
	{
		if (distanceToCamera > cullDistance)
		{
			outDrawProxy = false;
			outDrawChildren = false;
			return;
		}

		if (distanceToCamera >= transitionDistance)
		{
			outDrawProxy = true;
			outDrawChildren = false;
		}
		else
		{
			outDrawProxy = false;
			outDrawChildren = true;
		}
	}
}
