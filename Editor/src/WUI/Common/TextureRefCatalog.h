#pragma once

//
//

#include "World/WUI/WuiTexturePicker.h"

#include <filesystem>
#include <string>
#include <vector>

namespace World
{
	namespace Editor
	{
		struct TextureRefEntry
		{
			std::string Value;
			std::string Label;
			std::string Badges;
		};

		struct TextureRefFacts
		{
			bool Known = false;
			bool IsAsset = false;
			bool AssetExists = false;
			bool SourceExists = false;
			bool InContentRoot = true;
			bool Embedded = false;
			bool Container = false;
			bool Legacy = false;
			bool Readable = true;
			std::string Source;
			std::string ImportSource;
			std::string Error;
			std::string Badges;
			Wui::WuiTexturePickerState State = Wui::WuiTexturePickerState::Empty;
		};

		std::filesystem::path ContentRootPath();

		const std::vector<TextureRefEntry>& TextureRefEntries();
		void InvalidateTextureRefCatalog();

		TextureRefFacts TextureRefFactsFor(const std::string& logical);

		TextureRefFacts DescribeTextureRef(const std::string& logical);

		//
		//
		Wui::WuiTexturePickerOptions TexturePickerOptions(const std::string& value, const std::string& label,
			const std::string& idPrefix, const std::string& droppedValue, bool readOnly = false,
			bool includeAllEntries = true);

		std::string NormalizeTextureChoice(const std::string& logical, std::string* outNote);

		std::string TextureRefDoc(const std::string& logical);
		std::string TextureInlineWarning(const std::string& logical);
	}
}
