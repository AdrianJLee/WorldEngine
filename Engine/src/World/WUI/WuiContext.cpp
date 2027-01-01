#include "wldpch.h"
#include "World/WUI/WuiContext.h"
#include "World/WUI/WuiEventRouter.h"
#include "World/WUI/WuiTextLayout.h"
#include "World/Core/KeyCodes.h"
#ifdef WLD_PLATFORM_WINDOWS
#include "World/Platform/Windows/WindowsIme.h"
#endif

#include <atomic>
#include <chrono>
#include <cmath>

namespace World::Wui
{
	namespace
	{
#ifdef WLD_PLATFORM_WINDOWS
		// Resolve while the backend's scale and text layout cache are bound.
		// The rendered text origin already includes horizontal/vertical scrolling.
		RECT ImeCaretBounds(const WuiContext& ctx, const WuiRect& field)
		{
			const auto pick = [&](const std::vector<WuiDrawCommand>& commands) -> const WuiDrawCommand*
			{
				const WuiDrawCommand* selection = nullptr;
				for (auto it = commands.rbegin(); it != commands.rend(); ++it)
				{
					if (it->Kind != WuiDrawKind::Text) continue;
					if (field.H > 0 && (it->Rect.Y + it->FontSize <= field.Y || it->Rect.Y >= field.Y + field.H)) continue;
					if (it->TextCursorByte >= 0 || it->TextCaretByte >= 0) return &*it;
					if (it->TextSelStart >= 0) selection = &*it;
				}
				return selection;
			};
			const auto* text = pick(ctx.OverlayCommands());
			if (!text) text = pick(ctx.MainCommands());
			if (!text && (field.W <= 0 || field.H <= 0)) return {};
			float x = field.X, y = field.Y, h = field.H;
			if (text)
			{
				const auto byte = static_cast<size_t>(text->TextCursorByte >= 0 ? text->TextCursorByte :
					text->TextCaretByte >= 0 ? text->TextCaretByte : text->TextSelStart);
				h = text->FontSize > 0 ? text->FontSize : 15.0f;
				const auto run = TextLayout::Lookup(text->Text, h, text->Family, text->Bold, ctx.Mount());
				x = text->Rect.X + (run ? run->Position(byte) :
					ctx.MeasureTextWidth(std::string_view(text->Text).substr(0, byte), h, text->Family));
				y = text->Rect.Y;
				if (field.W > 0) x = std::clamp(x, field.X, field.X + field.W);
			}
			const float scale = UiScale();
			const auto viewport = ctx.ViewportSize();
			if (!(scale > 0 && viewport.x > 0 && viewport.y > 0) || !std::isfinite(x + y + h)) return {};
			const LONG left = std::lround(std::clamp(x, 0.0f, viewport.x) * scale);
			const LONG top = std::lround(std::clamp(y, 0.0f, viewport.y) * scale);
			const LONG bottom = std::lround(std::clamp(y + h, 0.0f, viewport.y) * scale);
			return { left, top, left + 1, std::max(top + 1, bottom) };
		}
#endif

		struct TextMeasureHookState
		{
			struct Entry
			{
				void* Owner;
				WuiStyledMeasureFn Measure;
				TextLayout::Resolve Layout = nullptr;
				TextLayout::BindMount Bind = nullptr;
				uint64_t Mount = 0;
				uint64_t Revision = 0;
			};
			std::vector<Entry> Entries;
		};

		TextMeasureHookState& MeasureHook()
		{
			static thread_local TextMeasureHookState hook;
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
			if (codepoint == '\r' || codepoint == '\n') return 0.0f;
			if (codepoint == '\t') return fontSize * 2.4f;
			return fontSize * (codepoint < 0x80 ? 0.6f : 1.0f);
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
		ClearTextMeasureHook(owner);
		if (fn) MeasureHook().Entries.push_back({ owner, std::move(fn), nullptr, nullptr, 0, TextLayout::NewRevision() });
	}

	void ClearTextMeasureHook(void* owner)
	{
		auto& entries = MeasureHook().Entries;
		entries.erase(std::remove_if(entries.begin(), entries.end(),
			[&](const auto& entry) { return entry.Owner == owner; }), entries.end());
	}

	uint64_t TextLayout::NewRevision()
	{
		static std::atomic<uint64_t> next { 0 };
		return next.fetch_add(1, std::memory_order_relaxed) + 1;
	}

	uint64_t TextLayout::Revision()
	{
		const auto& entries = MeasureHook().Entries;
		return entries.empty() ? 0 : entries.back().Revision;
	}

	void TextLayout::Begin(void* owner, Resolve resolve, BindMount bind, uint64_t revision)
	{
		ClearTextMeasureHook(owner);
		MeasureHook().Entries.push_back({ owner, {}, resolve, bind, 0, revision });
	}

	TextLayout::Result TextLayout::Lookup(std::string_view text, float size, WuiFontFamily family, bool bold, uint64_t mount)
	{
		const auto& entries = MeasureHook().Entries;
		for (auto it = entries.rbegin(); it != entries.rend(); ++it)
		{
			if (!it->Layout) break; // An explicit measurement override owns this scope.
			if (!mount || !it->Mount || mount == it->Mount)
				return it->Layout(it->Owner, text, size, family, bold);
		}
		return {};
	}

	std::vector<std::string> WrapTextLines(std::string_view utf8, float fontSize, float maxWidth,
		WuiFontFamily family, bool keepEmptyLines, bool bold)
	{
		std::vector<std::string> lines;
		const auto emit = [&](std::string_view paragraph)
		{
			if (maxWidth <= 0.0f || paragraph.empty())
			{
				if (keepEmptyLines || !paragraph.empty()) lines.emplace_back(paragraph);
				return;
			}
			const auto run = TextLayout::Lookup(paragraph, fontSize, family, bold);
			size_t start = 0, index = 0, lastBreak = 0, glyph = 0, breakGlyph = 0;
			float width = 0;
			while (index < paragraph.size())
			{
				size_t next = index;
				uint32_t codepoint;
				float candidate;
				if (run)
				{
					const auto& placement = run->Glyphs[glyph];
					codepoint = placement.Codepoint;
					next = glyph + 1 < run->Glyphs.size() ? run->Glyphs[glyph + 1].Byte : run->Bytes;
					// Sum each line from zero just as the final line run does.
					// Subtracting long prefix widths can move a wrap by a pixel.
					candidate = width + placement.Advance;
				}
				else
				{
					codepoint = TextLayout::Decode(paragraph, next);
					candidate = MeasureTextWithHook(paragraph.substr(start, next - start), fontSize, family, bold);
				}
				if (index != start && candidate > maxWidth)
				{
					if (lastBreak > start)
					{
						size_t end = lastBreak;
						while (end > start && (paragraph[end - 1] == ' ' || paragraph[end - 1] == '\t')) --end;
						lines.emplace_back(paragraph.substr(start, end - start));
						index = lastBreak;
						glyph = breakGlyph;
						while (index < paragraph.size() && (paragraph[index] == ' ' || paragraph[index] == '\t'))
						{
							++index;
							++glyph;
						}
					}
					else lines.emplace_back(paragraph.substr(start, index - start));
					start = index;
					lastBreak = 0;
					width = 0;
					continue;
				}
				width = candidate;
				index = next;
				++glyph;
				if (codepoint == ' ' || codepoint == '\t' || codepoint >= 0x2E80
					|| codepoint == '-' || codepoint == '/' || codepoint == ',' || codepoint == ';')
				{
					lastBreak = index;
					breakGlyph = glyph;
				}
			}
			if (keepEmptyLines || start < paragraph.size()) lines.emplace_back(paragraph.substr(start));
		};
		if (utf8.find_first_of("\r\n") == std::string_view::npos)
			emit(utf8);
		else
		{
			std::string paragraph;
			for (const char ch : utf8)
			{
				if (ch == '\n')
				{
					emit(paragraph);
					paragraph.clear();
				}
				else if (ch != '\r') paragraph.push_back(ch);
			}
			emit(paragraph);
		}
		if (lines.empty()) lines.emplace_back();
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

	static float MeasureForMount(std::string_view utf8, float fontSize, WuiFontFamily family, bool bold, uint64_t mount)
	{
		const auto& entries = MeasureHook().Entries;
		if (!entries.empty() && entries.back().Measure)
			return entries.back().Measure(utf8, fontSize, family, bold);
		if (const auto run = TextLayout::Lookup(utf8, fontSize, family, bold, mount))
			return run->Width;
		float width = 0;
		for (size_t i = 0; i < utf8.size();)
			width += FallbackAdvance(TextLayout::Decode(utf8, i), fontSize);
		return width;
	}

	float MeasureTextWithHook(std::string_view utf8, float fontSize, WuiFontFamily family, bool bold)
	{
		return MeasureForMount(utf8, fontSize, family, bold, 0);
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
		m_Keys.clear();
#ifdef WLD_PLATFORM_WINDOWS
		Platform::ImeDetail::ForgetCaret(0);
#endif
	}

	void WuiTextFocus::TrackKeys(const void* context, const std::vector<uint32_t>& down, bool guarded)
	{
		if (guarded)
		{
			m_Keys[context] = { down, true };
			return;
		}
		const auto it = m_Keys.find(context);
		if (it == m_Keys.end())
			return;
		auto& held = it->second.Held;
		it->second.Guarded = false;
		held.erase(std::remove_if(held.begin(), held.end(), [&](uint32_t key)
		{
			return std::find(down.begin(), down.end(), key) == down.end();
		}), held.end());
		if (held.empty())
			m_Keys.erase(it);
	}

	bool WuiTextFocus::BlocksKey(uint32_t key) const
	{
		if (Active())
			return true;
		for (const auto& entry : m_Keys)
		{
			const auto& held = entry.second.Held;
			// WuiInputCollector normalizes keypad Enter. Hardware polling still
			// asks for its physical code after the field has submitted.
			if (entry.second.Guarded || std::find(held.begin(), held.end(), key) != held.end()
				|| (key == KeyCodes::KPEnter && std::find(held.begin(), held.end(), KeyCodes::Enter) != held.end()))
				return true;
		}
		return false;
	}

	bool WuiTextFocus::BlocksShortcuts() const
	{
		return Active() || !m_Keys.empty();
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
		: m_Tree(std::make_unique<WuiTree>()), m_Router(std::make_unique<WuiEventRouter>())
	{
		m_StyleStack.push_back({});
	}

	WuiContext::~WuiContext()
	{
		NotifyPresented(false);
#ifdef WLD_PLATFORM_WINDOWS
		Platform::ImeDetail::ForgetCaret(Mount());
#endif
		if (m_DeferredPresentation)
			WuiAccessibility::Get().Detach(*this);
		WuiTextFocus::Get().TrackKeys(this, {}, false);
		WuiTextFocus::Get().BeginContextFrame(this);
	}

	uint64_t WuiContext::Mount() const { return m_Tree->Mount; }
	uint64_t WuiContext::PresentedFrame() const { return m_Tree->Presented.Frame; }

	WuiPanelInputScope::WuiPanelInputScope(WuiContext& ctx, const WuiRect& rect)
		: m_Context(ctx), m_Previous(std::move(ctx.m_Input)), m_Parent(ctx.m_ActivePanel),
		  m_Binding(ctx.SetEditBinding({})), m_Bounds(ctx.m_PanelBounds), m_Layer(ctx.m_PanelLayer)
	{
		ctx.m_PanelBounds = ctx.ClippedRect(rect);
		ctx.m_PanelLayer = ctx.m_OverlayDepth;
		ctx.m_Tree->ActivePanel = ctx.m_ActivePanel = ctx.BindingScope();
		ctx.m_Tree->Candidate.Panels.push_back({ ctx.m_ActivePanel, ctx.PanelId(), ctx.m_PanelBounds, ctx.m_PanelLayer });
		ctx.m_Input = ctx.m_Router->PanelInput(ctx, m_Previous, ctx.m_ActivePanel);
	}

	WuiPanelInputScope::~WuiPanelInputScope()
	{
		m_Context.m_Input = std::move(m_Previous);
		m_Context.SetEditBinding(m_Binding);
		m_Context.m_Tree->ActivePanel = m_Context.m_ActivePanel = m_Parent;
		m_Context.m_PanelBounds = m_Bounds;
		m_Context.m_PanelLayer = m_Layer;
	}

	void WuiContext::SetDeferredPresentation(bool deferred)
	{
		if (m_DeferredPresentation && !deferred)
			WuiAccessibility::Get().Detach(*this);
		m_DeferredPresentation = deferred;
	}

	void WuiContext::SetFocus(WuiId id)
	{
		if (m_ActivePanel)
		{
			if (!id && (m_FocusPanel != m_ActivePanel || m_FocusScope != m_BindingScope || m_FocusBinding != m_EditBinding))
				return;
			if (id && ((m_Modal && m_ModalPanel != m_ActivePanel) ||
				(m_KeyboardPanel && m_KeyboardPanel != m_ActivePanel)))
				return;
		}
		if (m_TextInputActive && (id != m_Focus || m_FocusScope != m_BindingScope || m_FocusBinding != m_EditBinding))
			SetTextInputActive(false);
		m_FocusFromNextLayout = false;
		m_Focus = id;
		m_FocusScope = id ? m_BindingScope : 0;
		m_FocusBinding = id ? m_EditBinding : EditBinding {};
		m_FocusPanel = id ? m_ActivePanel : 0;
		if (id) m_KeyboardPanel = m_ActivePanel;
	}

	size_t WuiContext::PendingScopeDrafts(uint64_t scope) const
	{
		if (!scope) return 0;
		return static_cast<size_t>(std::count_if(m_Tree->Numbers.begin(), m_Tree->Numbers.end(),
			[scope](const auto& entry) { return entry.first.Scope == scope && entry.second.Dirty &&
				entry.first.Edit[0] != TransientEditDocument; }));
	}

	size_t WuiContext::PendingNumericDrafts(uint64_t document, uint64_t object, WuiId field) const
	{
		const auto& entries = m_Tree->Numbers;
		return static_cast<size_t>(std::count_if(entries.begin(), entries.end(), [&](const auto& pair)
			{
				return pair.second.Dirty && (document || pair.first.Edit[0] != TransientEditDocument)
					&& pair.first.Matches(document, object, field);
			}));
	}

	size_t WuiContext::DiscardNumericDrafts(uint64_t document, uint64_t object, WuiId field)
	{
		auto& entries = m_Tree->Numbers;
		size_t removed = 0;
		for (auto it = entries.begin(); it != entries.end();)
		{
			const auto& key = it->first;
			if (!it->second.Dirty || !key.Matches(document, object, field))
			{
				++it;
				continue;
			}
			if (m_Focus == key.Field && m_FocusScope == key.Scope && m_FocusBinding == key.Edit)
			{
				m_Focus = 0;
				m_FocusPanel = m_FocusScope = 0;
				m_TextInputActive = m_TextInputReleaseOnTab = false;
				WuiTextFocus::Get().BeginContextFrame(this);
				WuiTextFocus::Get().TrackKeys(this, m_Input.KeyDown, m_Modal || !m_OpenPopups.empty());
			}
			if (m_PreModalFocus == key.Field && m_PreModalScope == key.Scope && m_PreModalBinding == key.Edit)
				m_PreModalFocus = 0;
			it = entries.erase(it);
			++removed;
		}
		return removed;
	}

	void WuiContext::ForgetBindingScope(uint64_t scope)
	{
		if (!scope) return;
		m_ScopedState.erase(scope);
		auto& numbers = m_Tree->Numbers;
		for (auto it = numbers.begin(); it != numbers.end();)
			if (it->first.Scope == scope) it = numbers.erase(it);
			else ++it;
		if (m_FocusScope == scope || m_FocusPanel == scope)
		{
			m_Focus = 0;
			m_FocusScope = m_FocusPanel = 0;
			m_FocusFromNextLayout = false;
			SetTextInputActive(false);
		}
		if (m_KeyboardPanel == scope) m_KeyboardPanel = 0;
		if (m_PreModalScope == scope || m_PreModalPanel == scope)
		{
			m_PreModalFocus = 0;
			m_PreModalScope = m_PreModalPanel = 0;
		}
		if (m_ModalPanel == scope) ClearModal();
		const auto open = m_OpenPopups;
		for (WuiId id : open)
			if (m_PopupOwners[id] == scope) ClosePopup(id);
		// A closed panel's window may not paint another frame. Drop its
		// blanket guard now, retaining keys that are still physically down.
		if (!m_TextInputActive && !m_Modal && m_OpenPopups.empty())
			WuiTextFocus::Get().TrackKeys(this, m_Input.KeyDown, false);
		m_Router->Retire(scope);
		RetirePresentedScope(scope);
		// The old layout may already have drawn the panel, but not presented
		// it yet. Its receipt must not publish that mount's controls again.
		if (m_Tree->Building || m_Tree->Ready)
			OnFramePresented([this, scope](bool success) { if (success) RetirePresentedScope(scope); });
	}

	void WuiContext::RetirePresentedScope(uint64_t scope)
	{
		auto& frame = m_Tree->Presented;
		for (auto& node : frame.Nodes)
			if (node.Owner == scope || node.Scope == scope)
				node.Enabled = false;
		auto& entries = frame.Focusables;
		entries.erase(std::remove_if(entries.begin(), entries.end(), [&](const WuiFocusable& entry) {
			const auto owner = frame.FocusOwners.find(entry.Scope);
			return entry.Scope == scope || (owner != frame.FocusOwners.end() && owner->second == scope);
		}), entries.end());
		// The old mount may remain idle after a tear-off. Its retired controls
		// must not shadow the new window's published IDs during that interval.
		auto& access = WuiAccessibility::Get();
		if (m_DeferredPresentation && access.Enabled())
		{
			auto& nodes = access.m_Nodes;
			const auto end = std::remove_if(nodes.begin(), nodes.end(), [&](const auto& entry) {
				if (entry.Mount != Mount()) return false;
				const auto range = frame.AccessIndex.equal_range(entry.Id);
				for (auto it = range.first; it != range.second; ++it)
				{
					const auto& binding = frame.AccessBindings[it->second];
					if (frame.Access[it->second].Generation == entry.Generation && (binding.Owner == scope || binding.Scope == scope))
						return true;
				}
				return false;
			});
			if (end != nodes.end())
			{
				nodes.erase(end, nodes.end());
				access.RebuildLookup();
			}
		}
	}

	bool WuiContext::HasBindingScopeState(uint64_t scope) const
	{
		if (!scope) return false;
		if (m_ScopedState.count(scope) || (m_Focus && (m_FocusScope == scope || m_FocusPanel == scope))
			|| (m_Modal && m_PreModalFocus && (m_PreModalScope == scope || m_PreModalPanel == scope)))
			return true;
		const auto& numbers = m_Tree->Numbers;
		const auto it = numbers.lower_bound({ scope, {}, 0, 0 });
		return it != numbers.end() && it->first.Scope == scope;
	}

	bool WuiContext::CanMoveBindingScopeTo(uint64_t scope, const WuiContext& target) const
	{
		if (!scope || this == &target || target.HasBindingScopeState(scope))
			return false;
		// A modal owns its return focus until it is closed. Neither its
		// current field nor that suspended field can be safely detached.
		if (m_Modal && (m_ModalPanel == scope || m_PreModalPanel == scope || m_PreModalScope == scope))
			return false;
		if (m_Focus && (m_FocusScope == scope || m_FocusPanel == scope))
		{
			if (target.m_TextInputActive || target.m_Modal || !target.m_OpenPopups.empty())
				return false;
#ifdef WLD_PLATFORM_WINDOWS
			// IMM owns preedit text on the original HWND. Transferring the
			// buffer or publishing a new caret would cancel that composition.
			if (m_TextInputActive && Platform::WindowsIme::GetCurrentState().Active)
				return false;
#endif
		}
		return true;
	}

	bool WuiContext::MoveBindingScopeTo(uint64_t scope, WuiContext& target)
	{
		if (!CanMoveBindingScopeTo(scope, target) || !HasBindingScopeState(scope))
			return false;
		auto& numbers = m_Tree->Numbers;
		auto& destination = target.m_Tree->Numbers;
		auto state = m_ScopedState.extract(scope);
		const bool focused = m_Focus && (m_FocusScope == scope || m_FocusPanel == scope);
		if (!state.empty()) target.m_ScopedState.insert(std::move(state));
		for (auto it = numbers.lower_bound({ scope, {}, 0, 0 }); it != numbers.end() && it->first.Scope == scope;)
		{
			auto node = numbers.extract(it++);
			node.mapped().Frame = target.m_Frame;
			destination.insert(std::move(node));
		}
		const bool movingText = focused && m_TextInputActive;
		if (focused)
		{
			target.SetTextInputActive(false);
			target.m_Focus = m_Focus;
			target.m_FocusScope = m_FocusScope;
			target.m_FocusBinding = m_FocusBinding;
			target.m_KeyboardPanel = target.m_FocusPanel = m_FocusPanel;
			target.m_FocusFromNextLayout = target.m_Tree->Building || target.m_Tree->Ready;
			if (movingText)
			{
				auto& focus = WuiTextFocus::Get();
				const auto source = std::find_if(focus.m_Entries.begin(), focus.m_Entries.end(),
					[&](const auto& item) { return item.Context == this; });
				target.m_TextInputActive = true;
				target.m_TextInputReleaseOnTab = m_TextInputReleaseOnTab;
				focus.Set(&target, m_Focus, target.m_WindowKey,
					source == focus.m_Entries.end() ? m_PanelId : source->Info.Panel, m_TextInputReleaseOnTab);
				focus.TrackKeys(&target, target.m_Input.KeyDown, true);
			}
		}
		ForgetBindingScope(scope);
		// The destination now owns the next keyboard snapshot, including
		// releases. An idle source must not keep a second latch for the edit.
		if (movingText && !m_Modal && m_OpenPopups.empty())
			WuiTextFocus::Get().TrackKeys(this, {}, false);
		target.m_Router->Retire(scope);
		return true;
	}

	void WuiContext::SetWindowKey(std::string windowKey)
	{
		if (windowKey == m_WindowKey)
			return;
		if (!m_WindowKey.empty())
		{
			NotifyPresented(false);
#ifdef WLD_PLATFORM_WINDOWS
			Platform::ImeDetail::ForgetCaret(Mount());
#endif
			m_EditBinding = m_FocusBinding = m_PreModalBinding = {};
			if (m_DeferredPresentation)
				WuiAccessibility::Get().Detach(*this);
			m_Tree = std::make_unique<WuiTree>();
			m_Router = std::make_unique<WuiEventRouter>();
			WuiTextFocus::Get().TrackKeys(this, {}, false);
			SetTextInputActive(false);
			m_Focus = m_Modal = m_PreModalFocus = 0;
			m_FocusFromNextLayout = false;
			m_FocusScope = m_PreModalScope = 0;
			m_ActivePanel = m_KeyboardPanel = m_FocusPanel = m_ModalPanel = m_PreModalPanel = 0;
			m_State.clear();
			m_ScopedState.clear();
			m_PanelId.clear();
			m_BindingScope = 0;
			CloseAllPopups();
			EndDrag();
			m_OverlayRects.clear();
			m_OverlayRectsLast.clear();
			m_Focusables.clear();
			for (int i = 0; i < 3; ++i)
			{
				m_ClickOwners[i] = {};
				m_PressValid[i] = false;
			}
		}
		m_WindowKey = std::move(windowKey);
	}

	void WuiContext::SetPanelId(std::string panelId)
	{
		m_PanelId = std::move(panelId);
		if (m_DeferredPresentation)
			WuiAccessibility::Get().SetPanel(m_PanelId);
	}

	void WuiContext::OnFramePresented(std::function<void(bool)> callback)
	{
		if (callback) m_PresentCallbacks.push_back(std::move(callback));
	}

	void WuiContext::NotifyPresented(bool success) noexcept
	{
		// Detach first so callbacks can register a ticket for the next frame.
		std::vector<std::function<void(bool)>> pending;
		pending.swap(m_PresentCallbacks);
		for (auto& callback : pending)
		{
			try { callback(success); }
			catch (...)
			{
				// A failed observer must not suppress the other owners' receipts.
				try { RecordOp("present", "observer-failed", m_WindowKey, std::to_string(m_Frame)); }
				catch (...) {}
			}
		}
	}

	void WuiContext::PresentFrame(bool success)
	{
		if (!m_Tree->Ready)
		{
			if (!success) NotifyPresented(false);
			return;
		}
		if (success)
		{
			m_Tree->Present();
			// A hidden tab may retain edit state, but cannot own keyboard,
			// dismissal or a pointer capture until it is visible again.
			auto& frame = m_Tree->Presented;
			const auto visible = [&](uint64_t owner) {
				return !owner || std::any_of(frame.Panels.begin(), frame.Panels.end(),
					[&](const auto& panel) { return panel.Scope == owner; });
			};
			for (const auto& previous : m_Tree->Candidate.Panels)
				if (!visible(previous.Scope)) m_Router->Retire(previous.Scope);
			// A transfer may commit after drawing and before the old frame's
			// receipt. Only a frame drawn with the new layout can judge its focus.
			if (!m_FocusFromNextLayout && !visible(m_KeyboardPanel)) m_KeyboardPanel = 0;
			if (m_Focus && !m_FocusFromNextLayout)
			{
				const auto focused = [&](const WuiFocusable& entry)
					{ return entry.Id == m_Focus && entry.Scope == m_FocusScope && entry.Edit == m_FocusBinding; };
				const auto& old = m_Tree->Candidate.Focusables;
				if (!visible(m_FocusPanel) || (std::any_of(old.begin(), old.end(), focused)
					&& std::none_of(frame.Focusables.begin(), frame.Focusables.end(), focused)))
					SetFocus(0);
			}
			if (!visible(m_ModalPanel))
			{
				ClearModal();
				frame.Modal = 0;
				frame.ModalPanel = 0;
			}
			const auto popups = m_OpenPopups;
			for (const auto id : popups)
				if (!visible(m_PopupOwners[id])) ClosePopup(id);
			if (!visible(frame.PopupPanel))
			{
				frame.Popup = m_OpenPopups.empty() ? 0 : m_OpenPopups.back();
				frame.PopupPanel = frame.Popup ? m_PopupOwners[frame.Popup] : 0;
			}
			if (m_DeferredPresentation)
				WuiAccessibility::Get().Publish(*this);
#ifdef WLD_PLATFORM_WINDOWS
			if (!m_TextInputActive || !m_Focus)
				Platform::ImeDetail::ForgetCaret(Mount());
#endif
		}
		else
		{
			m_Tree->Ready = false;
			RecordOp("input", "skip-present", m_WindowKey, std::to_string(m_Frame));
		}
		NotifyPresented(success);
	}

	void WuiContext::CopyPointerEvents(uint64_t generation, WuiInputState& out) const
	{
		const auto size = ViewportSize();
		if (std::any_of(m_HoverBlockers.begin(), m_HoverBlockers.end(), [&](const auto& r) {
			return r.X == 0 && r.Y == 0 && r.W == size.x && r.H == size.y;
		})) generation = 0;
		const auto& nodes = m_Tree->Candidate.Nodes;
		const auto found = std::find_if(nodes.begin(), nodes.end(), [&](const auto& node) {
			return node.Generation == generation && node.Owner == m_ActivePanel && node.Scope == m_BindingScope && node.Edit == m_EditBinding
				&& node.Routed && node.Enabled && !node.Ambiguous;
		});
		m_Router->CopyPointerEvents(found == nodes.end() ? 0 : generation, m_ActivePanel, out);
	}

	void WuiContext::QueueCommand(std::function<void()> command)
	{
		m_Router->Enqueue(std::move(command));
	}

	void WuiContext::BeginFrame(const WuiInputState& input)
	{
		if (m_Tree->Ready)
			PresentFrame(false);
		else if (m_Tree->Building)
		{
			if (m_DeferredPresentation) WuiAccessibility::Get().EndCandidate(*this);
			NotifyPresented(false);
		}
		m_FocusFromNextLayout = false;
		m_Input = input;
		m_ViewportSize = input.ViewportSize;
		if ((m_Input.SourceMount && m_Input.SourceMount != Mount())
			|| std::any_of(m_Input.Events.begin(), m_Input.Events.end(),
				[&](const auto& event) { return event.Mount && event.Mount != Mount(); }))
		{
			m_Input = {};
			m_Input.ViewportSize = input.ViewportSize;
			m_Input.FPS = input.FPS;
			m_Router->Cancel();
			RecordOp("input", "cancel", m_WindowKey, "wrong-mount");
		}
		m_Input.SourceMount = Mount();
		auto& hooks = MeasureHook().Entries;
		if (!hooks.empty() && hooks.back().Bind && !hooks.back().Mount)
		{
			auto& hook = hooks.back();
			hook.Mount = Mount();
			hook.Revision = hook.Bind(hook.Owner, hook.Mount);
		}
		for (auto& event : m_Input.Events)
			event.Mount = Mount();
		const bool textFocusActive = m_TextInputActive;
		const bool textReleaseOnTab = m_TextInputReleaseOnTab;
		WuiTextFocus::Get().TrackKeys(this, m_Input.KeyDown, textFocusActive || m_Modal || !m_OpenPopups.empty());
		m_TextInputActive = false;
		m_TextInputReleaseOnTab = false;
		WuiTextFocus::Get().BeginContextFrame(this);
		m_Cursor = WuiCursor::Arrow;
		m_Commands.clear();
		m_OverlayCommands.clear();
		m_OverlayDepth = 0;
		m_ClipStack.clear();
		m_KeyActivated = false;
		m_PointerConsumedClick[0] = m_PointerConsumedClick[1] = m_PointerConsumedClick[2] = false;
		m_UnderlayBlockers.clear();
		if (m_DeferredPresentation)
			m_OverlayRects = m_Tree->Presented.Overlays;
		for (const WuiOverlayRect& rect : m_OverlayRects)
			m_UnderlayBlockers.push_back(rect);
		for (const WuiOverlayRect& rect : m_OverlayRectsLast)
		{
			if (m_DeferredPresentation)
				break;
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
		for (const auto& event : m_Input.Events)
			if (event.Kind == WuiEventKind::PointerDown && event.Code < 3)
			{
				m_PressPos[event.Code] = event.Position;
				m_PressValid[event.Code] = true;
				m_PressOpenedPopup[event.Code] = false;
			}
		if (m_DeferredPresentation)
			m_FocusablesPrev = m_Tree->Presented.Focusables;
		else
			m_FocusablesPrev = std::move(m_Focusables);
		m_Focusables.clear();
		NavigateFocus(m_Input, textFocusActive, textReleaseOnTab);
		++m_Frame;
		m_Tree->Begin(m_Frame);
		if (m_DeferredPresentation)
			WuiAccessibility::Get().BeginCandidate(*this);
		m_Router->Dispatch(*this, *m_Tree);
	}

	void WuiContext::RegisterFocusable(WuiId id, const WuiRect& rect)
	{
		if (id == 0 || (m_Modal && !m_OverlayDepth))
			return;
		m_Tree->Candidate.FocusOwners[m_BindingScope] = m_ActivePanel;
		for (WuiFocusable& entry : m_Focusables)
			if (entry.Id == id && entry.Scope == m_BindingScope && entry.Edit == m_EditBinding)
			{
				entry.Rect = rect;
				return;
			}
		m_Focusables.push_back(WuiFocusable { id, rect, m_BindingScope, m_EditBinding });
	}

	void WuiContext::PushClipRect(const WuiRect& rect)
	{
		m_ClipStack.push_back(m_ClipStack.empty() ? rect : IntersectRect(m_ClipStack.back(), rect));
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

	std::vector<WuiAccessNode>& WuiContext::PopupAccess()
	{
		return m_DeferredPresentation ? m_Tree->Candidate.Access : WuiAccessibility::Get().m_Nodes;
	}

	void WuiContext::SwapPopupClientSize(glm::vec2& size)
	{
		if (!m_DeferredPresentation)
			std::swap(size, WuiAccessibility::Get().m_ClientSize);
	}

	WuiRect WuiContext::ClippedRect(WuiRect rect) const
	{
		// Initial rows may lie entirely below the window before popup placement.
		// Preserve local clips, then intersect with the viewport after placement.
		if (!m_Tree->MeasuringPopup)
			rect = IntersectRect(rect, { 0, 0, m_ViewportSize.x, m_ViewportSize.y });
		if (m_ActivePanel && m_OverlayDepth <= m_PanelLayer)
			rect = IntersectRect(rect, m_PanelBounds);
		if (!m_ClipStack.empty())
			rect = IntersectRect(rect, m_ClipStack.back());
		return rect;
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
		const auto& frame = m_Tree->Presented;
		const bool menu = frame.ContextMenu && frame.ContextMenu == frame.Popup;
		const bool arrow = menu && !forward && !backward && !textFocusActive &&
			(WasKeyTriggered(KeyCodes::Down) || WasKeyTriggered(KeyCodes::Up));
		if (arrow)
		{
			backward = WasKeyTriggered(KeyCodes::Up);
			forward = !backward;
		}
		if (frame.Popup && (forward || backward))
		{
			// The popup owns navigation, including in a floating window and
			// inside a modal. Do not Tab through controls behind the surface.
			m_FocusablesPrev.erase(std::remove_if(m_FocusablesPrev.begin(), m_FocusablesPrev.end(),
				[&](const WuiFocusable& entry) {
					const auto range = frame.Index.equal_range(entry.Id);
					for (auto it = range.first; it != range.second; ++it)
					{
						const auto& node = frame.Nodes[it->second];
						if (node.Scope == entry.Scope && node.Edit == entry.Edit && node.Owner == frame.PopupPanel &&
							node.Layer >= frame.PopupLayer && node.Modal == frame.Modal && node.Enabled && !node.Ambiguous &&
							(!arrow || node.Kind == "menu-item"))
							return false;
					}
					return true;
				}), m_FocusablesPrev.end());
		}
		const auto current = std::find_if(m_FocusablesPrev.begin(), m_FocusablesPrev.end(),
			[&](const WuiFocusable& entry) { return entry.Id == m_Focus && entry.Scope == m_FocusScope && entry.Edit == m_FocusBinding; });
		if (!forward && !backward)
		{
			if (escapePressed && current != m_FocusablesPrev.end())
				SetFocus(0);
			return;
		}
		if (m_FocusablesPrev.empty())
			return;
		const size_t count = m_FocusablesPrev.size();
		const size_t at = static_cast<size_t>(current - m_FocusablesPrev.begin());
		const size_t next = backward ? (at + count - 1) % count : (at == count ? 0 : (at + 1) % count);
		m_Focus = m_FocusablesPrev[next].Id;
		m_FocusScope = m_FocusablesPrev[next].Scope;
		m_FocusBinding = m_FocusablesPrev[next].Edit;
		const auto& owners = m_Tree->Presented.FocusOwners;
		const auto owner = owners.find(m_FocusScope);
		m_KeyboardPanel = m_FocusPanel = owner == owners.end() ? 0 : owner->second;
	}

	void WuiContext::SetTextInputActive(bool active, bool releaseOnTab)
	{
		if (m_ActivePanel && ((m_FocusPanel && m_FocusPanel != m_ActivePanel)
			|| (m_KeyboardPanel && m_KeyboardPanel != m_ActivePanel)))
			return;
		// A control may acquire and finish editing within a single frame.
		// Neither frame boundary would otherwise see that it owned these keys.
		if (m_TextInputActive && !active && m_Tree->Building && !m_Input.KeyDown.empty())
			WuiTextFocus::Get().TrackKeys(this, m_Input.KeyDown, true);
		if (m_TextInputActive && !active && !m_Tree->Building && !m_Modal && m_OpenPopups.empty())
			WuiTextFocus::Get().TrackKeys(this, m_Input.KeyDown, false);
#ifdef WLD_PLATFORM_WINDOWS
		if (m_TextInputActive && !active)
			Platform::ImeDetail::ForgetCaret(Mount());
#endif
		m_TextInputActive = active;
		m_TextInputReleaseOnTab = active && releaseOnTab;
		if (active && m_Focus != 0)
			WuiTextFocus::Get().Set(this, m_Focus, m_WindowKey, m_PanelId, m_TextInputReleaseOnTab);
		else if (!active)
			WuiTextFocus::Get().BeginContextFrame(this);
	}

	float WuiContext::MeasureTextWidth(std::string_view utf8, float fontSize, WuiFontFamily family) const
	{
		return MeasureForMount(utf8, fontSize, family, false, Mount());
	}

	bool WuiContext::HitTest(const WuiRect& rect, glm::vec2 point) const
	{
		if (m_ActivePanel && m_OverlayDepth <= m_PanelLayer && !m_PanelBounds.Contains(point))
			return false;
		if (m_Modal && m_OverlayDepth == 0)
			return false;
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

	bool WuiContext::IsRoutedPointer(int button) const
	{
		// Panel snapshots already exclude routed edges. A separate routed
		// gesture elsewhere in the same batch must not suppress a raw one.
		return !m_ActivePanel && m_Router->Owns(button);
	}

	void WuiContext::ConsumePointerClick(int button)
	{
		if (button < 0 || button >= 3)
			return;
		m_PointerConsumedClick[button] = true;
		m_Router->CancelPointer(button);
	}

	WuiTargetInput WuiContext::RouteTarget(WuiId id, const WuiRect& rect, const char* kind,
		WuiTargetIntent intent, bool enabled, uint64_t binding, int button)
	{
		if (!id || !kind || !*kind || button < 0 || button >= 3)
			return {};
		const WuiId modal = m_OverlayDepth ? m_Modal : 0;
		const auto& node = m_Tree->Bind({ id, m_PanelId, kind, m_BindingScope, binding, 0,
			ClippedRect(rect), modal, m_OverlayDepth, enabled, true, false, button, intent, 0, m_EditBinding });
		if (node.Ambiguous)
		{
			RecordOp("input", "cancel", std::to_string(id), "duplicate-target");
			return {};
		}
		if (!enabled || m_Modal != modal || (m_Modal && m_ModalPanel != m_ActivePanel))
			return {};
		const auto pointer = m_HoverBlockers.empty() ? m_Input.MousePos :
			m_Router->EdgePosition(node.Generation, button, m_Input.MousePos);
		const bool blocked = std::any_of(m_HoverBlockers.begin(), m_HoverBlockers.end(),
			[&](const WuiRect& blocker) { return blocker.Contains(pointer); });
		WuiTargetInput result;
		result.Generation = node.Generation;
		if (!IsPointerClickConsumed(button) && !blocked)
		{
			result = m_Router->Gesture(node, button);
			// Synchronous hosts may supply a click pulse with no held state.
			// A deferred window never targets geometry until it was presented.
			if (!m_DeferredPresentation && !m_Router->Owns(button) && m_Input.MouseClicked[button]
				&& HitTest(rect, m_PressPos[button]) && (!PresentedFrame() ||
					!m_Tree->Presented.Find(id, node.Panel, node.Kind, node.Scope, node.Edit)))
			{
				m_Router->CaptureInitial(node, button);
				result.Pressed = true;
				result.DoubleClicked = m_Input.MouseDoubleClicked[button];
				result.PressPosition = m_PressPos[button];
				result.Held = m_Input.MouseDown[button];
				result.Released = m_Input.MouseReleased[button];
				result.ReleasePosition = m_Input.MousePos;
				result.Activated = result.Released && HitTest(rect, m_Input.MousePos);
			}
			// Synchronous widget hosts can paint between BeginFrame calls
			// without publishing a target tree. Preserve their menu gestures
			// (including dragging from the header or padding into a row).
			// Presented windows always use the ordered pointer events above.
			if (!m_DeferredPresentation && !PresentedFrame() && m_Input.Events.empty()
				&& node.Kind == "menu-item" && intent == WuiTargetIntent::Activate)
			{
				RecordMenuPress(id, rect, button);
				result.Activated |= IsMenuRelease(id, rect, button);
			}
			// Workspace chrome resolves click versus drag before taking focus.
			if (result.Pressed && button == 0 && intent == WuiTargetIntent::Activate &&
				node.Kind != "attach-tag" && node.Kind != "attach-close" && node.Kind != "tab-close")
				SetFocus(id);
		}
		const auto& presented = m_Tree->Presented;
		const bool keyOwner = !presented.Popup || (m_ActivePanel == presented.PopupPanel &&
			(m_OverlayDepth >= presented.PopupLayer || id == presented.Popup));
		const bool keyboardAction = intent == WuiTargetIntent::Activate || (intent == WuiTargetIntent::Drag && node.Kind == "tab");
		const bool key = keyOwner && keyboardAction && button == 0 && !m_KeyActivated &&
			Focus() == id && !m_TextInputActive && (WasKeyPressed(KeyCodes::Enter) || WasKeyPressed(KeyCodes::Space));
		m_KeyActivated |= key;
		result.Activated |= key;
		if (result.Activated)
			RecordOp("input", key ? "key-activate" : "release", std::to_string(id), node.Panel);
		return result;
	}

	bool WuiContext::ActivateButton(WuiId id, const WuiRect& rect, bool enabled, uint64_t binding)
	{
		return RouteTarget(id, rect, "button", WuiTargetIntent::Activate, enabled, binding).Activated;
	}

	void WuiContext::SetModal(WuiId id)
	{
		if (id == m_Modal)
			return;
		if (!m_Modal)
		{
			m_PreModalFocus = m_Focus;
			m_PreModalScope = m_FocusScope;
			m_PreModalBinding = m_FocusBinding;
			m_PreModalPanel = m_FocusPanel ? m_FocusPanel : m_KeyboardPanel;
		}
		SetTextInputActive(false);
		// A popup and its capture belong to the outgoing input layer.
		CloseAllPopups();
		m_Modal = id;
		m_ModalPanel = id ? m_ActivePanel : 0;
		m_KeyboardPanel = id ? m_ModalPanel : m_PreModalPanel;
		m_FocusPanel = id || !m_PreModalFocus ? 0 : m_PreModalPanel;
		m_Focus = id ? 0 : m_PreModalFocus;
		m_FocusScope = id ? 0 : m_PreModalScope;
		m_FocusBinding = id ? EditBinding {} : m_PreModalBinding;
		m_Router->Cancel();
		EndDrag();
		m_Focusables.clear();
		for (int button = 0; button < 3; ++button)
		{
			ConsumePointerClick(button);
			m_ClickOwners[button] = {};
			m_PressValid[button] = false;
		}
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
		if (button < 0 || button >= 3)
			return false;
		if (m_DeferredPresentation)
		{
			const auto& node = m_Tree->Bind({ id, m_PanelId, "menu-item", m_BindingScope, 0, 0,
				ClippedRect(rect), m_OverlayDepth ? m_Modal : 0, m_OverlayDepth, true, true, false, button, WuiTargetIntent::Activate, 0, m_EditBinding });
			if (IsPointerClickConsumed(button) || node.Modal != m_Modal || node.Ambiguous)
				return false;
			return m_Router->Take(node, button);
		}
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
			return (id && owner.Id) ? sameId : sameRect;
		}
		if (!PresentedFrame() && PressInPanelWith(rect, button))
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
		// Hosts without a tooltip pass must still paint their popup targets.
		WuiWidgetsDetail::WuiDeferredPopupScope::Flush(*this);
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
		m_Tree->Candidate.Overlays = m_OverlayRects;
		m_Tree->Candidate.Focusables = m_Focusables;
		auto& candidate = m_Tree->Candidate;
		candidate.ModalPanel = m_ModalPanel;
		candidate.Popup = m_OpenPopups.empty() ? 0 : m_OpenPopups.back();
		if (candidate.Popup)
		{
			candidate.PopupPanel = m_PopupOwners[m_OpenPopups.back()];
			if (m_Modal) candidate.PopupLayer = std::max(2, candidate.PopupLayer);
		}
		m_Tree->Finish(m_Modal);
		if (m_DeferredPresentation)
			WuiAccessibility::Get().EndCandidate(*this);
		m_Router->Commit(*this);
		WuiTextFocus::Get().TrackKeys(this, m_Input.KeyDown, m_TextInputActive || m_Modal || !m_OpenPopups.empty());
#ifdef WLD_PLATFORM_WINDOWS
		if (m_TextInputActive && m_Focus && !m_FocusFromNextLayout)
		{
			const auto field = std::find_if(m_Focusables.begin(), m_Focusables.end(), [&](const WuiFocusable& item)
				{ return item.Id == m_Focus && item.Scope == m_FocusScope && item.Edit == m_FocusBinding; });
			const Platform::ImeDetail::Caret caret { Mount(), m_FocusScope, m_FocusBinding, m_Focus,
				ImeCaretBounds(*this, field != m_Focusables.end() ? field->Rect : WuiRect {}) };
			OnFramePresented([this, caret](bool success)
			{
				if (success && m_TextInputActive && m_Focus == caret.Field && m_FocusScope == caret.Scope &&
					m_FocusBinding == caret.Binding && Mount() == caret.Mount)
					Platform::ImeDetail::PublishCaret(m_WindowKey, caret);
			});
		}
#endif
		if (!m_DeferredPresentation)
			PresentFrame(true);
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
		if (auto it = m_PopupOwners.find(id); it != m_PopupOwners.end() && m_ActivePanel &&
			it->second && it->second != m_ActivePanel) it->second = m_ActivePanel;
		const bool wasOpen = std::find(m_OpenPopups.begin(), m_OpenPopups.end(), id) != m_OpenPopups.end();
		if (!wasOpen)
		{
			m_OpenPopups.push_back(id);
			m_PopupOwners[id] = m_ActivePanel;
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
		if (const auto it = m_PopupOwners.find(id); m_ActivePanel && it != m_PopupOwners.end()
			&& it->second && it->second != m_ActivePanel) return;
		auto it = std::find(m_OpenPopups.begin(), m_OpenPopups.end(), id);
		if (it != m_OpenPopups.end())
		{
			m_OpenPopups.erase(it);
			RecordOp("popup", "close", std::to_string(id), "");
		}
		m_PopupOpenFrame.erase(id);
		m_PopupOwners.erase(id);
	}

	bool WuiContext::IsPopupOpen(WuiId id) const
	{
		if (const auto it = m_PopupOwners.find(id); m_ActivePanel && it != m_PopupOwners.end()
			&& it->second && it->second != m_ActivePanel) return false;
		return std::find(m_OpenPopups.begin(), m_OpenPopups.end(), id) != m_OpenPopups.end();
	}

	bool WuiContext::ClosePopupsOnOutsideClick(const std::vector<WuiId>& popups, const WuiRect& ignoreRect)
	{
		if (!m_Input.MouseClicked[0] && !m_Input.MouseClicked[1])
			return false;
		for (int button = 0; button < 2; ++button)
			if (m_Input.MouseClicked[button] && HitTestRaw(ignoreRect,
				m_PressValid[button] ? m_PressPos[button] : m_Input.MousePos))
				return false;
		for (WuiId popup : popups)
		{
			auto frameIt = m_PopupOpenFrame.find(popup);
			if (frameIt != m_PopupOpenFrame.end() && frameIt->second == m_Frame)
				continue;
			if (IsPopupOpen(popup))
				for (int button = 0; button < 2; ++button)
					if (m_Input.MouseClicked[button])
						ConsumePointerClick(button);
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
			m_DragPressPos = m_PressValid[0] ? m_PressPos[0] : m_Input.MousePos;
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
