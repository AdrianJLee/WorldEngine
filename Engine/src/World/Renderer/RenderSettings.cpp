#include "wldpch.h"
#include "World/Renderer/RenderSettings.h"
#include "World/Physics/PhysicsSettings.h"
#include "World/Renderer/Renderer.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <filesystem>

namespace World
{
	namespace
	{
		Asset::RenderingSettings& Store()
		{
			static Asset::RenderingSettings settings;
			return settings;
		}

		std::atomic<uint64_t>& GenerationStore()
		{
			static std::atomic<uint64_t> generation{ 0 };
			return generation;
		}

		bool EnvironmentFlag(const char* name)
		{
			const char* value = std::getenv(name);
			return value != nullptr && value[0] != '\0' && value[0] != '0';
		}

		Asset::RenderingSettings WithEnvironmentOverrides(Asset::RenderingSettings settings)
		{
			if (EnvironmentFlag("WLD_NO_CULL"))
				settings.Culling = false;
			if (EnvironmentFlag("WLD_NO_SHADOWS"))
				settings.Shadows = false;
			return settings;
		}
	}

	void RenderSettings::Apply(const Asset::ProjectManifest& manifest)
	{
		Store() = WithEnvironmentOverrides(manifest.Rendering);
		GenerationStore().fetch_add(1, std::memory_order_relaxed);
		PhysicsSettings::Apply(manifest);
	}

	bool RenderSettings::LoadFromProject(const std::filesystem::path& workingDirectory)
	{
		std::filesystem::path manifestPath;
		if (!Asset::ProjectManifest::Locate(workingDirectory, &manifestPath))
		{
			ResetToDefaults();
			return false;
		}
		Asset::ProjectManifest manifest;
		std::string error;
		if (!Asset::ProjectManifest::Load(manifestPath, &manifest, &error))
		{
			WLD_CORE_WARN("RenderSettings: Failed to load project manifest, using defaults ({0}): {1}", manifestPath.string(), error);
			ResetToDefaults();
			return false;
		}
		Apply(manifest);
		return true;
	}

	void RenderSettings::Set(const Asset::RenderingSettings& settings)
	{
		Store() = WithEnvironmentOverrides(settings);
		GenerationStore().fetch_add(1, std::memory_order_relaxed);
	}

	const Asset::RenderingSettings& RenderSettings::Get()
	{
		return Store();
	}

	void RenderSettings::ResetToDefaults()
	{
		Store() = WithEnvironmentOverrides(Asset::RenderingSettings {});
		GenerationStore().fetch_add(1, std::memory_order_relaxed);
	}

	uint64_t RenderSettings::Generation()
	{
		return GenerationStore().load(std::memory_order_relaxed);
	}

	bool RenderSettings::CullingEnabled()
	{
		return Store().Culling;
	}

	bool RenderSettings::ShadowsEnabled()
	{
		return Store().Shadows;
	}

	bool RenderSettings::VsyncEnabled()
	{
		return Store().Vsync;
	}

	float RenderSettings::RenderScale()
	{
		return Store().RenderScale;
	}

	uint32_t RenderSettings::Msaa()
	{
		const uint32_t requested = Store().Msaa;
		if (requested <= 1)
			return 1;
		const Rhi::Handle<Rhi::Device> device = Renderer::GetDevice();
		if (!device)
			return requested;

		static const void* frozenDevice = nullptr;
		static uint32_t frozenValue = 1;
		if (frozenDevice == device.get())
			return frozenValue;

		const Rhi::Capabilities& capabilities = device->GetCapabilities();
		uint32_t limit = std::min(requested, std::max(1u, capabilities.MaxSampleCount));
		limit = std::min(limit, std::max(1u, capabilities.MaxIntegerSampleCount));
		uint32_t effective = 1;
		while (effective * 2 <= limit)
			effective *= 2;
		if (effective != requested)
WLD_CORE_WARN("rendering.msaa {0} clamped by device limits to {1} (color limit {2} / integer limit {3})",
				requested, effective, capabilities.MaxSampleCount, capabilities.MaxIntegerSampleCount);
		frozenDevice = device.get();
		frozenValue = effective;
		return effective;
	}
}
