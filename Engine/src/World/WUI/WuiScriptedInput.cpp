#include "wldpch.h"
#include "World/WUI/WuiScriptedInput.h"
#include "World/WUI/WuiAccessibility.h"

#include "World/Core/KeyCodes.h"

#include <algorithm>
#include <string_view>

namespace World::Wui
{
	namespace
	{
		void AppendEdge(WuiInputState& input, WuiEventKind kind, uint32_t code = 0)
		{
			input.Events.push_back({ input.SourceMount, input.MousePos, { 0, input.Wheel }, UiScale(),
				code, kind, input.Ctrl, input.Shift, input.Alt });
		}

		bool CurrentTarget(const std::string& window, const std::string& panel, WuiId id,
			const std::string& kind, uint64_t mount, uint64_t generation, glm::vec2 position, int button)
		{
			const WuiAccessNode* target = nullptr;
			for (const auto& node : WuiAccessibility::Get().Nodes())
			{
				if (node.Window != window || node.Mount != mount || node.Id != id || node.Panel != panel
					|| node.Kind != kind || node.Generation != generation)
					continue;
				if (target || !node.Enabled || !node.Visible || !node.Interactive || !node.HitRect.Contains(position))
					return false;
				target = &node;
			}
			return target && WuiAccessibility::Get().CanInvoke(*target, position, button);
		}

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
		Pending& pending = m_Pending[windowKey].emplace_back();
		pending.Position = position;
		pending.Button = std::clamp(button, 0, 2);
		pending.ClickCtrl = ctrl;
		pending.ClickShift = shift;
		pending.Phase = 0;
		pending.FramesLeft = 2;
		pending.TextFrames.clear();
		pending.NextTextFrame = 0;
	}

	bool WuiScriptedInput::QueueInvoke(const WuiAccessNode& node, int button, bool ctrl, bool shift)
	{
		const WuiRect& rect = node.HitRect;
		const glm::vec2 center { rect.X + rect.W * 0.5f, rect.Y + rect.H * 0.5f };
		if (button < 0 || button >= 3 || rect.W <= 0 || rect.H <= 0
			|| !CurrentTarget(node.Window, node.Panel, node.Id, node.Kind, node.Mount, node.Generation, center, button))
			return false;
		QueueClick(node.Window, center, button, ctrl, shift);
		auto& pending = m_Pending[node.Window].back();
		pending.Mount = node.Mount;
		pending.Generation = node.Generation;
		pending.Target = node.Id;
		pending.Panel = node.Panel;
		pending.Kind = node.Kind;
		return true;
	}

	void WuiScriptedInput::QueueType(const std::string& windowKey, std::string text)
	{
		Pending& pending = m_Pending[windowKey].emplace_back();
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
		return !m_Pending.empty();
	}

	void WuiScriptedInput::ClearWindow(const std::string& windowKey)
	{
		m_FrameSnapshots.erase(windowKey);
		m_Pending.erase(windowKey);
	}

	void WuiScriptedInput::QueueKey(const std::string& windowKey, uint32_t keyCode, bool ctrl, bool shift,
		int holdFrames)
	{
		Pending& pending = m_Pending[windowKey].emplace_back();
		pending.Key = keyCode;
		pending.KeyPhase = 1;
		pending.KeyHoldFrames = std::max(0, holdFrames);
		pending.KeyCtrl = ctrl;
		pending.KeyShift = shift;
	}

	void WuiScriptedInput::QueueWheel(const std::string& windowKey, glm::vec2 position, float wheel)
	{
		Pending& pending = m_Pending[windowKey].emplace_back();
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
	if (source.SourceMount && input.SourceMount && source.SourceMount != input.SourceMount)
		return;
	if (source.SourceMount)
		input.SourceMount = source.SourceMount;
	input.Events.insert(input.Events.end(), source.Events.begin(), source.Events.end());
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
		auto& queue = entry->second;
		Pending& pending = queue.front();
		const auto complete = [&]()
		{
			queue.pop_front();
			if (queue.empty())
				m_Pending.erase(entry);
		};
		if (pending.WheelFrames > 0)
		{
			input.MousePos = pending.Position;
			outPointerPosition = true;
			input.Wheel = pending.Wheel;
			AppendEdge(input, WuiEventKind::Wheel);
			input.WantKeyboard = true;
			if (std::getenv("WLD_TRACE_UI"))
				WLD_CORE_INFO("[dev] scripted wheel {0} at ({1},{2}) window={3}", pending.Wheel,
					static_cast<int>(pending.Position.x), static_cast<int>(pending.Position.y), windowKey);
			complete();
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
				AppendEdge(input, WuiEventKind::KeyDown, pending.Key);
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
				AppendEdge(input, WuiEventKind::KeyUp, pending.Key);
				complete();
			}
			return;
		}
		if (pending.FramesLeft > 0)
		{
			const int button = std::clamp(pending.Button, 0, 2);
			if (pending.Target && !CurrentTarget(windowKey, pending.Panel, pending.Target, pending.Kind,
				pending.Mount, pending.Generation, pending.Position, button))
			{
				if (pending.Phase)
				{
					input.SourceMount = pending.Mount;
					input.MousePos = pending.Position;
					AppendEdge(input, WuiEventKind::PointerCancel, button);
				}
				// Following text and keys may depend on this click establishing
				// focus. Do not deliver them to the previous or rebound owner.
				m_Pending.erase(entry);
				return;
			}
			if (pending.Mount)
				input.SourceMount = pending.Mount;
			input.Ctrl = pending.ClickCtrl;
			input.Shift = pending.ClickShift;
			input.MousePos = pending.Position;
			outPointerPosition = true;
			input.WantKeyboard = true;
			AppendEdge(input, pending.Phase == 0 ? WuiEventKind::PointerDown : WuiEventKind::PointerUp, button);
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
			if (pending.FramesLeft <= 0)
				complete();
			return;
		}
		if (pending.NextTextFrame < pending.TextFrames.size())
		{
			input.WantKeyboard = true;
			if (pending.NextTextFrame > 0)
			{
				input.KeyDown.push_back(KeyCodes::Enter);
				input.KeyPressed.push_back(KeyCodes::Enter);
				AppendEdge(input, WuiEventKind::KeyDown, KeyCodes::Enter);
			}
			const std::vector<uint32_t>& codepoints = pending.TextFrames[pending.NextTextFrame];
			input.TextInput.insert(input.TextInput.end(), codepoints.begin(), codepoints.end());
			for (uint32_t codepoint : codepoints)
				AppendEdge(input, WuiEventKind::Text, codepoint);
			++pending.NextTextFrame;
			if (pending.NextTextFrame >= pending.TextFrames.size())
				complete();
			return;
		}
		complete();
	}
}
