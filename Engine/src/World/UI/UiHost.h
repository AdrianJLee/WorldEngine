#pragma once

//
//

#include "World/Core/Export.h"
#include "World/UI/UiInputRouter.h"
#include "World/UI/UiFrameState.h"
#include "World/UI/UiBinding.h"
#include "World/UI/UiBindingSources.h"
#include "World/UI/UiNavigator.h"
#include "World/UI/UiPainter.h"
#include "World/UI/UiScreen.h"
#include "World/UI/UiTypes.h"
#include "World/UI/UiWorldProjector.h"
#include "World/WUI/WuiContext.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <glm/glm.hpp>

namespace World
{
	enum class UiHostAccessibilityMode : uint8_t
	{
		OwnChannel = 0,
		SharedChannel,
	};

	//
	//
	//
	class WLD_API UiPlatformInputSampler
	{
	public:
		Wui::WuiInputState Sample(glm::vec2 viewportSize, const std::string& windowKey = "main",
			bool applyScriptedInput = true, bool suppressDevicePointer = false);

		bool LostFocus() const { return m_LostFocus; }
		static void SuppressPointer(Wui::WuiInputState& input);
		static void SuppressKeyboard(Wui::WuiInputState& input);
	private:
		bool m_Focused = false;
		bool m_LostFocus = false;
	};

	class WLD_API UiHost
	{
	public:
		UiHost() = default;
		~UiHost();
		UiHost(const UiHost&) = delete;
		UiHost& operator=(const UiHost&) = delete;
		UiHost(UiHost&&) = delete;
		UiHost& operator=(UiHost&&) = delete;

		void Initialize(const std::filesystem::path& contentRoot, bool autoLoadDefault = false);

		bool OpenDocument(const std::filesystem::path& documentPath);

		void CloseDocument();

		static UiHost* GetActive();
		void Shutdown();

		bool Enabled() const { return m_Enabled; }
		const std::string& DocumentPath() const { return m_DocumentPath; }

		//
		//
		UI::UiNavigator& Navigator() { return m_Navigator; }
		const UI::UiNavigator& Navigator() const { return m_Navigator; }

		const std::string& WindowKey() const { return m_WindowKey; }

		void SetAccessibilityMode(UiHostAccessibilityMode mode) { m_A11yMode = mode; }
		UiHostAccessibilityMode AccessibilityMode() const { return m_A11yMode; }
		void SetAccessibilityPanel(std::string panelId) { m_PanelId = std::move(panelId); }

		void SetSurface(const UI::UiSurface& surface);
		void SetOrigin(glm::vec2 origin);
		void ClearSurface();

		void SetWorldSpace(bool enabled) { m_WorldSpaceEnabled = enabled; }
		bool WorldSpaceEnabled() const { return m_WorldSpaceEnabled; }
		void SetWorldCamera(const UI::UiWorldCamera& camera) { m_WorldCamera = camera; }
		void SetWorldPositionResolver(UI::UiWorldPositionResolver resolver)
		{
			m_WorldResolver = std::move(resolver);
		}

		void DrawFrame(Wui::WuiContext& ctx, const Wui::WuiInputState& input);
		// Explicit elapsed time lets a replay or a paused game use its own clock.
		void DrawFrame(Wui::WuiContext& ctx, const Wui::WuiInputState& input, float elapsedSeconds);
		void SetReducedMotion(bool enabled) { m_ReducedMotion = enabled; }
		void EndFrame();
		bool WriteAccessibilityDump(const std::filesystem::path& path = {}) const;

		//
		//
		bool Reload(std::string* error = nullptr);
		void PollDocumentChanges();
		const std::string& LastReloadError() const { return m_LastReloadError; }

		const UI::UiScreen& Screen() const { return m_Screen; }
		const UI::UiInputRouter& InputRouter() const { return m_Router; }

		bool RouteInput(const Wui::WuiInputState& input);
		void CancelInput();
		bool BlocksGameplayKey(uint32_t key) const;
		void FilterUnderlyingInput(Wui::WuiInputState& input) const;
		const UI::UiCommandQueue& Commands() const { return m_Commands; }
		void ClearCommands() { m_Commands.Clear(); }

		//
		void SetBindingRuntime(const UI::UiBindingContext& runtime, uint64_t version);
		const UI::UiBindingTable& Bindings() const { return m_MainFrame.Bindings; }
		const UI::UiPropertyOverrideTable& PropertyOverrides() const { return m_MainFrame.Overrides; }
		uint64_t PageInstance(const UI::UiScreen& screen) const;
		const UI::UiScreen* FindPage(uint64_t instance) const;
		bool SetPageProperty(uint64_t instance, std::string_view nodeKey, std::string_view prop, std::string_view value);
		bool GetPageProperty(uint64_t instance, std::string_view nodeKey, std::string_view prop, std::string& value) const;

		void SetProperty(std::string nodeId, std::string prop, std::string value);
		std::string GetProperty(std::string_view nodeId, std::string_view prop) const;
		void ClearScriptOverrides();

		void SetEditingText(std::string_view nodeId, std::string text);

		static float PlatformContentScale();

	private:
		std::filesystem::path ResolveDocumentPath() const;
		static std::filesystem::path FirstUiDocument(const std::filesystem::path& candidate);

		struct DocumentStamp
		{
			bool Exists = false;
			uintmax_t Size = 0;
			long long Modified = 0;
		};
		static DocumentStamp ReadDocumentStamp(const std::filesystem::path& path);

		//
		struct HostedPage
		{
			UI::UiLayer Layer = UI::UiLayer::Page;
			std::filesystem::path DocumentPath;
			DocumentStamp Stamp;
			std::unique_ptr<UI::UiScreen> Screen;
			UI::UiFrameState Frame;

			HostedPage() = default;
			HostedPage(const HostedPage&) = delete;
			HostedPage& operator=(const HostedPage&) = delete;
			HostedPage(HostedPage&&) = default;
			HostedPage& operator=(HostedPage&&) = default;
		};
		bool LoadPageDocument(UI::UiLayer layer, const std::filesystem::path& documentPath, std::string* error);
		void SeedPagesFromEnvironment();
		void ClearPages();
		void EndDocument(bool fadeOut);
		void SyncPages();
		UI::UiFrameState* FindFrame(uint64_t instance);
		void ResolveProperties(UI::UiFrameState& frame);
		bool PreparePage(UI::UiScreen& screen, UI::UiFrameState& frame, const UI::UiSurface& surface);
		bool RebuildPage(UI::UiScreen& screen, UI::UiFrameState& frame,
			const UI::UiDocument& document, std::string& error);

		UI::UiScreen m_Screen;
		UI::UiFrameState m_MainFrame;
		// A retired screen retains the last resolved geometry for painting only.
		// It is never a member of the router, binding table or accessibility tree.
		std::unique_ptr<UI::UiScreen> m_Outgoing;
		float m_FadeTime = 0;
		std::chrono::steady_clock::time_point m_LastPaint{};
		bool m_ReducedMotion = false;
		UI::UiNavigator m_Navigator;
		std::vector<HostedPage> m_Pages;
		std::filesystem::path m_ContentRoot;
		std::string m_DocumentPath;
		std::string m_A11yDumpPath;
		std::string m_WindowKey = "main";
		std::string m_PanelId;
		UI::UiSurface m_Surface;
		glm::vec2 m_Origin { 0.0f, 0.0f };
		bool m_HasSurface = false;
		UiHostAccessibilityMode m_A11yMode = UiHostAccessibilityMode::OwnChannel;
		bool m_WorldSpaceEnabled = false;
		UI::UiWorldCamera m_WorldCamera;
		UI::UiWorldPositionResolver m_WorldResolver;
		bool m_Enabled = false;
		bool m_A11yDumpWritten = false;
		bool m_PaintProblemReported = false;
		bool m_WorldProblemReported = false;
		UI::UiInputRouter m_Router;
		UI::UiCommandQueue m_Commands;
		uint64_t m_PresentedRevision = 0;
		bool m_Presented = false;
		bool m_BlockPointer = false;
		bool m_BlockKeyboard = false;
		bool m_BlockWheel = false;
		std::vector<uint32_t> m_ConsumedKeys;
		UI::UiBindingContext m_BindingRuntime;
		uint64_t m_BindingVersion = 0;
		bool m_HasBindingRuntime = false;
		bool m_BindingProblemReported = false;
		DocumentStamp m_DocumentStamp;
		std::string m_LastReloadError;
	};
}
