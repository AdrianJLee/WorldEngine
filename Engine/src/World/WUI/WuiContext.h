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
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <typeinfo>
#include <unordered_map>
#include <vector>

namespace World::UI { struct UiEffectPass; }

namespace World::Wui
{
	class WuiTree;
	class WuiEventRouter;
	class WuiAccessibility;
	class WuiPanelInputScope;
	struct WuiAccessNode;
	namespace WuiWidgetsDetail { class WuiDeferredPopupScope; class WuiComboPopupScope; struct AutoPopupFrame; }
	template<class T> class WuiNumericSession;

	enum class WuiTargetIntent : uint8_t { Activate, Press, Drag, Text };
	struct WuiTargetInput
	{
		bool Pressed = false, DoubleClicked = false, Held = false, Released = false, Activated = false, Cancelled = false;
		glm::vec2 PressPosition {}, ReleasePosition {};
		uint64_t Generation = 0;
	};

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
		std::vector<WuiInputEvent> Events;
		uint64_t SourceMount = 0;
	};

	struct WuiFocusable
	{
		WuiId Id = 0;
		WuiRect Rect { 0, 0, 0, 0 };
		uint64_t Scope = 0;
		std::array<uint64_t, 3> Edit {};
	};
	static_assert(sizeof(WuiFocusable) == 56 && offsetof(WuiFocusable, Id) == 0
		&& offsetof(WuiFocusable, Rect) == 4 && offsetof(WuiFocusable, Scope) == 24
		&& offsetof(WuiFocusable, Edit) == 32);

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
		uint64_t Owner = 0;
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
		EffectBegin,
		EffectEnd,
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
		std::shared_ptr<const std::vector<UI::UiEffectPass>> Effects;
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
	// Native platform handle (HWND on Windows). Pass null to query the
	// personal multiplier without applying the current monitor's DPI.
	WLD_API float WindowUiScale(void* platformWindowHandle);

	class WLD_API ScopedWindowDpi
	{
	public:
		// Null selects legacy, unscoped scaling (e.g. the runtime host).
		explicit ScopedWindowDpi(void* platformWindowHandle);
		~ScopedWindowDpi();
		ScopedWindowDpi(const ScopedWindowDpi&) = delete;
		ScopedWindowDpi& operator=(const ScopedWindowDpi&) = delete;
	private:
		float m_Previous;
	};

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
		// A dormant window cannot deliver the key-up events which normally
		// retire its shortcut guard. Retire only this context's held keys.
		void ReleaseContext(const void* context)
		{
			BeginContextFrame(context);
			TrackKeys(context, {}, false);
		}
		void Set(const void* context, WuiId id, std::string window, std::string panel, bool releaseOnTab = false);
		void Clear();

		bool Active() const { return !m_Entries.empty(); }
		bool BlocksKey(uint32_t key) const;
		bool BlocksShortcuts() const;
		const Entry* Current() const { return m_Entries.empty() ? nullptr : &m_Entries.back().Info; }
		WuiId Id() const { return m_Entries.empty() ? 0 : m_Entries.back().Info.Id; }
		const std::string& Window() const;
		const std::string& Panel() const;
		bool ReleaseOnTab() const { return !m_Entries.empty() && m_Entries.back().Info.ReleaseOnTab; }

	private:
		friend class WuiContext;
		void TrackKeys(const void* context, const std::vector<uint32_t>& down, bool guarded);
		struct KeyGuard
		{
			std::vector<uint32_t> Held;
			bool Guarded = false;
		};
		std::unordered_map<const void*, KeyGuard> m_Keys;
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
		// Explicit swapchain hosts report success after drawing. A headless /
		// legacy context publishes synchronously at EndFrame.
		void SetDeferredPresentation(bool deferred);
		void PresentFrame(bool success);
		void OnFramePresented(std::function<void(bool)> callback);
		void CopyPointerEvents(uint64_t generation, WuiInputState& out) const;
		// Save the returned binding and pass it back to restore a nested edit range.
		using EditBinding = std::array<uint64_t, 3>;
		EditBinding SetEditBinding(uint64_t document, uint64_t object, uint64_t range = 0)
			{ return SetEditBinding(EditBinding { document, object, range }); }
		EditBinding SetEditBinding(EditBinding next)
			{ m_EditBinding.swap(next); return next; }
		EditBinding CurrentEditBinding() const { return m_EditBinding; }
		// Session-only view fields may retain partial input, but do not block Save All.
		static constexpr uint64_t TransientEditDocument = UINT64_MAX;
		// A zero document counts persistable drafts. Explicit discard still covers all.
		size_t PendingScopeDrafts(uint64_t scope) const;
		size_t PendingNumericDrafts(uint64_t document = 0, uint64_t object = 0, WuiId field = 0) const;
		size_t DiscardNumericDrafts(uint64_t document = 0, uint64_t object = 0, WuiId field = 0);
		uint64_t PresentedFrame() const;
		uint64_t Mount() const;
		void SetBindingScope(uint64_t scope) { m_BindingScope = scope; }
		uint64_t BindingScope() const { return m_BindingScope; }
		bool ActivateButton(WuiId id, const WuiRect& rect, bool enabled = true, uint64_t binding = 0);
		// Custom-painted children use stable IDs and an optional model binding.
		// A drag or caret can start on press, a command activates on matching up.
		WuiTargetInput RouteTarget(WuiId id, const WuiRect& rect, const char* kind,
			WuiTargetIntent intent, bool enabled = true, uint64_t binding = 0, int button = 0);
		WuiTargetInput RouteDragTarget(WuiId id, const WuiRect& rect, const char* kind,
			bool enabled = true, uint64_t binding = 0, int button = 0)
		{
			return RouteTarget(id, rect, kind, WuiTargetIntent::Drag, enabled, binding, button);
		}
		WuiTargetInput RouteActionTarget(WuiId id, const WuiRect& rect, const char* kind,
			bool enabled = true, uint64_t binding = 0, int button = 0)
		{
			return RouteTarget(id, rect, kind, WuiTargetIntent::Activate, enabled, binding, button);
		}
		uint64_t KeyboardPanel() const { return m_KeyboardPanel; }
		void QueueCommand(std::function<void()> command);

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
			m_OverlayRects.push_back(WuiOverlayRect { rect, m_OverlayDepth, false, m_ActivePanel });
		}
		// Dismissal consumes the press and cancels the corresponding capture.
		void ConsumePointerClick(int button = 0);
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

		void ErasePersist(WuiId id) { StateForScope().erase(id); }
		void ForgetBindingScope(uint64_t scope);
		// Only nonzero panel scopes can migrate between distinct contexts.
		// CanMove checks conflicts without changing either host. An empty
		// source is valid, but Move returns true only if it moved state.
		bool HasBindingScopeState(uint64_t scope) const;
		bool CanMoveBindingScopeTo(uint64_t scope, const WuiContext& target) const;
		bool MoveBindingScopeTo(uint64_t scope, WuiContext& target);

		template <typename T>
		T& Persist(WuiId id, const T& initial)
		{
			return PersistImpl(id, initial, false);
		}

	private:
		template <typename T>
		T& PersistImpl(WuiId id, const T& initial, bool windowLocal)
		{
			struct Holder : WuiStateBase
			{
				Holder() { TypeName = typeid(T).name(); }
				T Value;
			};
			auto& state = windowLocal ? m_State : StateForScope();
			auto it = state.find(id);
			if (it == state.end())
			{
				auto holder = std::make_shared<Holder>();
				holder->Value = initial;
				state[id] = holder;
				return static_cast<Holder*>(holder.get())->Value;
			}
			if (!it->second->TypeName || std::strcmp(it->second->TypeName, typeid(T).name()) != 0)
			{
				WLD_CORE_ERROR("WUI persisted state id {0} reused with different types ({1} vs {2})",
					id, it->second->TypeName ? it->second->TypeName : "null", typeid(T).name());
				auto holder = std::make_shared<Holder>();
				holder->Value = initial;
				it->second = holder;
			}
			return static_cast<Holder*>(it->second.get())->Value;
		}

	public:
		void PushStyle(const WuiStyle& style);
		void PopStyle();
		WuiStyle CurrentStyle() const;

		void SetFocus(WuiId id);
		WuiId Focus() const { return m_FocusScope == m_BindingScope && m_FocusPanel == m_ActivePanel && m_FocusBinding == m_EditBinding ? m_Focus : 0; }
		void RegisterFocusable(WuiId id, const WuiRect& rect);
		void PushClipRect(const WuiRect& rect);
		void PopClipRect();
		bool ClipAllows(const WuiRect& rect) const;
		// Screen-space drag bridges must use the same clipped target as local input.
		WuiRect ClippedRect(WuiRect rect) const;
		void SetWindowKey(std::string windowKey);
		void SetPanelId(std::string panelId);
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
		bool IsHoveredAt(const WuiRect& rect, glm::vec2 point) const { return HitTest(rect, point); }
		bool IsClicked(const WuiRect& rect, int button = 0) const
		{
			if (button < 0 || button >= 3 || IsPointerClickConsumed(button) || IsRoutedPointer(button))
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
			if (button < 0 || button >= 3 || IsPointerClickConsumed(button) || IsRoutedPointer(button))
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
			if (button < 0 || button >= 3 || IsPointerClickConsumed(button) || IsRoutedPointer(button))
				return false;
			return HitTest(rect, m_Input.MousePos) && m_Input.MouseDoubleClicked[button];
		}

		void RecordMenuPress(WuiId id, const WuiRect& rect, int button = 0) const;
		bool IsMenuRelease(WuiId id, const WuiRect& rect, int button = 0) const;

		void OpenPopup(WuiId id);
		void ClosePopup(WuiId id);
		void CloseAllPopups() { m_OpenPopups.clear(); m_PopupOpenFrame.clear(); m_PopupOwners.clear(); }
		bool IsPopupOpen(WuiId id) const;
		bool HasOpenPopup() const { return !m_OpenPopups.empty(); }
		bool ClosePopupsOnOutsideClick(const std::vector<WuiId>& popups, const WuiRect& ignoreRect);
		void SetModal(WuiId id);
		void ClearModal() { SetModal(0); }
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
		void PopHoverBlocker() { if (!m_HoverBlockers.empty()) m_HoverBlockers.pop_back(); }
		void ClearHoverBlockers() { m_HoverBlockers.clear(); }

	private:
		friend class WuiAccessibility;
		friend WLD_API void EndModalInputBlock(WuiContext& ctx);
		friend class WuiPanelInputScope;
		friend class WuiWidgetsDetail::WuiDeferredPopupScope;
		friend class WuiWidgetsDetail::WuiComboPopupScope;
		friend struct WuiWidgetsDetail::AutoPopupFrame;
		std::vector<WuiAccessNode>& PopupAccess();
		void SwapPopupClientSize(glm::vec2& size);
		friend class WuiEventRouter;
		template<class T> friend class WuiNumericSession;
		void NotifyPresented(bool success) noexcept;
		void RetirePresentedScope(uint64_t scope);
		EditBinding m_EditBinding {}, m_FocusBinding {}, m_PreModalBinding {};
		std::vector<std::function<void(bool)>> m_PresentCallbacks;
		bool IsRoutedPointer(int button) const;
		std::unique_ptr<WuiTree> m_Tree;
		std::unique_ptr<WuiEventRouter> m_Router;
		uint64_t m_BindingScope = 0;
		uint64_t m_ActivePanel = 0, m_KeyboardPanel = 0, m_FocusPanel = 0, m_ModalPanel = 0, m_PreModalPanel = 0;
		WuiRect m_PanelBounds {};
		int m_PanelLayer = 0;
		std::unordered_map<WuiId, uint64_t> m_PopupOwners;
		bool m_DeferredPresentation = false;
		bool m_KeyActivated = false;
		WuiId m_PreModalFocus = 0;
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
		using StateMap = std::unordered_map<WuiId, std::shared_ptr<WuiStateBase>>;
		StateMap& StateForScope() { return m_BindingScope ? m_ScopedState[m_BindingScope] : m_State; }
		StateMap m_State;
		std::unordered_map<uint64_t, StateMap> m_ScopedState;
		uint64_t m_FocusScope = 0, m_PreModalScope = 0;
		std::vector<WuiStyle> m_StyleStack;
		WuiStyleSheet m_Sheet;
		WuiId m_Focus = 0;
		std::vector<WuiFocusable> m_Focusables;
		std::vector<WuiFocusable> m_FocusablesPrev;
		std::vector<WuiRect> m_ClipStack;
		bool m_TextInputActive = false;
		bool m_TextInputReleaseOnTab = false;
		bool m_FocusFromNextLayout = false;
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

	namespace WuiWidgetsDetail
	{
		// A popup belongs to its panel for input and editing, but to the window
		// for painting. Only its own clips apply to hits and accessibility.
		class WuiDeferredPopupScope
		{
		public:
			explicit WuiDeferredPopupScope(WuiContext& ctx)
				: m_Context(&ctx), m_Start(ctx.m_OverlayCommands.size()), m_InsertAt(Pending(ctx).size())
			{
				m_ParentClips.swap(ctx.m_ClipStack);
				// A hint from the trigger or its property row would cover the
				// first choices. Items may still supply their own tooltip.
				ctx.m_Tooltip.clear();
				ctx.PushOverlay();
			}
			WuiDeferredPopupScope(const WuiDeferredPopupScope&) = delete;
			WuiDeferredPopupScope& operator=(const WuiDeferredPopupScope&) = delete;
			~WuiDeferredPopupScope() { Collect(); }

			void Collect()
			{
				if (!m_Context) return;
				auto& commands = m_Context->m_OverlayCommands;
				auto& pending = Pending(*m_Context);
				// Nested popups finish first but must paint above their parent.
				pending.insert(pending.begin() + m_InsertAt, std::make_move_iterator(commands.begin() + m_Start),
					std::make_move_iterator(commands.end()));
				commands.resize(m_Start);
				m_Context->PopOverlay();
				m_ParentClips.swap(m_Context->m_ClipStack);
				m_Context = nullptr;
			}

			static void Flush(WuiContext& ctx)
			{
				if (!ctx.m_State.count(LayerId())) return;
				auto& pending = Pending(ctx);
				if (pending.empty()) return;
				auto& commands = ctx.m_OverlayCommands;
				commands.insert(commands.end(), std::make_move_iterator(pending.begin()),
					std::make_move_iterator(pending.end()));
				pending.clear();
			}

		private:
			struct Layer
			{
				uint64_t Frame = 0;
				std::vector<WuiDrawCommand> Commands;
			};
			static WuiId LayerId() { return HashId("world.wui.deferred-popup"); }
			static std::vector<WuiDrawCommand>& Pending(WuiContext& ctx)
			{
				auto& layer = ctx.PersistImpl(LayerId(), Layer {}, true);
				if (layer.Frame != ctx.Frame())
				{
					layer.Commands.clear();
					layer.Frame = ctx.Frame();
				}
				return layer.Commands;
			}

			WuiContext* m_Context;
			size_t m_Start, m_InsertAt;
			std::vector<WuiRect> m_ParentClips;
		};
	}

	// PanelId and BindingScope must be set by the owning host first. Legacy
	// readers of Input() then see only edges owned by this presented panel.
	class WLD_API WuiPanelInputScope
	{
	public:
		WuiPanelInputScope(WuiContext& ctx, const WuiRect& rect);
		~WuiPanelInputScope();
		WuiPanelInputScope(const WuiPanelInputScope&) = delete;
		WuiPanelInputScope& operator=(const WuiPanelInputScope&) = delete;
	private:
		WuiContext& m_Context;
		WuiInputState m_Previous;
		uint64_t m_Parent;
		WuiContext::EditBinding m_Binding;
		WuiRect m_Bounds;
		int m_Layer;
	};
}
