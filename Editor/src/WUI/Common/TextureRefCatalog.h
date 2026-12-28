#pragma once

#include <string>

namespace World
{
	namespace Editor
	{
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
		};

		void InvalidateTextureRefCatalog();

		TextureRefFacts TextureRefFactsFor(const std::string& logical);

		// Call only on explicit commit. A failed import never overwrites the original reference.
		bool NormalizeTextureChoice(const std::string& logical, std::string& assigned, std::string& note);

		std::string TextureRefDoc(const std::string& logical);
		std::string TextureInlineWarning(const std::string& logical);
	}
}
