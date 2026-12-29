#pragma once

#include <yaml-cpp/yaml.h>
#include <string>

namespace World::UI::Detail
{
	// Picker-owned references must be moved, validated and cleared as a group.
	// They are deliberately outside the scalar inspector's reset history.
	inline bool IsThemeArtField(const std::string& key)
	{
		return key == "skin" || key == "atlas" || key == "texture" || key == "TexturePath" || key == "sprite";
	}

	// Keep creation values local to this independent theme. No path back to a
	// package, no dependency on its next version, and no recursive snapshots.
	inline YAML::Node CaptureThemePreset(const YAML::Node& root)
	{
		YAML::Node preset;
		for (const auto* key : { "FormatVersion", "Name", "Radius", "DurationMs", "HighContrast", "FlatSurfaces" })
			if (root[key] && root[key].IsScalar()) preset[key] = root[key].Scalar();
		preset["Palette"] = YAML::Clone(root["Palette"]);
		preset["Controls"] = YAML::Node(YAML::NodeType::Map);
		auto controls = preset["Controls"];
		for (const auto& control : root["Controls"])
			for (const auto& property : control.second)
				if (!IsThemeArtField(property.first.Scalar()))
					controls[control.first.Scalar()][property.first.Scalar()] = property.second.Scalar();
		return preset;
	}
}
