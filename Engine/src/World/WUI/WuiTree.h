#pragma once

#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiContext.h"

#include <any>
#include <map>
#include <tuple>

namespace World::Wui
{
	// Narrow adapter for caret selection helpers that still read a mouse snapshot.
	// Only the target selected by the presented tree sees its button edges.
	class WuiTargetPointerScope
	{
	public:
		WuiTargetPointerScope(WuiContext& ctx, const WuiTargetInput& gesture)
			: m_Input(ctx.Input()), m_Position(m_Input.MousePos), m_Click(m_Input.MouseClicked[0]),
			  m_Down(m_Input.MouseDown[0]), m_Release(m_Input.MouseReleased[0]), m_Double(m_Input.MouseDoubleClicked[0])
		{
			if (gesture.Pressed) m_Input.MousePos = gesture.PressPosition;
			m_Input.MouseClicked[0] = gesture.Pressed;
			m_Input.MouseDown[0] = gesture.Held;
			m_Input.MouseReleased[0] = gesture.Released;
			m_Input.MouseDoubleClicked[0] = gesture.DoubleClicked;
		}
		~WuiTargetPointerScope()
		{
			m_Input.MousePos = m_Position;
			m_Input.MouseClicked[0] = m_Click;
			m_Input.MouseDown[0] = m_Down;
			m_Input.MouseReleased[0] = m_Release;
			m_Input.MouseDoubleClicked[0] = m_Double;
		}
	private:
		WuiInputState& m_Input;
		glm::vec2 m_Position;
		bool m_Click, m_Down, m_Release, m_Double;
	};

	// Private to WorldRuntime. A context owns one window mount. Within it,
	// panel, stable key and kind identify a node, independently of paint order.
	struct WuiTreeNode
	{
		WuiId Id = 0;
		std::string Panel, Kind;
		uint64_t Scope = 0, Binding = 0, Generation = 0;
		WuiRect HitRect {};
		WuiId Modal = 0;
		int Layer = 0;
		bool Enabled = false;
		bool Routed = false;
		bool Ambiguous = false;
		int Button = 0;
		WuiTargetIntent Intent = WuiTargetIntent::Activate;
		uint64_t Owner = 0;
		WuiContext::EditBinding Edit {};
		uint64_t Parent = 0;
	};

	struct WuiPanelTarget
	{
		uint64_t Scope = 0;
		std::string Panel;
		WuiRect Bounds {};
		int Layer = 0;
	};

	struct WuiTreeFrame
	{
		uint64_t Frame = 0;
		WuiId Modal = 0;
		uint64_t ModalPanel = 0, PopupPanel = 0;
		WuiId Popup = 0;
		WuiId ContextMenu = 0;
		int PopupLayer = 1;
		std::vector<WuiPanelTarget> Panels;
		std::unordered_map<uint64_t, uint64_t> FocusOwners;
		std::vector<WuiTreeNode> Nodes;
		std::unordered_multimap<WuiId, size_t> Index;
		std::vector<WuiOverlayRect> Overlays;
		std::vector<WuiFocusable> Focusables;
		struct AccessBinding
		{
			uint64_t Scope, Owner, Parent;
			size_t ParentIndex;
		};
		uint64_t InputParent = 0;
		size_t InputParentIndex = 0;
		std::vector<AccessBinding> AccessBindings;
		// During construction only the prefix covered by AccessBindings is
		// live. Reuse the previous buffer's string storage until Finish trims it.
		std::vector<WuiAccessNode> Access;
		std::unordered_multimap<WuiId, size_t> AccessIndex;

		WuiTreeNode* Find(WuiId id, const std::string& panel, const std::string& kind, uint64_t scope,
			const WuiContext::EditBinding& edit);
		uint64_t PanelAt(glm::vec2 position) const;
		const WuiTreeNode* Pick(glm::vec2 position, int button) const;
	};

	class WuiTree
	{
	public:
		WuiTree();
		void Begin(uint64_t frame);
		const WuiTreeNode& Bind(WuiTreeNode node);
		void AssignGeneration(WuiTreeNode& node);
		void Finish(WuiId modal);
		void Present();

		const uint64_t Mount;
		WuiTreeFrame Candidate, Presented;
		bool Ready = false, Building = false;
		// Layout is still provisional until EndAutoPopup fits it to the viewport.
		int MeasuringPopup = 0;
		uint64_t ActivePanel = 0;
		struct NumericKey
		{
			uint64_t Scope;
			WuiContext::EditBinding Edit;
			WuiId Field, Kind;
			bool operator<(const NumericKey& rhs) const
			{
				return std::tie(Scope, Edit, Field, Kind) < std::tie(rhs.Scope, rhs.Edit, rhs.Field, rhs.Kind);
			}
			bool Matches(uint64_t doc, uint64_t object, WuiId field) const
			{
				return (!doc || doc == Edit[0]) && (!object || object == Edit[1]) && (!field || field == Field);
			}
		};
		struct NumericEntry
		{
			std::any State;
			std::string Initial;
			uint64_t Frame = 0;
			bool Dirty = false;
		};
		std::map<NumericKey, NumericEntry> Numbers;
	};

	// Runtime-only storage. Do not key by the address of a caller's temporary
	// numeric value. A suspended field retains its raw text, caret and selection.
	template<class T>
	class WuiNumericSession
	{
	public:
		// A field reset is scoped more tightly than a document discard. In
		// particular an empty binding is literal here, never a wildcard.
		static void DiscardField(WuiContext& ctx, WuiId field)
		{
			if (!field) return;
			auto& numbers = ctx.m_Tree->Numbers;
			const WuiTree::NumericKey first { ctx.BindingScope(), ctx.CurrentEditBinding(), field, 0 };
			auto it = numbers.lower_bound(first);
			while (it != numbers.end() && it->first.Scope == first.Scope &&
				it->first.Edit == first.Edit && it->first.Field == field)
				it = numbers.erase(it);
			if (ctx.Focus() == field) ctx.SetFocus(0);
		}

		WuiNumericSession(WuiContext& ctx, WuiId field, const char* kind)
			: m_Ctx(ctx), m_Key { ctx.BindingScope(), ctx.CurrentEditBinding(), field, HashId(kind) }
		{
			const auto& numbers = ctx.m_Tree->Numbers;
			const auto it = numbers.find(m_Key);
			if (it == numbers.end()) return;
			if (const auto* prior = std::any_cast<T>(&it->second.State))
			{
				State = *prior;
				if (State.Editing && ctx.Focus() != field)
				{
					State.MouseSelecting = false;
					if (!it->second.Dirty) State.Editing = false;
					else Resuming = true;
				}
				m_Editing = State.Editing;
			}
		}
		~WuiNumericSession()
		{
			auto& numbers = m_Ctx.m_Tree->Numbers;
			if (!State.Editing && !State.Pressed && !State.Dragging && m_Ctx.Focus() != m_Key.Field)
			{
				numbers.erase(m_Key);
				return;
			}
			auto& entry = numbers[m_Key];
			if (!m_Editing && State.Editing) entry.Initial = State.Buffer;
			entry.Dirty = State.Editing && State.Buffer != entry.Initial;
			entry.Frame = m_Ctx.Frame();
			entry.State = std::move(State);
		}
		T State {};
		bool Resuming = false;
	private:
		WuiContext& m_Ctx;
		WuiTree::NumericKey m_Key;
		bool m_Editing = false;
	};
}
