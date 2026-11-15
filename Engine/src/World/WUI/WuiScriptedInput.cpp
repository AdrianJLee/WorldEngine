#include "wldpch.h"
#include "World/WUI/WuiScriptedInput.h"

#include "World/Core/KeyCodes.h"

#include <algorithm>
#include <string_view>

namespace World::Wui
{
	namespace
	{
		std::vector<uint32_t> DecodeUtf8(std::string_view text)
		{
			std::vector<uint32_t> codepoints;
			codepoints.reserve(text.size());
			for (size_t i = 0; i < text.size();)
			{
				const unsigned char lead = static_cast<unsigned char>(text[i]);
				uint32_t codepoint = lead;
				size_t length = 1;
				if (lead >= 0xF0)
				{
					codepoint = lead & 0x07u;
					length = 4;
				}
				else if (lead >= 0xE0)
				{
					codepoint = lead & 0x0Fu;
					length = 3;
				}
				else if (lead >= 0xC0)
				{
					codepoint = lead & 0x1Fu;
					length = 2;
				}
				if (i + length > text.size())
					length = 1;
				if (length > 1)
				{
					bool valid = true;
					for (size_t k = 1; k < length; ++k)
					{
						const unsigned char continuation = static_cast<unsigned char>(text[i + k]);
						if ((continuation & 0xC0u) != 0x80u)
						{
							valid = false;
							break;
						}
						codepoint = (codepoint << 6) | (continuation & 0x3Fu);
					}
					if (!valid)
					{
						codepoint = lead;
						length = 1;
					}
				}
				codepoints.push_back(codepoint);
				i += length;
			}
			return codepoints;
		}
	}

	WuiScriptedInput& WuiScriptedInput::Get()
	{
		static WuiScriptedInput instance;
		return instance;
	}

	void WuiScriptedInput::QueueClick(const std::string& windowKey, glm::vec2 position, int button,
	bool ctrl, bool shift)
	{
		Pending& pending = m_Pending[windowKey];
		pending.Position = position;
		pending.Button = std::clamp(button, 0, 2);
	pending.ClickCtrl = ctrl;
	pending.ClickShift = shift;
		pending.Phase = 0;
		pending.FramesLeft = 2;
		pending.TextFrames.clear();
		pending.NextTextFrame = 0;
	}

	void WuiScriptedInput::QueueType(const std::string& windowKey, std::string text)
	{
		Pending& pending = m_Pending[windowKey];
		pending.TextFrames.clear();
		pending.NextTextFrame = 0;
		size_t lineStart = 0;
		for (;;)
		{
			const size_t newline = text.find('\n', lineStart);
			const size_t lineEnd = newline == std::string::npos ? text.size() : newline;
			std::string_view line(text.data() + lineStart, lineEnd - lineStart);
			if (!line.empty() && line.back() == '\r')
				line.remove_suffix(1);
			pending.TextFrames.push_back(DecodeUtf8(line));
			if (newline == std::string::npos)
				break;
			lineStart = newline + 1;
		}
	}

	bool WuiScriptedInput::HasPending() const
	{
		for (const auto& entry : m_Pending)
			if (entry.second.FramesLeft > 0 || entry.second.KeyPhase > 0
				|| entry.second.WheelFrames > 0
				|| entry.second.NextTextFrame < entry.second.TextFrames.size())
				return true;
		return false;
	}

	void WuiScriptedInput::QueueKey(const std::string& windowKey, uint32_t keyCode, bool ctrl, bool shift,
		int holdFrames)
	{
		Pending& pending = m_Pending[windowKey];
		pending.Key = keyCode;
		pending.KeyPhase = 1;
		pending.KeyHoldFrames = std::max(0, holdFrames);
		pending.KeyCtrl = ctrl;
		pending.KeyShift = shift;
	}

	void WuiScriptedInput::QueueWheel(const std::string& windowKey, glm::vec2 position, float wheel)
	{
		Pending& pending = m_Pending[windowKey];
		pending.Position = position;
		pending.Wheel = wheel;
		pending.WheelFrames = 1;
	}

	void WuiScriptedInput::BeginFrame()
{
	++m_Serial;
	m_FrameSnapshots.clear();
}

void WuiScriptedInput::Apply(const std::string& windowKey, WuiInputState& input)
{
	if (m_Serial == 0)
	{
		bool pointerPosition = false;
		AdvancePhase(windowKey, input, pointerPosition);
		return;
	}
	auto snapshot = m_FrameSnapshots.find(windowKey);
	if (snapshot == m_FrameSnapshots.end())
	{
		FrameInjection injection;
		AdvancePhase(windowKey, injection.State, injection.PointerPosition);
		snapshot = m_FrameSnapshots.emplace(windowKey, std::move(injection)).first;
	}
	MergeInjection(snapshot->second, input);
}

void WuiScriptedInput::MergeInjection(const FrameInjection& injection, WuiInputState& input)
{
	const WuiInputState& source = injection.State;
	if (injection.PointerPosition)
		input.MousePos = source.MousePos;
	for (int button = 0; button < 3; ++button)
	{
		input.MouseDown[button] = input.MouseDown[button] || source.MouseDown[button];
		input.MouseClicked[button] = input.MouseClicked[button] || source.MouseClicked[button];
		input.MouseReleased[button] = input.MouseReleased[button] || source.MouseReleased[button];
	}
	input.Wheel += source.Wheel;
	input.Ctrl = input.Ctrl || source.Ctrl;
	input.Shift = input.Shift || source.Shift;
	input.WantKeyboard = input.WantKeyboard || source.WantKeyboard;
	input.KeyDown.insert(input.KeyDown.end(), source.KeyDown.begin(), source.KeyDown.end());
	input.KeyPressed.insert(input.KeyPressed.end(), source.KeyPressed.begin(), source.KeyPressed.end());
	input.TextInput.insert(input.TextInput.end(), source.TextInput.begin(), source.TextInput.end());
}

void WuiScriptedInput::AdvancePhase(const std::string& windowKey, WuiInputState& input, bool& outPointerPosition)
	{
		auto entry = m_Pending.find(windowKey);
		if (entry == m_Pending.end())
			return;
		Pending& pending = entry->second;
		if (pending.WheelFrames > 0)
		{
			input.MousePos = pending.Position;
			outPointerPosition = true;
			input.Wheel = pending.Wheel;
			input.WantKeyboard = true;
			if (std::getenv("WLD_TRACE_UI"))
				WLD_CORE_INFO("[dev] scripted wheel {0} at ({1},{2}) window={3}", pending.Wheel,
					static_cast<int>(pending.Position.x), static_cast<int>(pending.Position.y), windowKey);
			--pending.WheelFrames;
			if (pending.WheelFrames <= 0 && pending.FramesLeft <= 0 && pending.KeyPhase == 0
				&& pending.NextTextFrame >= pending.TextFrames.size())
				m_Pending.erase(entry);
			return;
		}
		if (pending.KeyPhase > 0)
		{
			input.WantKeyboard = true;
			input.Ctrl = pending.KeyCtrl;
			input.Shift = pending.KeyShift;
			if (pending.KeyPhase == 1)
			{
				input.KeyDown.push_back(pending.Key);
				input.KeyPressed.push_back(pending.Key);
				pending.KeyPhase = pending.KeyHoldFrames > 0 ? 3 : 2;
			}
			else if (pending.KeyPhase == 3)
			{
				input.KeyDown.push_back(pending.Key);
				if (--pending.KeyHoldFrames <= 0)
					pending.KeyPhase = 2;
			}
			else
			{
				pending.KeyPhase = 0;
				pending.Key = 0;
				pending.KeyHoldFrames = 0;
				pending.KeyCtrl = false;
				pending.KeyShift = false;
			}
			return;
		}
		if (pending.FramesLeft > 0)
		{
			const int button = std::clamp(pending.Button, 0, 2);
			input.Ctrl = pending.ClickCtrl;
			input.Shift = pending.ClickShift;
			input.MousePos = pending.Position;
			outPointerPosition = true;
			input.WantKeyboard = true;
			if (pending.Phase == 0)
			{
				input.MouseDown[button] = true;
				input.MouseClicked[button] = true;
			}
			else
			{
				input.MouseDown[button] = false;
				input.MouseReleased[button] = true;
			}
			++pending.Phase;
			--pending.FramesLeft;
			if (pending.FramesLeft <= 0 && pending.NextTextFrame >= pending.TextFrames.size())
				m_Pending.erase(entry);
			return;
		}
		if (pending.NextTextFrame < pending.TextFrames.size())
		{
			input.WantKeyboard = true;
			if (pending.NextTextFrame > 0)
			{
				input.KeyDown.push_back(KeyCodes::Enter);
				input.KeyPressed.push_back(KeyCodes::Enter);
			}
			const std::vector<uint32_t>& codepoints = pending.TextFrames[pending.NextTextFrame];
			input.TextInput.insert(input.TextInput.end(), codepoints.begin(), codepoints.end());
			++pending.NextTextFrame;
			if (pending.NextTextFrame >= pending.TextFrames.size())
				m_Pending.erase(entry);
			return;
		}
		m_Pending.erase(entry);
	}
}
