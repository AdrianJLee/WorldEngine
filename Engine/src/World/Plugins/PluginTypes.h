#pragma once

#include <cstdint>

namespace World::Plugins
{
	enum class PluginScope : uint8_t
	{
		Engine = 0,
		Project = 1,
	};

	enum class PluginShipPolicy : uint8_t
	{
		Auto = 0,
		Always = 1,
		Never = 2,
	};

	enum class PluginState : uint8_t
	{
		Discovered = 0,
		Loaded = 1,
		Rejected = 2,
		Unloaded = 3,
	};

	inline const char* PluginScopeName(PluginScope scope)
	{
		switch (scope)
		{
			case PluginScope::Engine: return "engine";
			case PluginScope::Project: return "project";
		}
		return "unknown";
	}

	inline const char* PluginShipPolicyName(PluginShipPolicy ship)
	{
		switch (ship)
		{
			case PluginShipPolicy::Auto: return "auto";
			case PluginShipPolicy::Always: return "always";
			case PluginShipPolicy::Never: return "never";
		}
		return "unknown";
	}

	inline const char* PluginStateName(PluginState state)
	{
		switch (state)
		{
			case PluginState::Discovered: return "discovered";
			case PluginState::Loaded: return "loaded";
			case PluginState::Rejected: return "rejected";
			case PluginState::Unloaded: return "unloaded";
		}
		return "unknown";
	}

	//
	enum class PluginContributionFace : uint8_t
	{
		Component = 0,
		AssetType = 1,
		Importer = 2,
		ScriptNamespace = 3,
	};

	inline const char* PluginContributionFaceName(PluginContributionFace face)
	{
		switch (face)
		{
			case PluginContributionFace::Component: return "component";
			case PluginContributionFace::AssetType: return "asset.type";
			case PluginContributionFace::Importer: return "asset.importer";
			case PluginContributionFace::ScriptNamespace: return "script.namespace";
		}
		return "unknown";
	}
}
