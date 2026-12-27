#include "wldpch.h"
#include "World/WUI/WuiContext.h"
#include "World/Core/KeyCodes.h"

#include <chrono>

namespace World::Wui
{
	namespace
	{
		struct TextMeasureHookState
		{
			std::vector<std::pair<void*, WuiStyledMeasureFn>> Entries;
		};

		TextMeasureHookState& MeasureHook()
		{
			static TextMeasureHookState hook;
			return hook;
		}

		struct TextureResolveHookState
		{
			std::vector<std::pair<void*, WuiTextureResolveFn>> Entries;
		};

		TextureResolveHookState& TextureHook()
		{
			static TextureResolveHookState hook;
			return hook;
		}

		struct TextureThumbnailResolveHookState
		{
			std::vector<std::pair<void*, WuiTextureThumbnailResolveFn>> Entries;
		};

		TextureThumbnailResolveHookState& TextureThumbnailHook()
		{
			static TextureThumbnailResolveHookState hook;
			return hook;
		}

		struct LocateAssetHookState
		{
			std::vector<std::pair<void*, WuiLocateAssetFn>> Entries;
		};

		LocateAssetHookState& LocateHook()
		{
			static LocateAssetHookState hook;
			return hook;
		}

		float FallbackAdvance(uint32_t codepoint, float fontSize)
		{
			return fontSize * (codepoint < 0x80 ? 0.6f : 1.0f);
		}

		template <typename Fn>
		void ForEachCodepoint(std::string_view text, Fn&& fn)
		{
			size_t i = 0;
			while (i < text.size())
			{
				const unsigned char c = static_cast<unsigned char>(text[i]);
				uint32_t cp = c;
				size_t length = 1;
				if (c >= 0xF0) { length = 4; cp = c & 0x07u; }
				else if (c >= 0xE0) { length = 3; cp = c & 0x0Fu; }
				else if (c >= 0xC0) { length = 2; cp = c & 0x1Fu; }
				if (i + length > text.size())
				{
					cp = 0xFFFD;
					length = 1;
				}
				for (size_t k = 1; k < length; ++k)
					cp = (cp << 6) | (static_cast<unsigned char>(text[i + k]) & 0x3Fu);
				fn(cp);
				i += length;
			}
		}

		bool SameOverlayRect(const WuiOverlayRect& a, const WuiOverlayRect& b)
		{
			return a.Depth == b.Depth && a.Rect.X == b.Rect.X && a.Rect.Y == b.Rect.Y
				&& a.Rect.W == b.Rect.W && a.Rect.H == b.Rect.H;
		}

		void TraceU28Block(const WuiInputState& input, uint64_t frame, const WuiOverlayRect& blocker)
		{
			if (!std::getenv("WLD_TRACE_UI"))
				return;
			static uint64_t lastLiveFrame = 0;
			static uint64_t lastDelayedFrame = 0;
			const char* kind = blocker.Delayed ? "delayed" : "live";
			if (blocker.Delayed)
			{
				if (lastDelayedFrame == frame)
					return;
				lastDelayedFrame = frame;
			}
			else
			{
				const bool released = input.MouseReleased[0] || input.MouseReleased[1] || input.MouseReleased[2];
				if (!released || lastLiveFrame == frame)
					return;
				lastLiveFrame = frame;
			}
			WLD_CORE_INFO("[wui-u28] {0} overlay blocked hit on frame {1}: rect=({2},{3},{4},{5}) depth={6}",
				kind, frame, static_cast<int>(blocker.Rect.X), static_cast<int>(blocker.Rect.Y),
				static_cast<int>(blocker.Rect.W), static_cast<int>(blocker.Rect.H), blocker.Depth);
		}
	}

	void SetTextMeasureHook(void* owner, WuiTextMeasureFn fn)
	{
		if (!fn) return ClearTextMeasureHook(owner);
		SetStyledMeasureHook(owner, [fn = std::move(fn)](std::string_view text, float size, WuiFontFamily family, bool)
		{
			return fn(text, size, family);
		});
	}

	void SetStyledMeasureHook(void* owner, WuiStyledMeasureFn fn)
	{
		auto& entries = MeasureHook().Entries;
		entries.erase(std::remove_if(entries.begin(), entries.end(),
			[&](const auto& entry) { return entry.first == owner; }), entries.end());
		entries.emplace_back(owner, std::move(fn));
	}

	void ClearTextMeasureHook(void* owner)
	{
		auto& entries = MeasureHook().Entries;
		entries.erase(std::remove_if(entries.begin(), entries.end(),
			[&](const auto& entry) { return entry.first == owner; }), entries.end());
	}

	std::vector<std::string> WrapTextLines(std::string_view utf8, float fontSize, float maxWidth,
		WuiFontFamily family, bool keepEmptyLines, bool bold)
	{
		std::vector<std::string> lines;
		const auto emit = [&](std::string_view paragraph)
		{
			if (maxWidth <= 0.0f)
			{
				if (keepEmptyLines || !paragraph.empty())
					lines.emplace_back(paragraph);
				return;
			}
			std::string current;
			std::size_t index = 0;
			std::size_t lastBreakInCurrent = std::string::npos;
			std::size_t lastBreakInParagraph = std::string::npos;

			while (index < paragraph.size())
			{
				const unsigned char lead = static_cast<unsigned char>(paragraph[index]);
				std::size_t length = 1;
				uint32_t codepoint = lead;
				if ((lead & 0xE0u) == 0xC0u) { length = 2; codepoint = lead & 0x1Fu; }
				else if ((lead & 0xF0u) == 0xE0u) { length = 3; codepoint = lead & 0x0Fu; }
				else if ((lead & 0xF8u) == 0xF0u) { length = 4; codepoint = lead & 0x07u; }
				length = std::min(length, paragraph.size() - index);
				for (std::size_t bi = 1; bi < length; ++bi)
					codepoint = (codepoint << 6) | (static_cast<unsigned char>(paragraph[index + bi]) & 0x3Fu);

				std::string candidate = current + std::string(paragraph.substr(index, length));
				if (!current.empty() && MeasureTextWithHook(candidate, fontSize, family, bold) > maxWidth)
				{
					if (lastBreakInCurrent != std::string::npos && lastBreakInCurrent > 0)
					{
						std::string lineToPush = current.substr(0, lastBreakInCurrent);
						while (!lineToPush.empty() && (lineToPush.back() == ' ' || lineToPush.back() == '\t'))
							lineToPush.pop_back();
						lines.push_back(std::move(lineToPush));
						index = lastBreakInParagraph;
						while (index < paragraph.size() && (paragraph[index] == ' ' || paragraph[index] == '\t'))
							++index;
						current.clear();
						lastBreakInCurrent = std::string::npos;
						lastBreakInParagraph = std::string::npos;
						continue;
					}
					lines.push_back(current);
					current.clear();
					lastBreakInCurrent = std::string::npos;
					lastBreakInParagraph = std::string::npos;
					continue;
				}
				current = std::move(candidate);
				index += length;

				if (codepoint == ' ' || codepoint == '\t')
				{
					lastBreakInCurrent = current.size();
					lastBreakInParagraph = index;
				}
				else if (codepoint >= 0x2E80)
				{
					lastBreakInCurrent = current.size();
					lastBreakInParagraph = index;
				}
				else if (codepoint == '-' || codepoint == '/' || codepoint == ',' || codepoint == ';')
				{
					lastBreakInCurrent = current.size();
					lastBreakInParagraph = index;
				}
			}
			if (keepEmptyLines || !current.empty())
				lines.push_back(current);
		};
		std::string paragraph;
		for (const char ch : utf8)
		{
			if (ch == '\n')
			{
				emit(paragraph);
				paragraph.clear();
				continue;
			}
			if (ch == '\r')
				continue;
			paragraph.push_back(ch);
		}
		emit(paragraph);
		if (lines.empty())
			lines.emplace_back();
		return lines;
	}

	float MeasureWrappedTextHeight(std::string_view utf8, float fontSize, float maxWidth,
		WuiFontFamily family, float lineSpacing)
	{
		const auto lines = WrapTextLines(utf8, fontSize, maxWidth, family, false);
		if (lines.empty())
			return 0.0f;
		const float lineHeight = fontSize + lineSpacing;
		return static_cast<float>(lines.size()) * lineHeight;
	}

	float MeasureTextWithHook(std::string_view utf8, float fontSize, WuiFontFamily family, bool bold)
	{
		const auto& entries = MeasureHook().Entries;
		if (!entries.empty() && entries.back().second)
			return entries.back().second(utf8, fontSize, family, bold);
		float width = 0;
		ForEachCodepoint(utf8, [&](uint32_t cp) { width += FallbackAdvance(cp, fontSize); });
		return width;
	}

	void SetTextureResolveHook(void* owner, WuiTextureResolveFn fn)
	{
		auto& entries = TextureHook().Entries;
		entries.erase(std::remove_if(entries.begin(), entries.end(),
			[&](const auto& entry) { return entry.first == owner; }), entries.end());
		entries.emplace_back(owner, std::move(fn));
	}

	void ClearTextureResolveHook(void* owner)
	{
		auto& entries = TextureHook().Entries;
		entries.erase(std::remove_if(entries.begin(), entries.end(),
			[&](const auto& entry) { return entry.first == owner; }), entries.end());
	}

	uint64_t ResolveTextureWithHook(std::string_view path)
	{
		if (path.empty())
			return 0;
		const auto& entries = TextureHook().Entries;
		if (entries.empty() || !entries.back().second)
			return 0;
		return entries.back().second(path);
	}

	void SetTextureThumbnailResolveHook(void* owner, WuiTextureThumbnailResolveFn fn)
	{
		auto& entries = TextureThumbnailHook().Entries;
		entries.erase(std::remove_if(entries.begin(), entries.end(),
			[&](const auto& entry) { return entry.first == owner; }), entries.end());
		entries.emplace_back(owner, std::move(fn));
	}

	void ClearTextureThumbnailResolveHook(void* owner)
	{
		auto& entries = TextureThumbnailHook().Entries;
		entries.erase(std::remove_if(entries.begin(), entries.end(),
			[&](const auto& entry) { return entry.first == owner; }), entries.end());
	}

	uint64_t ResolveTextureThumbnailWithHook(std::string_view path, bool* outFailed)
	{
		if (outFailed) *outFailed = false;
		if (path.empty())
		{
			if (outFailed) *outFailed = true;
			return 0;
		}
		const auto& entries = TextureThumbnailHook().Entries;
		if (!entries.empty() && entries.back().second)
			return entries.back().second(path, outFailed);
		return ResolveTextureWithHook(path);
	}

	void SetLocateAssetHook(void* owner, WuiLocateAssetFn fn)
	{
		auto& entries = LocateHook().Entries;
		entries.erase(std::remove_if(entries.begin(), entries.end(),
			[&](const auto& entry) { return entry.first == owner; }), entries.end());
		entries.emplace_back(owner, std::move(fn));
	}

	void ClearLocateAssetHook(void* owner)
	{
		auto& entries = LocateHook().Entries;
		entries.erase(std::remove_if(entries.begin(), entries.end(),
			[&](const auto& entry) { return entry.first == owner; }), entries.end());
	}

	bool LocateAssetWithHook(std::string_view path)
	{
		if (path.empty())
			return false;
		const auto& entries = LocateHook().Entries;
		if (entries.empty() || !entries.back().second)
			return false;
		return entries.back().second(path);
	}

	WuiTextFocus& WuiTextFocus::Get()
	{
		static WuiTextFocus instance;
		return instance;
	}

	void WuiTextFocus::BeginContextFrame(const void* context)
	{
		m_Entries.erase(std::remove_if(m_Entries.begin(), m_Entries.end(),
			[&](const Item& item) { return item.Context == context; }), m_Entries.end());
	}

	void WuiTextFocus::Set(const void* context, WuiId id, std::string window, std::string panel,
		bool releaseOnTab)
	{
		BeginContextFrame(context);
		if (id == 0)
			return;
		Item item;
		item.Context = context;
		item.Info.Id = id;
		item.Info.Window = std::move(window);
		item.Info.Panel = std::move(panel);
		item.Info.ReleaseOnTab = releaseOnTab;
		m_Entries.push_back(std::move(item));
	}

	void WuiTextFocus::Clear()
	{
		m_Entries.clear();
	}

	const std::string& WuiTextFocus::Window() const
	{
		static const std::string empty;
		return m_Entries.empty() ? empty : m_Entries.back().Info.Window;
	}

	const std::string& WuiTextFocus::Panel() const
	{
		static const std::string empty;
		return m_Entries.empty() ? empty : m_Entries.back().Info.Panel;
	}

	WuiContext::WuiContext()
	{
		m_StyleStack.push_back({});
	}

	WuiContext::~WuiContext()
	{
		WuiTextFocus::Get().BeginContextFrame(this);
	}

	void WuiContext::BeginFrame(const WuiInputState& input)
	{
		m_Input = input;
		m_ViewportSize = input.ViewportSize;
		const bool textFocusActive = m_TextInputActive || WuiTextFocus::Get().Active();
		const bool textReleaseOnTab = m_TextInputActive ? m_TextInputReleaseOnTab
			: WuiTextFocus::Get().ReleaseOnTab();
		m_TextInputActive = false;
		m_TextInputReleaseOnTab = false;
		WuiTextFocus::Get().BeginContextFrame(this);
		m_Cursor = WuiCursor::Arrow;
		m_Commands.clear();
		m_OverlayCommands.clear();
		m_OverlayDepth = 0;
		m_PointerConsumedClick[0] = m_PointerConsumedClick[1] = m_PointerConsumedClick[2] = false;
		m_UnderlayBlockers.clear();
		for (const WuiOverlayRect& rect : m_OverlayRects)
			m_UnderlayBlockers.push_back(rect);
		for (const WuiOverlayRect& rect : m_OverlayRectsLast)
		{
			const bool stillRegistered = std::any_of(m_OverlayRects.begin(), m_OverlayRects.end(),
				[&](const WuiOverlayRect& other) { return SameOverlayRect(other, rect); });
			if (stillRegistered)
				continue;
			WuiOverlayRect delayed = rect;
			delayed.Delayed = true;
			m_UnderlayBlockers.push_back(delayed);
		}
		m_OverlayRectsLast = std::move(m_OverlayRects);
		m_OverlayRects.clear();
		m_HoverBlockers.clear();
		m_Tooltip.clear();
		for (int button = 0; button < 3; ++button)
		{
			if (m_Input.MouseClicked[button] || (!m_Input.MouseDown[button] && !m_Input.MouseReleased[button]))
				m_ClickOwners[button] = WuiClickOwner {};
		}
		for (int button = 0; button < 3; ++button)
		{
			if (m_Input.MouseClicked[button])
			{
				m_PressPos[button] = m_Input.MousePos;
				m_PressValid[button] = true;
				m_PressOpenedPopup[button] = false;
			}
			else if (!m_Input.MouseDown[button] && !m_Input.MouseReleased[button])
			{
				m_PressValid[button] = false;
				m_PressOpenedPopup[button] = false;
			}
		}
		m_FocusablesPrev = std::move(m_Focusables);
		m_Focusables.clear();
		NavigateFocus(m_Input, textFocusActive, textReleaseOnTab);
		++m_Frame;
	}

	void WuiContext::RegisterFocusable(WuiId id, const WuiRect& rect)
	{
		if (id == 0)
			return;
		for (WuiFocusable& entry : m_Focusables)
			if (entry.Id == id)
			{
				entry.Rect = rect;
				return;
			}
		m_Focusables.push_back(WuiFocusable { id, rect });
	}

	void WuiContext::PushClipRect(const WuiRect& rect)
	{
		m_ClipStack.push_back(rect);
	}

	void WuiContext::PopClipRect()
	{
		if (!m_ClipStack.empty())
			m_ClipStack.pop_back();
	}

	bool WuiContext::ClipAllows(const WuiRect& rect) const
	{
		if (m_ClipStack.empty())
			return true;
		const WuiRect& clip = m_ClipStack.back();
		return rect.X + rect.W > clip.X && rect.X < clip.X + clip.W
			&& rect.Y + rect.H > clip.Y && rect.Y < clip.Y + clip.H;
	}

	void WuiContext::NavigateFocus(const WuiInputState& input, bool textFocusActive, bool textReleaseOnTab)
	{
		bool forward = false;
		bool backward = false;
		for (uint32_t key : input.KeyPressed)
		{
			if (key != KeyCodes::Tab)
				continue;
			if (input.Shift)
				backward = true;
			else
				forward = true;
		}
		if (textFocusActive && !(textReleaseOnTab && (forward || backward)))
			return;
		const bool escapePressed = std::find(input.KeyPressed.begin(), input.KeyPressed.end(), KeyCodes::Escape)
			!= input.KeyPressed.end();
		const bool focusOwnedByTable = std::any_of(m_FocusablesPrev.begin(), m_FocusablesPrev.end(),
			[&](const WuiFocusable& entry) { return entry.Id == m_Focus; });
		if (!forward && !backward)
		{
			if (escapePressed && focusOwnedByTable)
				SetFocus(0);
			return;
		}
		if (m_FocusablesPrev.empty())
			return;
		std::vector<WuiId> order;
		order.reserve(m_FocusablesPrev.size());
		for (const WuiFocusable& entry : m_FocusablesPrev)
			order.push_back(entry.Id);
		if (const std::optional<WuiId> next = NextFocus(order, m_Focus, backward))
			SetFocus(*next);
	}

	void WuiContext::SetTextInputActive(bool active, bool releaseOnTab)
	{
		m_TextInputActive = active;
		m_TextInputReleaseOnTab = active && releaseOnTab;
		if (active && m_Focus != 0)
			WuiTextFocus::Get().Set(this, m_Focus, m_WindowKey, m_PanelId, m_TextInputReleaseOnTab);
		else if (!active)
			WuiTextFocus::Get().BeginContextFrame(this);
	}

	float WuiContext::MeasureTextWidth(std::string_view utf8, float fontSize, WuiFontFamily family) const
	{
		return World::Wui::MeasureTextWithHook(utf8, fontSize, family);
	}

	bool WuiContext::HitTest(const WuiRect& rect, glm::vec2 point) const
	{
		if (!World::Wui::HitTest(rect, point))
			return false;
		for (const WuiRect& clip : m_ClipStack)
		{
			if (!clip.Contains(point))
				return false;
		}
		for (const WuiOverlayRect& overlay : m_UnderlayBlockers)
		{
			if (!overlay.Rect.Contains(point))
				continue;
			const int blockingDepth = std::max(overlay.Depth, 1);
			if (m_OverlayDepth < blockingDepth)
			{
				TraceU28Block(m_Input, m_Frame, overlay);
				return false;
			}
		}
		for (const WuiRect& blocker : m_HoverBlockers)
			if (blocker.Contains(point))
				return false;
		return true;
	}

	void WuiContext::RecordClickOwner(int button, WuiId id, const WuiRect& rect) const
	{
		if (button < 0 || button > 2)
			return;
		WuiClickOwner& owner = m_ClickOwners[button];
		if (owner.Valid)
		{
			if (HitTestRaw(owner.Rect, m_Input.MousePos))
				return;
		}
		owner.Id = id;
		owner.Rect = rect;
		owner.Valid = true;
	}

	void WuiContext::RecordMenuPress(WuiId id, const WuiRect& rect, int button) const
	{
		if (button < 0 || button > 2)
			return;
		if (IsPointerClickConsumed(button))
			return;
		if (!m_Input.MouseClicked[button])
			return;
		if (!HitTest(rect, m_Input.MousePos))
			return;
		if (std::getenv("WLD_U30_TRACE"))
			WLD_CORE_INFO("[wui-u30] record-press id={0} rect=({1},{2},{3},{4}) ownerValid={5}",
				id, rect.X, rect.Y, rect.W, rect.H, m_ClickOwners[button].Valid ? 1 : 0);
		RecordClickOwner(button, id, rect);
	}

	bool WuiContext::PressInPanelWith(const WuiRect& item, int button) const
	{
		if (button < 0 || button > 2 || !m_PressValid[button])
			return false;
		const glm::vec2 press = m_PressPos[button];
		const glm::vec2 itemCenter { item.X + item.W * 0.5f, item.Y + item.H * 0.5f };
		const WuiOverlayRect* panel = nullptr;
		float panelArea = 0.0f;
		const auto consider = [&](const WuiOverlayRect& overlay)
		{
			if (overlay.Depth < 1 || overlay.Delayed || !overlay.Rect.Contains(itemCenter))
				return;
			const float area = overlay.Rect.W * overlay.Rect.H;
			if (panel == nullptr || area < panelArea)
			{
				panel = &overlay;
				panelArea = area;
			}
		};
		for (const WuiOverlayRect& overlay : m_OverlayRects)
			consider(overlay);
		for (const WuiOverlayRect& overlay : m_UnderlayBlockers)
			consider(overlay);
		return panel != nullptr && panel->Rect.Contains(press);
	}

	bool WuiContext::IsMenuRelease(WuiId id, const WuiRect& rect, int button) const
	{
		if (std::getenv("WLD_U30_TRACE") && m_Input.MouseReleased[button]
			&& HitTestRaw(rect, m_Input.MousePos))
			WLD_CORE_INFO("[wui-u30] release id={0} hit={1} ownerValid={2} ownerId={3} pressValid={4}"
				" press=({5},{6}) opened={7} consumed={8}",
				id, HitTest(rect, m_Input.MousePos) ? 1 : 0, m_ClickOwners[button].Valid ? 1 : 0,
				m_ClickOwners[button].Id, m_PressValid[button] ? 1 : 0,
				m_PressPos[button].x, m_PressPos[button].y, m_PressOpenedPopup[button] ? 1 : 0,
				IsPointerClickConsumed(button) ? 1 : 0);
		if (button < 0 || button > 2)
			return false;
		if (IsPointerClickConsumed(button))
			return false;
		if (!m_Input.MouseReleased[button])
			return false;
		if (!HitTest(rect, m_Input.MousePos))
			return false;
		const WuiClickOwner& owner = m_ClickOwners[button];
		if (owner.Valid)
		{
			const bool sameId = id != 0 && owner.Id == id;
			const bool sameRect = owner.Rect.X == rect.X && owner.Rect.Y == rect.Y
				&& owner.Rect.W == rect.W && owner.Rect.H == rect.H;
			if (sameId || sameRect)
				return true;
		}
		if (PressInPanelWith(rect, button))
			return true;
		const bool openedByPress = m_PressValid[button] && m_PressOpenedPopup[button];
		if (std::getenv("WLD_TRACE_UI"))
			WLD_CORE_INFO("[wui-u30] release id={0} ownerMatch={1} pressInPanel={2} openedByPress={3} (valid={4} opened={5})",
				id, owner.Valid ? 1 : 0, PressInPanelWith(rect, button) ? 1 : 0, openedByPress ? 1 : 0,
				m_PressValid[button] ? 1 : 0, m_PressOpenedPopup[button] ? 1 : 0);
		return openedByPress;
	}

	void WuiContext::EndFrame()
	{
		for (int button = 0; button < 3; ++button)
			if (!m_Input.MouseDown[button])
			{
				m_ClickOwners[button] = WuiClickOwner {};
				m_PressValid[button] = false;
				m_PressOpenedPopup[button] = false;
			}
		if (m_DragPending && !m_Dragging)
		{
			if (!m_Input.MouseDown[0])
			{
				m_DragPending = false;
				m_DragPayload.clear();
				m_DragId = 0;
			}
			else if (glm::length(m_Input.MousePos - m_DragPressPos) > 4.0f)
			{
				m_Dragging = true;
				RecordOp("drag", "active", m_DragPayload, "");
			}
		}
		if (m_Dragging && m_Input.MouseReleased[0])
		{
			m_DropAccepted = m_DropArmed;
			RecordOp("drag", "release", m_DragPayload, m_DropArmed ? "armed" : "no-target");
			if (std::getenv("WLD_TRACE_UI"))
				WLD_CORE_INFO("[wui-drag] release consumed: payload={0}", m_DragPayload);
			m_Dragging = false;
			m_DragId = 0;
			m_DropArmed = false;
			m_DragPending = false;
		}
		else
		{
			if (m_Dragging && !m_Input.MouseDown[0] && !m_Input.MouseReleased[0])
			{
				static int traced = 0;
				if (std::getenv("WLD_TRACE_UI") && traced < 6)
				{
					++traced;
					WLD_CORE_WARN("[wui-drag] STUCK: dragging with no down/up flag, payload={0}", m_DragPayload);
				}
			}
			m_DropAccepted = false;
			if (m_DragPending && m_Input.MouseReleased[0])
			{
				m_DragPending = false;
				m_DragPayload.clear();
				m_DragId = 0;
			}
		}
		if (m_Focus != 0)
		{
			const bool wasRegistered = std::any_of(m_FocusablesPrev.begin(), m_FocusablesPrev.end(),
				[&](const WuiFocusable& entry) { return entry.Id == m_Focus; });
			const bool stillRegistered = std::any_of(m_Focusables.begin(), m_Focusables.end(),
				[&](const WuiFocusable& entry) { return entry.Id == m_Focus; });
			if (wasRegistered && !stillRegistered)
				SetFocus(0);
		}
	}

	void WuiContext::RecordOp(std::string category, std::string action, std::string target, std::string detail)
	{
		const double timeMs = static_cast<double>(
			std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
		m_Ops.Record(m_Frame, timeMs, std::move(category), std::move(action), std::move(target), std::move(detail));
	}

	void WuiContext::PushStyle(const WuiStyle& style)
	{
		m_StyleStack.push_back(CurrentStyle().Overlay(style));
	}

	void WuiContext::PopStyle()
	{
		if (m_StyleStack.size() > 1)
			m_StyleStack.pop_back();
	}

	WuiStyle WuiContext::CurrentStyle() const
	{
		return m_StyleStack.back();
	}

	void WuiContext::OpenPopup(WuiId id)
	{
		const bool wasOpen = std::find(m_OpenPopups.begin(), m_OpenPopups.end(), id) != m_OpenPopups.end();
		if (!wasOpen)
		{
			m_OpenPopups.push_back(id);
			RecordOp("popup", "open", std::to_string(id), "");
			ConsumePointerClick(0);
			ConsumePointerClick(1);
			for (int button = 0; button < 3; ++button)
				if (m_PressValid[button])
					m_PressOpenedPopup[button] = true;
			if (std::getenv("WLD_TRACE_UI"))
				WLD_CORE_INFO("[wui-u30] popup open id={0} press0(valid={1} down={2} clicked={3}) opened0={4}",
					id, m_PressValid[0] ? 1 : 0, m_Input.MouseDown[0] ? 1 : 0,
					m_Input.MouseClicked[0] ? 1 : 0, m_PressOpenedPopup[0] ? 1 : 0);
		}
		m_PopupOpenFrame[id] = m_Frame;
	}

	void WuiContext::ClosePopup(WuiId id)
	{
		auto it = std::find(m_OpenPopups.begin(), m_OpenPopups.end(), id);
		if (it != m_OpenPopups.end())
		{
			m_OpenPopups.erase(it);
			RecordOp("popup", "close", std::to_string(id), "");
		}
		m_PopupOpenFrame.erase(id);
	}

	bool WuiContext::IsPopupOpen(WuiId id) const
	{
		return std::find(m_OpenPopups.begin(), m_OpenPopups.end(), id) != m_OpenPopups.end();
	}

	bool WuiContext::ClosePopupsOnOutsideClick(const std::vector<WuiId>& popups, const WuiRect& ignoreRect)
	{
		if (!m_Input.MouseClicked[0] && !m_Input.MouseClicked[1])
			return false;
		if (HitTestRaw(ignoreRect, m_Input.MousePos))
			return false;
		for (WuiId popup : popups)
		{
			auto frameIt = m_PopupOpenFrame.find(popup);
			if (frameIt != m_PopupOpenFrame.end() && frameIt->second == m_Frame)
				continue;
			ClosePopup(popup);
		}
		return true;
	}

	void WuiContext::BeginDrag(WuiId id, const std::string& payload)
	{
		if (m_Dragging || !m_Input.MouseDown[0])
			return;
		if (!m_DragPending)
		{
			m_DragPending = true;
			m_DragPressPos = m_Input.MousePos;
			m_DragId = id;
			m_DragPayload = payload;
			m_DropArmed = false;
			RecordOp("drag", "press", m_DragPayload, "");
			return;
		}
		if (glm::length(m_Input.MousePos - m_DragPressPos) > 4.0f)
		{
			m_Dragging = true;
			RecordOp("drag", "active", m_DragPayload, "");
		}
	}

	bool WuiContext::IsDragActive(std::string* payload) const
	{
		if (m_Dragging && payload)
			*payload = m_DragPayload;
		return m_Dragging;
	}

	void WuiContext::EndDrag()
	{
		m_Dragging = false;
		m_DragPending = false;
		m_DropArmed = false;
		m_DropAccepted = false;
		m_DragPayload.clear();
		m_DragId = 0;
	}

	bool WuiContext::DropTarget(const WuiRect& rect)
	{
		return DropTarget(rect, {});
	}

	bool WuiContext::DropTarget(const WuiRect& rect, const std::string& payloadPrefix)
	{
		if (!m_Dragging)
			return false;
		if (!payloadPrefix.empty() && m_DragPayload.rfind(payloadPrefix, 0) != 0)
			return false;
		if (HitTest(rect, m_Input.MousePos))
			m_DropArmed = true;
		return false;
	}

	bool WuiContext::AcceptDrop(std::string* payload)
	{
		return AcceptDrop(payload, {});
	}

	bool WuiContext::AcceptDrop(std::string* payload, const std::string& payloadPrefix)
	{
		if (!m_DropAccepted)
			return false;
		if (!payloadPrefix.empty() && m_DragPayload.rfind(payloadPrefix, 0) != 0)
			return false;
		if (payload)
			*payload = m_DragPayload;
		m_DropAccepted = false;
		RecordOp("drag", "accept", payload ? *payload : m_DragPayload, "");
		m_DragPayload.clear();
		return true;
	}
}
