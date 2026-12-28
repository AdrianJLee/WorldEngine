#include "wldpch.h"
#include "World/UI/UiNavigator.h"

#include <algorithm>
#include <atomic>
#include <mutex>
#include <utility>

namespace World::UI
{
	namespace
	{
		const std::vector<UiPage>& EmptyPages()
		{
			static const std::vector<UiPage> empty;
			return empty;
		}

		void NoneTransition(float, UiTransitionSample& out)
		{
			out.FromAlpha = 0.0f;
			out.ToAlpha = 1.0f;
		}

		void FadeTransition(float progress, UiTransitionSample& out)
		{
			const float t = std::clamp(progress, 0.0f, 1.0f);
			out.FromAlpha = 1.0f - t;
			out.ToAlpha = t;
		}

		using TransitionEntry = std::pair<std::string, UiTransitionFn>;

		std::vector<TransitionEntry>& TransitionTable()
		{
			static std::vector<TransitionEntry> table;
			return table;
		}

		std::once_flag& TransitionOnce()
		{
			static std::once_flag flag;
			return flag;
		}

		void EnsureBuiltinTransitions()
		{
			std::call_once(TransitionOnce(), [] {
				TransitionTable().push_back(TransitionEntry { kUiTransitionNone, &NoneTransition });
				TransitionTable().push_back(TransitionEntry { kUiTransitionFade, &FadeTransition });
			});
		}

		void InvokeCallback(const std::function<void(const UiPage&)>& callback, const UiPage& page)
		{
			if (!callback) return;
			// A callback may unregister itself or remove the page it received.
			const auto invoke = callback;
			const auto snapshot = page;
			invoke(snapshot);
		}

		// During pause and teardown, callbacks may close pages but cannot
		// recursively pause the same page or repopulate a retiring stack.
		struct BlockInsertion
		{
			static thread_local BlockInsertion* Current;
			const UiNavigator* Owner;
			BlockInsertion* Parent;
			explicit BlockInsertion(const UiNavigator* owner) : Owner(owner), Parent(Current) { Current = this; }
			~BlockInsertion() { Current = Parent; }
		};
		thread_local BlockInsertion* BlockInsertion::Current = nullptr;

		bool FillPageName(const UiNavigator* owner, UiPage& page)
		{
			for (auto* scope = BlockInsertion::Current; scope; scope = scope->Parent)
				if (scope->Owner == owner) return false;
			if (page.Screen == nullptr)
				return false;
			if (page.Name.empty())
				page.Name = page.Screen->Document().Screen;
			page.Instance = UiNavigator::AllocateInstance();
			return true;
		}
	}

	const char* UiLayerName(UiLayer layer)
	{
		switch (layer)
		{
		case UiLayer::Page: return "Page";
		case UiLayer::Modal: return "Modal";
		case UiLayer::Overlay: return "Overlay";
		case UiLayer::Debug: return "Debug";
		}
		return "Unknown";
	}

	UiPage MakeUiPage(const UiScreen& screen, std::string name)
	{
		UiPage page;
		if (name.empty())
			name = screen.Document().Screen;
		page.Name = std::move(name);
		page.Screen = &screen;
		return page;
	}


	bool UiNavigator::Push(UiPage page)
	{
		if (!FillPageName(this, page))
			return false;
		std::vector<UiPage>& pages = m_Layers[static_cast<std::size_t>(UiLayer::Page)];
		std::string from;
		if (!pages.empty())
		{
			from = pages.back().Name;
			const auto revision = m_Revision;
			const BlockInsertion pause(this);
			InvokeCallback(m_Callbacks.OnPause, pages.back());
			if (revision != m_Revision) return false;
		}
		pages.push_back(std::move(page));
		BeginTransition(std::move(from));
		InvokeCallback(m_Callbacks.OnEnter, pages.back());
		return true;
	}

	bool UiNavigator::Pop()
	{
		std::vector<UiPage>& pages = m_Layers[static_cast<std::size_t>(UiLayer::Page)];
		if (pages.empty())
			return false;
		const auto exiting = std::move(pages.back());
		pages.pop_back();
		BeginTransition(exiting.Name);
		const auto revision = m_Revision;
		InvokeCallback(m_Callbacks.OnExit, exiting);
		if (revision == m_Revision && !pages.empty())
			InvokeCallback(m_Callbacks.OnResume, pages.back());
		return true;
	}

	bool UiNavigator::Replace(UiPage page)
	{
		if (!FillPageName(this, page))
			return false;
		std::vector<UiPage>& pages = m_Layers[static_cast<std::size_t>(UiLayer::Page)];
		if (!pages.empty())
		{
			const auto exiting = std::move(pages.back());
			pages.pop_back();
			BeginTransition(exiting.Name);
			const auto revision = m_Revision;
			InvokeCallback(m_Callbacks.OnExit, exiting);
			if (revision != m_Revision) return false;
		}
		else
			BeginTransition({});
		pages.push_back(std::move(page));
		InvokeCallback(m_Callbacks.OnEnter, pages.back());
		return true;
	}

	void UiNavigator::Reset()
	{
		BeginTransition(std::string());
		ExitAllLayers();
	}

	bool UiNavigator::Reset(UiPage page)
	{
		if (!FillPageName(this, page))
			return false;
		BeginTransition({});
		const auto revision = m_Revision;
		ExitAllLayers();
		if (revision != m_Revision) return false;
		std::vector<UiPage>& pages = m_Layers[static_cast<std::size_t>(UiLayer::Page)];
		pages.push_back(std::move(page));
		InvokeCallback(m_Callbacks.OnEnter, pages.back());
		return true;
	}

	std::size_t UiNavigator::Count() const
	{
		return m_Layers[static_cast<std::size_t>(UiLayer::Page)].size();
	}

	bool UiNavigator::Empty() const
	{
		return m_Layers[static_cast<std::size_t>(UiLayer::Page)].empty();
	}

	const UiPage* UiNavigator::Top() const
	{
		const std::vector<UiPage>& pages = m_Layers[static_cast<std::size_t>(UiLayer::Page)];
		return pages.empty() ? nullptr : &pages.back();
	}

	const std::vector<UiPage>& UiNavigator::Stack() const
	{
		return m_Layers[static_cast<std::size_t>(UiLayer::Page)];
	}


	bool UiNavigator::PushModal(UiPage page)
	{
		if (!FillPageName(this, page))
			return false;
		{
			const UiLayer top = TopLayer();
			const std::vector<UiPage>& topPages = LayerPages(top);
			BeginTransition(topPages.empty() ? std::string() : topPages.back().Name);
		}
		std::vector<UiPage>& modals = m_Layers[static_cast<std::size_t>(UiLayer::Modal)];
		modals.push_back(std::move(page));
		InvokeCallback(m_Callbacks.OnEnter, modals.back());
		return true;
	}

	bool UiNavigator::PopModal()
	{
		std::vector<UiPage>& modals = m_Layers[static_cast<std::size_t>(UiLayer::Modal)];
		if (modals.empty())
			return false;
		const auto exiting = std::move(modals.back());
		modals.pop_back();
		BeginTransition(exiting.Name);
		InvokeCallback(m_Callbacks.OnExit, exiting);
		return true;
	}

	std::size_t UiNavigator::ModalCount() const
	{
		return m_Layers[static_cast<std::size_t>(UiLayer::Modal)].size();
	}

	const UiPage* UiNavigator::TopModal() const
	{
		const std::vector<UiPage>& modals = m_Layers[static_cast<std::size_t>(UiLayer::Modal)];
		return modals.empty() ? nullptr : &modals.back();
	}

	const std::vector<UiPage>& UiNavigator::Modals() const
	{
		return m_Layers[static_cast<std::size_t>(UiLayer::Modal)];
	}


	bool UiNavigator::PushLayer(UiLayer layer, UiPage page)
	{
		if (layer != UiLayer::Overlay && layer != UiLayer::Debug)
			return false;
		if (!FillPageName(this, page))
			return false;
		{
			const UiLayer top = TopLayer();
			const std::vector<UiPage>& topPages = LayerPages(top);
			BeginTransition(topPages.empty() ? std::string() : topPages.back().Name);
		}
		std::vector<UiPage>& pages = m_Layers[static_cast<std::size_t>(layer)];
		pages.push_back(std::move(page));
		InvokeCallback(m_Callbacks.OnEnter, pages.back());
		return true;
	}

	bool UiNavigator::PopLayer(UiLayer layer)
	{
		if (layer != UiLayer::Overlay && layer != UiLayer::Debug)
			return false;
		std::vector<UiPage>& pages = m_Layers[static_cast<std::size_t>(layer)];
		if (pages.empty())
			return false;
		const auto exiting = std::move(pages.back());
		pages.pop_back();
		BeginTransition(exiting.Name);
		InvokeCallback(m_Callbacks.OnExit, exiting);
		return true;
	}

	const std::vector<UiPage>& UiNavigator::LayerPages(UiLayer layer) const
	{
		const std::size_t index = static_cast<std::size_t>(layer);
		if (index >= kUiLayerCount)
			return EmptyPages();
		return m_Layers[index];
	}


	std::vector<UiDrawItem> UiNavigator::Layers() const
	{
		std::vector<UiDrawItem> items;
		for (int layer = 0; layer < kUiLayerCount; ++layer)
		{
			const std::vector<UiPage>& pages = m_Layers[static_cast<std::size_t>(layer)];
			for (std::size_t i = 0; i < pages.size(); ++i)
				items.push_back(UiDrawItem { static_cast<UiLayer>(layer), i, &pages[i] });
		}
		return items;
	}

	bool UiNavigator::Back()
	{
		if (!m_Layers[static_cast<std::size_t>(UiLayer::Modal)].empty())
			return PopModal();
		if (!m_Layers[static_cast<std::size_t>(UiLayer::Page)].empty())
			return Pop();
		return false;
	}

	UiLayer UiNavigator::TopLayer() const
	{
		for (int layer = kUiLayerCount - 1; layer >= 0; --layer)
		{
			if (!m_Layers[static_cast<std::size_t>(layer)].empty())
				return static_cast<UiLayer>(layer);
		}
		return UiLayer::Page;
	}

	uint64_t UiNavigator::AllocateInstance()
	{
		static std::atomic<uint64_t> next { 1 };
		return next.fetch_add(1, std::memory_order_relaxed);
	}

	const UiPage* UiNavigator::FindInstance(uint64_t instance) const
	{
		for (const auto& layer : m_Layers)
			for (const UiPage& page : layer)
				if (page.Instance == instance)
					return &page;
		return nullptr;
	}

	const UiPage* UiNavigator::TopInteractivePage() const
	{
		for (int layer = kUiLayerCount - 1; layer >= 0; --layer)
		{
			const std::vector<UiPage>& pages = m_Layers[static_cast<std::size_t>(layer)];
			if (!pages.empty())
				return &pages.back();
		}
		return nullptr;
	}

	uint64_t UiNavigator::RenewInstance(uint64_t instance)
	{
		for (auto& layer : m_Layers)
			for (auto& page : layer)
				if (page.Instance == instance)
				{
					++m_Revision;
					return page.Instance = AllocateInstance();
				}
		return 0;
	}

	const UiScreen* UiNavigator::TopInteractiveScreen() const
	{
		const UiPage* page = TopInteractivePage();
		return page ? page->Screen : nullptr;
	}


	bool UiNavigator::RegisterTransition(std::string_view name, UiTransitionFn fn)
	{
		if (name.empty() || fn == nullptr)
			return false;
		EnsureBuiltinTransitions();
		std::vector<TransitionEntry>& table = TransitionTable();
		for (TransitionEntry& entry : table)
		{
			if (entry.first == name)
			{
				entry.second = fn;
				return true;
			}
		}
		table.push_back(TransitionEntry { std::string(name), fn });
		return true;
	}

	UiTransitionFn UiNavigator::FindTransition(std::string_view name)
	{
		EnsureBuiltinTransitions();
		for (const TransitionEntry& entry : TransitionTable())
		{
			if (entry.first == name)
				return entry.second;
		}
		return nullptr;
	}

	bool UiNavigator::SetTransition(std::string_view name)
	{
		if (FindTransition(name) == nullptr)
			return false;
		m_TransitionName = std::string(name);
		return true;
	}

	const std::string& UiNavigator::TransitionName() const
	{
		return m_TransitionName;
	}

	bool UiNavigator::TransitionActive() const
	{
		return m_TransitionActive;
	}

	void UiNavigator::SetTransitionProgress(float normalized)
	{
		m_TransitionProgress = std::clamp(normalized, 0.0f, 1.0f);
		if (m_TransitionProgress >= 1.0f)
			m_TransitionActive = false;
	}

	float UiNavigator::TransitionProgress() const
	{
		return m_TransitionProgress;
	}

	UiTransitionSample UiNavigator::SampleTransition() const
	{
		UiTransitionSample sample;
		if (!m_TransitionActive)
			return sample;
		const UiTransitionFn fn = FindTransition(m_TransitionName);
		if (fn == nullptr)
			return sample;
		fn(m_TransitionProgress, sample);
		return sample;
	}

	const std::string& UiNavigator::TransitionFromName() const
	{
		return m_TransitionFromName;
	}


	void UiNavigator::SetPageCallbacks(UiPageCallbacks callbacks)
	{
		m_Callbacks = std::move(callbacks);
	}

	const UiPageCallbacks& UiNavigator::PageCallbacks() const
	{
		return m_Callbacks;
	}


	void UiNavigator::BeginTransition(std::string fromName)
	{
		++m_Revision;
		m_TransitionFromName = std::move(fromName);
		m_TransitionProgress = 0.0f;
		const UiTransitionFn fn = FindTransition(m_TransitionName);
		m_TransitionActive = fn != nullptr && fn != &NoneTransition && !m_TransitionFromName.empty();
	}

	void UiNavigator::ExitAllLayers()
	{
		const BlockInsertion teardown(this);
		for (int layer = kUiLayerCount - 1; layer >= 0; --layer)
		{
			std::vector<UiPage>& pages = m_Layers[static_cast<std::size_t>(layer)];
			while (!pages.empty())
			{
				const auto exiting = std::move(pages.back());
				pages.pop_back();
				InvokeCallback(m_Callbacks.OnExit, exiting);
			}
		}
	}
}
