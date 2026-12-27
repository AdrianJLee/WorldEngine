#pragma once

//
//
//

#include "World/Core/Export.h"
#include "World/UI/UiScreen.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace World::UI
{
	enum class UiLayer : uint8_t
	{
		Page = 0,
		Modal = 1,
		Overlay = 2,
		Debug = 3,
	};

	inline constexpr int kUiLayerCount = 4;

	inline constexpr const char* kUiTransitionNone = "None";
	inline constexpr const char* kUiTransitionFade = "Fade";

	WLD_API const char* UiLayerName(UiLayer layer);

	struct UiPage
	{
		std::string Name;
		const UiScreen* Screen = nullptr;
		uint64_t Instance = 0;
	};

	WLD_API UiPage MakeUiPage(const UiScreen& screen, std::string name = std::string());

	struct UiDrawItem
	{
		UiLayer Layer = UiLayer::Page;
		std::size_t Index = 0;
		const UiPage* Page = nullptr;
	};

	struct UiPageCallbacks
	{
		std::function<void(const UiPage&)> OnEnter;
		std::function<void(const UiPage&)> OnExit;
		std::function<void(const UiPage&)> OnPause;
		std::function<void(const UiPage&)> OnResume;
	};

	struct UiTransitionSample
	{
		float FromAlpha = 0.0f;
		float ToAlpha = 1.0f;
	};

	using UiTransitionFn = void (*)(float progress, UiTransitionSample& out);

	class WLD_API UiNavigator
	{
	public:
		static uint64_t AllocateInstance();
		const UiPage* TopInteractivePage() const;
		const UiPage* FindInstance(uint64_t instance) const;
		uint64_t RenewInstance(uint64_t instance);
		uint64_t Revision() const { return m_Revision; }
		bool Push(UiPage page);
		bool Pop();
		bool Replace(UiPage page);
		void Reset();
		bool Reset(UiPage page);

		std::size_t Count() const;
		bool Empty() const;
		const UiPage* Top() const;
		const std::vector<UiPage>& Stack() const;

		bool PushModal(UiPage page);
		bool PopModal();
		std::size_t ModalCount() const;
		const UiPage* TopModal() const;
		const std::vector<UiPage>& Modals() const;

		bool PushLayer(UiLayer layer, UiPage page);
		bool PopLayer(UiLayer layer);
		const std::vector<UiPage>& LayerPages(UiLayer layer) const;

		std::vector<UiDrawItem> Layers() const;
		bool Back();

		UiLayer TopLayer() const;
		const UiScreen* TopInteractiveScreen() const;

		static bool RegisterTransition(std::string_view name, UiTransitionFn fn);
		static UiTransitionFn FindTransition(std::string_view name);
		bool SetTransition(std::string_view name);
		const std::string& TransitionName() const;
		bool TransitionActive() const;
		void SetTransitionProgress(float normalized);
		float TransitionProgress() const;
		UiTransitionSample SampleTransition() const;
		const std::string& TransitionFromName() const;

		void SetPageCallbacks(UiPageCallbacks callbacks);
		const UiPageCallbacks& PageCallbacks() const;

	private:
		void BeginTransition(std::string fromName);
		void ExitAllLayers();

		UiPageCallbacks m_Callbacks;
		std::vector<UiPage> m_Layers[kUiLayerCount];
		std::string m_TransitionName = kUiTransitionNone;
		std::string m_TransitionFromName;
		float m_TransitionProgress = 0.0f;
		bool m_TransitionActive = false;
		uint64_t m_Revision = 0;
	};
}
