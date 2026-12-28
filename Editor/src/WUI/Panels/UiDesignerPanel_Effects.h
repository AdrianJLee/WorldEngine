#pragma once

#include "World/WUI/WuiTextBuffer.h"

#include <string>

namespace World::UiDesignerEffects
{
	struct EffectSelection
	{
		bool Open = false;
		int Library = 0;
		std::string Key, Error;
	};

	// These are private, per-pass editing buffers. The document owns committed
	// values and keeps its previous program until compilation succeeds.
	struct EffectDraft
	{
		int Parameter = 0;
		std::string Target, SavedBinding, Binding, SavedTexture, Texture, SavedSource, Diagnostic;
		Wui::WuiTextBuffer Code;
	};
}
