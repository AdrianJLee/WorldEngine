#pragma once

#include "World/UI/UiDocument.h"

#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace World::UI
{
	class UiPropertyOverrideTable;

	struct UiTimelineKey
	{
		float TimeMs = 0;
		std::string Value;
	};

	struct UiTimelineTrack
	{
		std::string Clip = "Main";
		std::string Property;
		std::string Curve = "EaseInOut";
		bool GameClock = false;
		bool Relative = false;  // add numbers or multiply RGBA, never concatenate text
		bool Loop = false;
		bool AutoPlay = false;
		std::vector<UiTimelineKey> Keys;
	};

	struct UiFieldTransition
	{
		float DurationMs = 180;
		std::string Curve = "EaseInOut";
		bool GameClock = false;
	};

	struct UiTimelineField
	{
		std::string Value;
		std::string Unit;
		float Min = 0;
		float Max = 1;
		float Step = 0.01f;
		bool Color = false;
		bool Integer = false;
		bool Layout = false;
	};

	// Each track lives on its target node. Stable component instance remapping,
	// copy, detach and source round-trips need no secondary node lookup table.
	WLD_API bool IsUiTimelineMetadata(std::string_view key);
	WLD_API bool UiTimelineOwnsProperty(const UiNode& node, std::string_view paintedProperty);
	WLD_API bool DescribeUiTimelineField(const UiNode& node, std::string_view name, UiTimelineField& field);
	WLD_API std::vector<std::string> UiTimelineProperties(const UiNode& node);
	WLD_API bool ReadUiTimelineTrack(const UiNode& node, const UiProp& prop, UiTimelineTrack& out, std::string& error);
	WLD_API bool WriteUiTimelineTrack(UiNode& node, const UiTimelineTrack& track, std::string& error);
	WLD_API bool ReadUiTransition(const UiNode& node, const std::string& property, UiFieldTransition& out);
	WLD_API bool WriteUiTransition(UiNode& node, const std::string& property, const UiFieldTransition& value, std::string& error);
	WLD_API bool RemoveUiAnimation(UiNode& node, const std::string& property, const std::string& clip);
	WLD_API bool ApplyUiTimelineLayout(UiNode& node, std::string_view property, const std::string& value);
	WLD_API void PreviewUiTimeline(UiDocument& preview, const std::string& clip, float timeMs, bool reducedMotion);

	struct UiTimelineControl
	{
		std::string Command;
		std::string Clip;
		float TimeMs = 0;
	};

	// Instances are per page. Only Advance consumes time. Compose can be called
	// repeatedly for hit testing or paint without advancing or emitting events.
	class WLD_API UiTimeline
	{
	public:
		UiTimeline();
		~UiTimeline();
		UiTimeline(UiTimeline&&) noexcept;
		UiTimeline& operator=(UiTimeline&&) noexcept;
		UiTimeline(const UiTimeline&) = delete;
		UiTimeline& operator=(const UiTimeline&) = delete;

		void Attach(const UiDocument& document);
		void KeepPlayback(const UiTimeline& previous);
		bool CanControl(const UiTimelineControl& command) const;
		bool Control(const UiTimelineControl& command);
		void Advance(float uiSeconds, float gameSeconds, bool reducedMotion = false);
		void Compose(UiPropertyOverrideTable& effective);
		float TimeMs(const std::string& clip) const;
		bool Playing(const std::string& clip) const;
		const std::vector<std::string>& Diagnostics() const;
	private:
		struct Impl;
		std::unique_ptr<Impl> m_Impl;
	};
}
