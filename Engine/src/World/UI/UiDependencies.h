#pragma once

#include "World/UI/UiDocument.h"

#include <map>
#include <set>

namespace World::UI
{
	struct UiDeployment
	{
		std::set<std::string> Layouts, Modules, Resources;
		std::set<std::string> Excluded, Shared;
		std::set<std::string> Programs;
	};

	// available is the publisher's role-filtered inventory. Discovery reads
	// only authoring inputs and never initializes the graphics device.
	WLD_API bool CollectUiDependencies(const std::filesystem::path& source, const std::set<std::string>& available,
		const std::string& projectEntry, UiDeployment& result, std::string& error);

	// Source == cooked selects the network publisher's source pipeline.
	// Archive must be a fresh directory, not the incremental cook cache.
	WLD_API bool StageUiLayouts(const std::filesystem::path& source, const std::filesystem::path& cooked,
		const std::filesystem::path& archive, UiDeployment& deployment, bool stripTextures, std::string& error);

	// Internal helpers shared by the network publisher and regular asset cook.
	void ClassifyUiMedia(const std::filesystem::path& source, const std::set<std::string>& inventory,
		UiDeployment& deployment);
	bool CollectUiThemeResources(const std::filesystem::path& source, const std::map<std::string, UiDocument>& pages,
		const std::set<std::string>& images, std::set<std::string>& included, std::string& error);
}
