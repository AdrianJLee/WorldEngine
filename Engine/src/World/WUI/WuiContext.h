#pragma once

#include "World/WUI/WuiCore.h"
#include "World/WUI/WuiOperationLog.h"
#include "World/WUI/WuiUndoStack.h"
#include "World/Core/Export.h"
#include "World/Core/Log.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <typeinfo>
#include <unordered_map>
#include <vector>

namespace World::Wui
{
	struct WuiInputState
	{
		glm::vec2 MousePos { 0, 0 };
		bool MouseDown[3] = { false, false, false };
		bool MouseClicked[3] = { false, false, false };
		bool MouseReleased[3] = { false, false, false };
		bool MouseDoubleClicked[3] = { false, false, false };
		float Wheel = 0;
		bool WantKeyboard = false;
		bool Ctrl = false, Shift = false, Alt = false;
		std::vector<uint32_t> KeyDown;
		std::vector<uint32_t> KeyPressed;
		std::vector<uint32_t> KeyRepeated;
		std::vector<uint32_t> TextInput;
		glm::vec2 ViewportSize { 1280, 720 };
		float FPS = 0;
	};

	struct WuiFocusable
	{
		WuiId Id = 0;
		WuiRect Rect { 0, 0, 0, 0 };
	};

	struct WuiClickOwner
	{
		WuiId Id = 0;
		WuiRect Rect { 0, 0, 0, 0 };
		bool Valid = false;
	};

	struct WuiOverlayRect
	{
		WuiRect Rect { 0, 0, 0, 0 };
		int Depth = 0;
		bool Delayed = false;
	};

	enum class WuiDrawKind : uint8_t
	{
		Rect,
		RectOutline,
		Text,
		Image,
		Quad,
		Gradient,
		ClipPush,
		ClipPop,
	};

	struct WuiDrawCommand
	{
		WuiDrawKind Kind = WuiDrawKind::Rect;
		WuiRect Rect;
		WuiColor Color;
		float Rounding = 0;
		float Thickness = 1;
		std::string Text;
		float FontSize = 15;
		bool Bold = false;
		uint64_t Image = 0;
		WuiRect Uv { 0, 0, 1, 1 };
		int TextSelStart = -1;
		int TextSelEnd = -1;
		int TextCursorByte = -1;
		std::array<glm::vec2, 4> Vertices { glm::vec2 { 0, 0 }, glm::vec2 { 0, 0 }, glm::vec2 { 0, 0 }, glm::vec2 { 0, 0 } };
		WuiFontFamily Family = WuiFontFamily::Ui;
		int TextCaretByte = -1;
		std::array<WuiColor, 4> Corners { WuiColor { 1, 1, 1, 1 }, WuiColor { 1, 1, 1, 1 },
			WuiColor { 1, 1, 1, 1 }, WuiColor { 1, 1, 1, 1 } };
		float ShadowSize = 0.0f;
		glm::vec2 ShadowOffset { 0.0f, 2.0f };
		WuiColor ShadowColor { 0.0f, 0.0f, 0.0f, 0.0f };
		float BevelStrength = 0.0f;
		glm::vec2 TextShadowOffset { 1.0f, 1.0f };
		WuiColor TextShadowColor { 0.0f, 0.0f, 0.0f, 0.0f };
		float TextOutlineSize = 0.0f;
		WuiColor TextOutlineColor { 0.0f, 0.0f, 0.0f, 0.0f };
		glm::vec4 NineSlice { 0.0f, 0.0f, 0.0f, 0.0f };
		glm::vec4 SourceSlice { -1.0f, -1.0f, -1.0f, -1.0f }; // texture pixels (left, top, right, bottom)
	};

	using WuiTextMeasureFn = std::function<float(std::string_view utf8, float fontSize, WuiFontFamily family)>;
	using WuiStyledMeasureFn = std::function<float(std::string_view, float, WuiFontFamily, bool)>;
	void WLD_API SetStyledMeasureHook(void* owner, WuiStyledMeasureFn fn);
	void WLD_API SetTextMeasureHook(void* owner, WuiTextMeasureFn fn);
	void WLD_API ClearTextMeasureHook(void* owner);
	float WLD_API MeasureTextWithHook(std::string_view utf8, float fontSize, WuiFontFamily family, bool bold = false);

	//
	std::vector<std::string> WLD_API WrapTextLines(std::string_view utf8, float fontSize, float maxWidth,
		WuiFontFamily family, bool keepEmptyLines = false, bool bold = false);
	float WLD_API MeasureWrappedTextHeight(std::string_view utf8, float fontSize, float maxWidth,
		WuiFontFamily family = WuiFontFamily::Ui, float lineSpacing = 3.0f);

	using WuiTextureResolveFn = std::function<uint64_t(std::string_view path)>;
	void WLD_API SetTextureResolveHook(void* owner, WuiTextureResolveFn fn);
	void WLD_API ClearTextureResolveHook(void* owner);
	uint64_t WLD_API ResolveTextureWithHook(std::string_view path);

	using WuiTextureThumbnailResolveFn = std::function<uint64_t(std::string_view path, bool* outFailed)>;
	void WLD_API SetTextureThumbnailResolveHook(void* owner, WuiTextureThumbnailResolveFn fn);
	void WLD_API ClearTextureThumbnailResolveHook(void* owner);
	uint64_t WLD_API ResolveTextureThumbnailWithHook(std::string_view path, bool* outFailed = nullptr);

	using WuiLocateAssetFn = std::function<bool(std::string_view path)>;
	void WLD_API SetLocateAssetHook(void* owner, WuiLocateAssetFn fn);
	void WLD_API ClearLocateAssetHook(void* owner);
	bool WLD_API LocateAssetWithHook(std::string_view path);

	WLD_API float UiScale();
	WLD_API void SetUiScale(float scale);

	class WLD_API WuiTextFocus
	{
	public:
		struct Entry
		{
			WuiId Id = 0;
			std::string Window;
			std::string Panel;
			bool ReleaseOnTab = false;
		};

		static WuiTextFocus& Get();

		void BeginContextFrame(const void* context);
		void Set(const void* context, WuiId id, std::string window, std::string panel, bool releaseOnTab = false);
		void Clear();

		bool Active() const { return !m_Entries.empty(); }
		const Entry* Current() const { return m_Entries.empty() ? nullptr : &m_Entries.back().Info; }
		WuiId Id() const { return m_Entries.empty() ? 0 : m_Entries.back().Info.Id; }
		const std::string& Window() const;
		const std::string& Panel() const;
		bool ReleaseOnTab() const { return !m_Entries.empty() && m_Entries.back().Info.ReleaseOnTab; }

	private:
		struct Item
		{
			const void* Context = nullptr;
			Entry Info;
		};
		std::vector<Item> m_Entries;
	};

	class WLD_API WuiContext
	{
	public:
		WuiContext();
		~WuiContext();

		void BeginFrame(const WuiInputState& input);
		void EndFrame();

		std::function<bool(std::string& out)> GetClipboard;
		std::function<bool(std::string_view text)> SetClipboard;

		WuiInputState& Input() { return m_Input; }
		const WuiInputState& Input() const { return m_Input; }
		std::vector<WuiDrawCommand>& Commands() { return m_OverlayDepth > 0 ? m_OverlayCommands : m_Commands; }
		const std::vector<WuiDrawCommand>& MainCommands() const { return m_Commands; }
		const std::vector<WuiDrawCommand>& OverlayCommands() const { return m_OverlayCommands; }
		void PushOverlay() { ++m_OverlayDepth; }
		void PopOverlay()
		{
			if (m_OverlayDepth > 0)
				--m_OverlayDepth;
		}
		void RegisterOverlayRect(const WuiRect& rect)
		{
			m_OverlayRects.push_back(WuiOverlayRect { rect, m_OverlayDepth, false });
		}
		void ConsumePointerClick(int button = 0)
		{
			if (button >= 0 && button < 3)
				m_PointerConsumedClick[button] = true;
		}
		bool IsPointerClickConsumed(int button = 0) const
		{
			return button >= 0 && button < 3 && m_PointerConsumedClick[button];
		}
		// Hands a click back to topmost overlays (script UI HUD) drawn after the panels that claimed it.
		void ClearPointerClickConsumed(int button = 0)
		{
			if (button < 0 || button >= 3)
				return;
			m_PointerConsumedClick[button] = false;
			m_ClickOwners[button] = WuiClickOwner {};
		}
		bool HitTestRaw(const WuiRect& rect, glm::vec2 point) const { return World::Wui::HitTest(rect, point); }
		WuiStyleSheet& Sheet() { return m_Sheet; }
		// Hosts that draw script UI away from the window origin (e.g. the editor viewport) set this
		// so `ui.*` rects land in window space for both hit-testing and drawing.
		void SetScriptUiOrigin(glm::vec2 origin) { m_ScriptUiOrigin = origin; }
		glm::vec2 ScriptUiOrigin() const { return m_ScriptUiOrigin; }

		void SetTooltip(std::string text) { m_Tooltip = std::move(text); }
		const std::string& Tooltip() const { return m_Tooltip; }

		void ErasePersist(WuiId id) { m_State.erase(id); }

		template <typename T>
		T& Persist(WuiId id, const T& initial)
		{
			struct Holder : WuiStateBase
			{
				Holder() { TypeName = typeid(T).name(); }
				T Value;
			};
			auto it = m_State.find(id);
			if (it == m_State.end())
			{
				auto holder = std::make_shared<Holder>();
				holder->Value = initial;
				m_State[id] = holder;
				return static_cast<Holder*>(holder.get())->Value;
			}
			if (!it->second->TypeName || std::strcmp(it->second->TypeName, typeid(T).name()) != 0)
				WLD_CORE_ERROR("WUI persisted state id {0} reused with different types ({1} vs {2})",
					id, it->second->TypeName ? it->second->TypeName : "null", typeid(T).name());
			return static_cast<Holder*>(it->second.get())->Value;
		}

		void PushStyle(const WuiStyle& style);
		void PopStyle();
		WuiStyle CurrentStyle() const;

		void SetFocus(WuiId id) { m_Focus = id; }
		WuiId Focus() const { return m_Focus; }
		void RegisterFocusable(WuiId id, const WuiRect& rect);
		void PushClipRect(const WuiRect& rect);
		void PopClipRect();
		bool ClipAllows(const WuiRect& rect) const;
		void SetWindowKey(std::string windowKey) { m_WindowKey = std::move(windowKey); }
		void SetPanelId(std::string panelId) { m_PanelId = std::move(panelId); }
		const std::string& WindowKey() const { return m_WindowKey; }
		const std::string& PanelId() const { return m_PanelId; }
		void SetTextInputActive(bool active, bool releaseOnTab = false);
		bool IsTextInputActive() const { return m_TextInputActive; }
		float MeasureTextWidth(std::string_view utf8, float fontSize, WuiFontFamily family = WuiFontFamily::Ui) const;
		void SetCursor(WuiCursor cursor) { m_Cursor = cursor; }
		WuiCursor Cursor() const { return m_Cursor; }
		uint64_t Frame() const { return m_Frame; }
		WuiOperationLog& Ops() { return m_Ops; }
		const WuiOperationLog& Ops() const { return m_Ops; }
		WuiUndoStack& History() { return m_History; }
		void RecordOp(std::string category, std::string action, std::string target, std::string detail);
		bool IsKeyPressed(uint32_t keyCode) const
		{
			return std::find(m_Input.KeyDown.begin(), m_Input.KeyDown.end(), keyCode) != m_Input.KeyDown.end();
		}
		bool WasKeyPressed(uint32_t keyCode) const
		{
			return std::find(m_Input.KeyPressed.begin(), m_Input.KeyPressed.end(), keyCode)
				!= m_Input.KeyPressed.end();
		}
		bool WasKeyRepeated(uint32_t keyCode) const
		{
			return std::find(m_Input.KeyRepeated.begin(), m_Input.KeyRepeated.end(), keyCode)
				!= m_Input.KeyRepeated.end();
		}
		bool WasKeyTriggered(uint32_t keyCode) const { return WasKeyPressed(keyCode) || WasKeyRepeated(keyCode); }
		bool IsHovered(const WuiRect& rect) const { return HitTest(rect, m_Input.MousePos); }
		bool IsClicked(const WuiRect& rect, int button = 0) const
		{
			if (IsPointerClickConsumed(button))
				return false;
			if (!HitTest(rect, m_Input.MousePos) || !m_Input.MouseClicked[button])
				return false;
			RecordClickOwner(button, 0, rect);
			return true;
		}
		bool IsClickCompleted(const WuiRect& rect, int button = 0) const
		{
			return IsClickCompleted(0, rect, button);
		}
		bool IsClickCompleted(WuiId id, const WuiRect& rect, int button = 0) const
		{
			if (IsPointerClickConsumed(button))
				return false;
			if (m_Input.MouseClicked[button])
			{
				if (!HitTest(rect, m_Input.MousePos))
					return false;
				const bool owned = m_ClickOwners[button].Valid;
				RecordClickOwner(button, id, rect);
				return m_Input.MouseReleased[button] && !owned;
			}
			if (!m_Input.MouseReleased[button])
				return false;
			const WuiClickOwner& owner = m_ClickOwners[button];
			if (!owner.Valid)
				return false;
			const bool sameRect = owner.Rect.X == rect.X && owner.Rect.Y == rect.Y
				&& owner.Rect.W == rect.W && owner.Rect.H == rect.H;
			const bool same = (id != 0 && owner.Id != 0) ? (owner.Id == id) : sameRect;
			return same && HitTest(rect, m_Input.MousePos);
		}
		bool IsDoubleClicked(const WuiRect& rect, int button = 0) const
		{
			if (IsPointerClickConsumed(button))
				return false;
			return HitTest(rect, m_Input.MousePos) && m_Input.MouseDoubleClicked[button];
		}

		void RecordMenuPress(WuiId id, const WuiRect& rect, int button = 0) const;
		bool IsMenuRelease(WuiId id, const WuiRect& rect, int button = 0) const;

		void OpenPopup(WuiId id);
		void ClosePopup(WuiId id);
		void CloseAllPopups() { m_OpenPopups.clear(); m_PopupOpenFrame.clear(); }
		bool IsPopupOpen(WuiId id) const;
		bool ClosePopupsOnOutsideClick(const std::vector<WuiId>& popups, const WuiRect& ignoreRect);
		void SetModal(WuiId id)
		{
			if (id != 0 && id != m_Modal)
				ConsumePointerClick(0);
			m_Modal = id;
		}
		void ClearModal() { m_Modal = 0; }
		WuiId Modal() const { return m_Modal; }
		void SetViewportSize(glm::vec2 size) { m_ViewportSize = size; }
		glm::vec2 ViewportSize() const { return m_ViewportSize; }

		void BeginDrag(WuiId id, const std::string& payload);
		bool IsDragActive(std::string* payload) const;
		void EndDrag();
		bool DropTarget(const WuiRect& rect);
		bool DropTarget(const WuiRect& rect, const std::string& payloadPrefix);
		void ClearDropTarget() { m_DropArmed = false; }
		bool AcceptDrop(std::string* payload);
		bool AcceptDrop(std::string* payload, const std::string& payloadPrefix);

		void PushHoverBlocker(const WuiRect& rect) { m_HoverBlockers.push_back(rect); }
		void ClearHoverBlockers() { m_HoverBlockers.clear(); }

	private:
		bool HitTest(const WuiRect& rect, glm::vec2 point) const;
		void RecordClickOwner(int button, WuiId id, const WuiRect& rect) const;
		bool PressInPanelWith(const WuiRect& item, int button) const;
		void NavigateFocus(const WuiInputState& input, bool textFocusActive, bool textReleaseOnTab);
		struct WuiStateBase
		{
			const char* TypeName = nullptr;
			virtual ~WuiStateBase() = default;
		};

		WuiInputState m_Input;
		std::vector<WuiDrawCommand> m_Commands;
		std::vector<WuiDrawCommand> m_OverlayCommands;
		int m_OverlayDepth = 0;
		std::vector<WuiOverlayRect> m_OverlayRects;
		std::vector<WuiOverlayRect> m_OverlayRectsLast;
		std::vector<WuiOverlayRect> m_UnderlayBlockers;
		bool m_PointerConsumedClick[3] = { false, false, false };
		mutable WuiClickOwner m_ClickOwners[3];
		glm::vec2 m_ScriptUiOrigin { 0.0f, 0.0f };
		glm::vec2 m_PressPos[3] { glm::vec2 { 0, 0 }, glm::vec2 { 0, 0 }, glm::vec2 { 0, 0 } };
		bool m_PressValid[3] = { false, false, false };
		bool m_PressOpenedPopup[3] = { false, false, false };
		std::unordered_map<WuiId, std::shared_ptr<WuiStateBase>> m_State;
		std::vector<WuiStyle> m_StyleStack;
		WuiStyleSheet m_Sheet;
		WuiId m_Focus = 0;
		std::vector<WuiFocusable> m_Focusables;
		std::vector<WuiFocusable> m_FocusablesPrev;
		std::vector<WuiRect> m_ClipStack;
		bool m_TextInputActive = false;
		bool m_TextInputReleaseOnTab = false;
		std::string m_WindowKey;
		std::string m_PanelId;
		std::string m_Tooltip;
		WuiCursor m_Cursor = WuiCursor::Arrow;
		std::vector<WuiId> m_OpenPopups;
		std::unordered_map<WuiId, uint64_t> m_PopupOpenFrame;
		WuiId m_Modal = 0;
		glm::vec2 m_ViewportSize { 1280, 720 };
		bool m_Dragging = false;
		WuiId m_DragId = 0;
		std::string m_DragPayload;
		bool m_DropArmed = false;
		bool m_DropAccepted = false;
		bool m_DragPending = false;
		std::vector<WuiRect> m_HoverBlockers;
		glm::vec2 m_DragPressPos { 0, 0 };
		uint64_t m_Frame = 0;
		WuiOperationLog m_Ops;
		WuiUndoStack m_History;
	};
}
