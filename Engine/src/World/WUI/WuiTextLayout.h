#pragma once

#include "World/WUI/WuiCore.h"

#include <algorithm>
#include <memory>
#include <string_view>
#include <vector>

// Private to WorldRuntime. Positions are in logical coordinates. Only the
// bitmap size uses physical pixels. No atlas pointers survive an atlas reset.
namespace World::Wui::TextLayout
{
	struct Placement
	{
		size_t Byte;
		uint32_t Codepoint;
		float X, Advance, PixelSize;
		uint8_t Face;
		bool Missing;
	};

	struct Run
	{
		std::vector<Placement> Glyphs;
		size_t Bytes = 0;
		float Width = 0, Baseline = 0;

		float Position(size_t byte) const
		{
			if (byte >= Bytes) return Width;
			const auto it = std::upper_bound(Glyphs.begin(), Glyphs.end(), byte,
				[](size_t offset, const Placement& glyph) { return offset < glyph.Byte; });
			return it == Glyphs.begin() ? 0.0f : (it - 1)->X;
		}

		size_t Cursor(float x) const
		{
			if (x <= 0.0f) return 0;
			const auto it = std::upper_bound(Glyphs.begin(), Glyphs.end(), x,
				[](float point, const Placement& glyph) { return point < glyph.X + glyph.Advance * 0.5f; });
			return static_cast<size_t>(it - Glyphs.begin());
		}

		size_t ByteAt(float x) const
		{
			const size_t index = Cursor(x);
			return index < Glyphs.size() ? Glyphs[index].Byte : Bytes;
		}
	};

	using Result = std::shared_ptr<const Run>;
	using Resolve = Result (*)(void*, std::string_view, float, WuiFontFamily, bool);
	using BindMount = uint64_t (*)(void*, uint64_t);
	uint64_t NewRevision();
	uint64_t Revision();
	void Begin(void* owner, Resolve resolve, BindMount bind, uint64_t revision);
	Result Lookup(std::string_view text, float size, WuiFontFamily family, bool bold, uint64_t mount = 0);
	uint32_t Decode(std::string_view text, size_t& index);
}
