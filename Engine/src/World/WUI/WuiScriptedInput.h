#pragma once

#include "World/Core/Export.h"
#include "World/WUI/WuiContext.h"

#include <string>
#include <deque>
#include <unordered_map>
#include <vector>

namespace World::Wui
{
	struct WuiAccessNode;
	//
	class WLD_API WuiScriptedInput
	{
	public:
		static WuiScriptedInput& Get();

		void QueueClick(const std::string& windowKey, glm::vec2 position, int button = 0,
			bool ctrl = false, bool shift = false);
		bool QueueInvoke(const WuiAccessNode& node, int button = 0, bool ctrl = false, bool shift = false);
		void QueueType(const std::string& windowKey, std::string text);
		void QueueKey(const std::string& windowKey, uint32_t keyCode, bool ctrl = false, bool shift = false,
			int holdFrames = 0);
		void QueueWheel(const std::string& windowKey, glm::vec2 position, float wheel);
		bool HasPending() const;
		void ClearWindow(const std::string& windowKey);
		void BeginFrame();
		void Apply(const std::string& windowKey, WuiInputState& input);

	private:
		struct FrameInjection
		{
			WuiInputState State;
			bool PointerPosition = false;
		};
		void AdvancePhase(const std::string& windowKey, WuiInputState& out, bool& outPointerPosition);
		static void MergeInjection(const FrameInjection& injection, WuiInputState& input);

	private:
		struct Pending
		{
			uint64_t Mount = 0, Generation = 0;
			WuiId Target = 0;
			std::string Panel, Kind;
			glm::vec2 Position { 0, 0 };
			int Button = 0;
			int FramesLeft = 0;
			int Phase = 0;   // 0 = press, 1 = release
			std::vector<std::vector<uint32_t>> TextFrames;
			size_t NextTextFrame = 0;
			uint32_t Key = 0;
			int KeyPhase = 0;
			int KeyHoldFrames = 0;
			bool KeyCtrl = false;
			bool KeyShift = false;
			bool ClickCtrl = false;
			bool ClickShift = false;
			int WheelFrames = 0;
			float Wheel = 0.0f;
		};

		std::unordered_map<std::string, FrameInjection> m_FrameSnapshots;
		uint64_t m_Serial = 0;
		std::unordered_map<std::string, std::deque<Pending>> m_Pending;
	};
}
