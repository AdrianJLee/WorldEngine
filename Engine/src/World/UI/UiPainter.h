#pragma once

//
//
//
//
//

#include "World/Core/Export.h"
#include "World/UI/UiNodeRegistry.h"
#include "World/UI/UiAnimator.h"
#include <unordered_map>
#include "World/UI/UiScreen.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiContext.h"
#include "World/WUI/WuiWidgets.h"

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace World::UI
{
	//
	struct UiPropertyOverride
	{
		std::string NodeId;
		std::string Property;
		std::string Value;
	};

	class WLD_API UiPropertyOverrideTable
	{
	public:
		void Clear() { m_Entries.clear(); }
		void Set(std::string nodeId, std::string property, std::string value);
		const std::string* Find(std::string_view nodeId, std::string_view property) const;

		std::size_t Count() const { return m_Entries.size(); }
		bool Empty() const { return m_Entries.empty(); }
		const std::vector<UiPropertyOverride>& Entries() const { return m_Entries; }

	private:
		std::vector<UiPropertyOverride> m_Entries;
	};

	// Tracks are owned by the page or an isolated designer preview. A reversal
	// starts at the currently displayed value, including for interpolated colours.
	class WLD_API UiMotionState
	{
	public:
		void Advance(float seconds);
		float Sample(const std::string& node, const std::string& property, float target,
			float durationMs, std::string_view curve);
		void Reset();
	private:
		struct MotionTarget
		{
			float Value;
			bool Active;
		};
		UiAnimator m_Animator;
		std::unordered_map<std::string, std::unordered_map<std::string, MotionTarget>> m_Targets;
	};

	struct UiPaintOptions
	{
		std::string WindowKey = "main";
		std::string PanelId;
		std::string Page;
		int Layer = 0;
		bool RegisterAccessibility = true;
		const UiPropertyOverrideTable* Overrides = nullptr;
		std::string HoveredNodeId;
		std::string PressedNodeId;
		std::string FocusedNodeId;
		std::string DraggingNodeId;
		std::string EditingNodeId;
		std::string EditingText;
		uint64_t PageInstance = 0;
		bool InteractivePage = true;
		UiMotionState* Motion = nullptr;
		bool ReducedMotion = false;
	};

	struct UiPaintError
	{
		std::string Path;
		std::string Type;
		std::string Message;
	};

	struct UiPaintWarning
	{
		std::string Path;
		std::string Message;
	};

	struct UiNodePaintContext
	{
		Wui::WuiContext& Context;
		const UiScreen& Screen;
		const UiNodeInstance& Node;
		const UiNodeTypeDesc& Type;
		Wui::WuiRect Rect { 0, 0, 0, 0 };
		float Scale = 1.0f;
		const Wui::WuiTheme& Theme;
		const UiPaintOptions& Options;
		std::string Path;

		std::string Label;
		std::string Value;
		std::string States;
		bool Disabled = false;

		std::vector<UiPaintWarning>* Warnings = nullptr;

		void Warn(std::string message) const
		{
			if (Warnings != nullptr)
				Warnings->push_back(UiPaintWarning { Path, std::move(message) });
		}

		//
		const UiDocument* Document = nullptr;
		std::vector<UiPaintError>* TokenErrors = nullptr;

		const std::string* FindToken(std::string_view tokenId, std::string_view propName) const
		{
			return Document != nullptr ? FindUiToken(*Document, tokenId, propName) : nullptr;
		}

		bool ResolveTokenValue(std::string_view propName, std::string_view value, std::string& out) const
		{
			const UiTokenResult resolved = ResolveUiTokenValue(value, propName,
				[this](std::string_view tokenId, std::string_view name)
				{
					return FindToken(tokenId, name);
				});
			if (resolved.Ok)
			{
				out = resolved.Value;
				return true;
			}

			if (TokenErrors != nullptr)
			{
				const std::string message = "property '" + std::string(propName) + "': " +
					(resolved.Error.empty() ? std::string("invalid token reference") : resolved.Error) +
					" (property treated as unset)";
				bool reported = false;
				for (const UiPaintError& existing : *TokenErrors)
				{
					if (existing.Path == Path && existing.Message == message)
					{
						reported = true;
						break;
					}
				}
				if (!reported)
					TokenErrors->push_back(UiPaintError { Path, Type.Type, message });
			}
			return false;
		}
	};

	struct UiPaintResult
	{
		std::size_t DrawnNodes = 0;
		std::size_t SkippedNodes = 0;
		std::size_t Commands = 0;
		std::size_t AccessNodes = 0;
		std::size_t ClippedNodes = 0;
		std::vector<UiPaintError> Errors;
		std::vector<UiPaintWarning> Warnings;

		bool Ok() const { return Errors.empty(); }
	};

	class WLD_API UiPainter
	{
	public:
		static UiPaintResult Paint(Wui::WuiContext& ctx, const UiScreen& screen,
			const UiPaintOptions& options = UiPaintOptions {});
	};
}
