#include "wldpch.h"
#include "World/UI/UiHost.h"

#include "World/Core/Log.h"
#include "World/Core/Application.h"
#include "World/Core/Input.h"
#include "World/Core/Window.h"
#include "World/Gameplay/Runtime/GameApp.h"
#include "World/UI/UiDocument.h"
#include "World/UI/UiNodeRegistry.h"
#include "World/UI/UiPainter.h"
#include "World/UI/UiTypes.h"
#include "World/UI/UiWorldProjector.h"
#include "World/Utils/Paths.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiScriptedInput.h"

#include <GLFW/glfw3.h>

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <system_error>
#include <vector>

namespace World
{
	namespace
	{
		UiHost* s_ActiveUiHost = nullptr;

		//
		//
		bool ValidateNodeTypes(const UI::UiDocument& document, std::string* error)
		{
			std::vector<std::pair<std::string, std::string>> unknown;
			document.ForEachNode([&unknown](const UI::UiNode& node, const std::string& path)
			{
				if (UI::UiNodeRegistry::Find(node.Type) == nullptr)
					unknown.emplace_back(node.Type, path);
			});
			if (unknown.empty())
				return true;

			if (error)
			{
				std::string message = "unknown UI node type(s) (not registered in UiNodeRegistry): ";
				const std::size_t shown = std::min<std::size_t>(unknown.size(), 3);
				for (std::size_t index = 0; index < shown; ++index)
				{
					if (index > 0)
						message += "; ";
					message += "'" + unknown[index].first + "' at '" + unknown[index].second + "'";
				}
				if (unknown.size() > shown)
					message += " (+" + std::to_string(unknown.size() - shown) + " more)";
				*error = std::move(message);
			}
			return false;
		}
	}

	std::filesystem::path UiHost::FirstUiDocument(const std::filesystem::path& candidate)
	{
		std::error_code error;
		if (std::filesystem::is_regular_file(candidate, error))
			return candidate.extension() == UI::kUiDocumentExtension ? candidate : std::filesystem::path {};
		if (!std::filesystem::is_directory(candidate, error))
			return {};

		std::vector<std::filesystem::path> documents;
		std::filesystem::directory_iterator iterator(candidate, error);
		const std::filesystem::directory_iterator end;
		for (; !error && iterator != end; iterator.increment(error))
		{
			const std::filesystem::directory_entry& entry = *iterator;
			std::error_code entryError;
			if (entry.path().extension() == UI::kUiDocumentExtension && entry.is_regular_file(entryError))
				documents.push_back(entry.path());
		}
		if (documents.empty())
			return {};
		std::sort(documents.begin(), documents.end());
		return documents.front();
	}

	UiHost* UiHost::GetActive()
	{
		return s_ActiveUiHost;
	}

	std::filesystem::path UiHost::ResolveDocumentPath() const
	{
		if (const char* fromEnvironment = std::getenv("WLD_UI_DOC"))
		{
			if (fromEnvironment[0] != '\0')
			{
				std::filesystem::path candidate(fromEnvironment);
				if (candidate.is_relative())
					candidate = m_ContentRoot / candidate;
				if (const std::filesystem::path explicitDocument = FirstUiDocument(candidate);
					!explicitDocument.empty())
					return explicitDocument;
				WLD_CORE_WARN("[ui] WLD_UI_DOC='{0}' resolved to no .wui document ('{1}'); falling back to the content root",
					fromEnvironment, candidate.string());
			}
		}

		return FirstUiDocument(m_ContentRoot / "ui");
	}

	void UiHost::Initialize(const std::filesystem::path& contentRoot, bool autoLoadDefault)
	{
		Shutdown();
		s_ActiveUiHost = this;
		m_ContentRoot = contentRoot.empty() ? Paths::AssetRoot() : contentRoot;

		UI::RegisterBuiltinBindingSources(Gameplay::GameApp::TryGet());

		if (autoLoadDefault || std::getenv("WLD_UI_DOC"))
		{
			const std::filesystem::path documentPath = ResolveDocumentPath();
			if (!documentPath.empty())
				OpenDocument(documentPath);
		}
	}

	bool UiHost::OpenDocument(const std::filesystem::path& path)
	{
		std::filesystem::path documentPath = path;
		if (documentPath.is_relative())
			documentPath = m_ContentRoot / documentPath;

		if (!std::filesystem::exists(documentPath))
		{
			std::filesystem::path alt = m_ContentRoot / "ui" / path.filename();
			if (std::filesystem::exists(alt))
				documentPath = alt;
			else
			{
				WLD_CORE_WARN("[ui] cannot open UI document '{0}': file not found", documentPath.string());
				return false;
			}
		}

		UI::UiDocument document;
		std::string error;
		if (!UI::UiDocumentIO::LoadFile(documentPath, document, &error))
		{
			WLD_CORE_WARN("[ui] game UI disabled: cannot load '{0}': {1}", documentPath.string(), error);
			return false;
		}

		std::string typeError;
		if (!ValidateNodeTypes(document, &typeError))
		{
			WLD_CORE_WARN("[ui] game UI disabled: {0} (document '{1}')",
				typeError, documentPath.string());
			return false;
		}

		std::string buildError;
		if (!m_Screen.Build(document, &buildError))
		{
			WLD_CORE_WARN("[ui] game UI disabled: {0} (document '{1}')",
				buildError, documentPath.string());
			return false;
		}

		m_DocumentPath = documentPath.string();
		m_Bindings.Attach(m_Screen);
		m_Overrides.Clear();
		m_BindingProblemReported = false;
		if (const char* dump = std::getenv("WLD_UI_A11Y_DUMP"))
			if (dump[0] != '\0')
				m_A11yDumpPath = dump;

		if (m_A11yMode == UiHostAccessibilityMode::OwnChannel)
			Wui::WuiAccessibility::Get().SetEnabled(true);
		m_Enabled = true;
		m_DocumentStamp = ReadDocumentStamp(documentPath);
		m_LastReloadError.clear();

		WLD_CORE_INFO("[ui] game UI opened from '{0}' (screen '{1}', {2} nodes)",
			m_DocumentPath, m_Screen.Document().Screen, m_Screen.Count());

		SeedPagesFromEnvironment();
		return true;
	}

	void UiHost::CloseDocument()
	{
		if (!m_Enabled)
			return;

		if (m_A11yMode == UiHostAccessibilityMode::OwnChannel)
		{
			if (!m_A11yDumpPath.empty())
				WriteAccessibilityDump();
			Wui::WuiAccessibility::Get().SetEnabled(false);
		}
		else
		{
			const std::string panel = m_PanelId.empty() ? m_Screen.Document().Screen : m_PanelId;
			Wui::WuiAccessibility::Get().ClearPanel(m_WindowKey, panel);
		}

		ClearPages();
		m_Screen = UI::UiScreen {};
		m_DocumentPath.clear();
		m_A11yDumpPath.clear();
		m_Enabled = false;
		m_DocumentStamp = DocumentStamp {};
		m_Bindings.Reset();
		m_Overrides.Clear();
		m_ScriptOverrides.Clear();
		WLD_CORE_INFO("[ui] game UI document closed");
	}

	void UiHost::Shutdown()
	{
		if (s_ActiveUiHost == this)
			s_ActiveUiHost = nullptr;
		CloseDocument();
		m_HasSurface = false;
		m_Origin = glm::vec2 { 0.0f, 0.0f };
		m_A11yDumpWritten = false;
		m_PaintProblemReported = false;
		m_WorldProblemReported = false;
		m_BindingRuntime = UI::UiBindingContext {};
		m_BindingVersion = 0;
		m_HasBindingRuntime = false;
		m_BindingProblemReported = false;
		m_LastReloadError.clear();
		m_Enabled = false;
	}

	void UiHost::SetSurface(const UI::UiSurface& surface)
	{
		m_Surface = surface;
		m_HasSurface = true;
	}

	void UiHost::SetOrigin(glm::vec2 origin)
	{
		m_Origin = origin;
	}

	void UiHost::ClearSurface()
	{
		m_HasSurface = false;
		m_Origin = glm::vec2 { 0.0f, 0.0f };
	}

	void UiHost::DrawFrame(Wui::WuiContext& ctx, const Wui::WuiInputState& input)
	{
		if (!m_Enabled)
			return;

		if (m_Router.IsEditing())
		{
			ctx.SetTextInputActive(true);
		}

		UI::UiSurface surface;
		if (m_HasSurface)
			surface = m_Surface;
		else
		{
			surface.PhysicalSize = input.ViewportSize;
			surface.DpiScale = PlatformContentScale();
		}

		const UI::UiDocument& document = m_Screen.Document();
		UI::UiViewport viewport = UI::ComputeUiViewport(document.Design, document.SafeArea, surface);
		viewport.PhysicalOrigin = m_Origin;
		if (!m_Screen.Layout(viewport))
			return;

		if (m_WorldSpaceEnabled)
		{
			UI::UiWorldCamera worldCamera = m_WorldCamera;
			const float uiScale = Wui::UiScale() > 0.0f ? Wui::UiScale() : 1.0f;
			worldCamera.ScreenSize /= uiScale;
			const UI::UiWorldResult world = UI::ApplyWorldAnchors(
				m_Screen, viewport, worldCamera, m_WorldResolver);
			if (!world.Warnings.empty() && !m_WorldProblemReported)
			{
				m_WorldProblemReported = true;
				WLD_CORE_WARN("[ui] world-space anchor: {0}", world.Warnings.front());
			}
		}

		if (m_Bindings.Count() > 0 && m_HasBindingRuntime)
		{
			m_Bindings.Refresh(UI::UiBindingDataSource { m_BindingVersion, &m_BindingRuntime });
			m_Overrides.Clear();
			for (const UI::UiBinding& binding : m_Bindings.Entries())
			{
				std::string value;
				if (m_Bindings.Value(binding.NodeId, binding.Target, value))
					m_Overrides.Set(binding.NodeId, binding.Target, std::move(value));
			}
			for (const auto& entry : m_ScriptOverrides.Entries())
			{
				m_Overrides.Set(entry.NodeId, entry.Property, entry.Value);
			}
			if (!m_Bindings.Warnings().empty() && !m_BindingProblemReported)
			{
				m_BindingProblemReported = true;
				const UI::UiBindingWarning& first = m_Bindings.Warnings().front();
				WLD_CORE_WARN("[ui] binding '{0}' (node '{1}', target '{2}') not resolved: {3}",
					first.Source, first.NodeId, first.Target, first.Message);
			}
		}
		else if (!m_ScriptOverrides.Empty())
		{
			for (const auto& entry : m_ScriptOverrides.Entries())
				m_Overrides.Set(entry.NodeId, entry.Property, entry.Value);
		}

		if (m_A11yMode == UiHostAccessibilityMode::OwnChannel)
		{
			const std::string panel = m_PanelId.empty() ? document.Screen : m_PanelId;
			Wui::WuiAccessibility::Get().ClearPanel(m_WindowKey, panel);
		}

		UI::UiPaintOptions options;
		options.WindowKey = m_WindowKey;
		options.PanelId = m_PanelId.empty() ? document.Screen : m_PanelId;
		options.RegisterAccessibility = true;
		options.Overrides = &m_Overrides;
		options.HoveredNodeId = m_Router.LastFrame().HitId;
		if (input.MouseDown[0] && !options.HoveredNodeId.empty())
			options.PressedNodeId = options.HoveredNodeId;
		options.FocusedNodeId = m_Router.FocusedId();
		if (m_Router.IsDragging())
			options.DraggingNodeId = m_Router.DraggingId();
		if (m_Router.IsEditing())
		{
			options.EditingNodeId = m_Router.EditingNodeId();
			options.EditingText = m_Router.EditingText();
		}

		const std::vector<UI::UiDrawItem> layers = m_Navigator.Layers();
		if (!layers.empty())
		{
			for (const HostedPage& hosted : m_Pages)
			{
				if (hosted.Screen != nullptr)
					hosted.Screen->Layout(viewport);
			}
			for (const UI::UiDrawItem& item : layers)
			{
				if (item.Page == nullptr || item.Page->Screen == nullptr)
					continue;
				UI::UiPaintOptions pageOptions = options;
				pageOptions.Page = item.Page->Name;
				pageOptions.Layer = static_cast<int>(item.Layer);
				const UI::UiPaintResult pageResult =
					UI::UiPainter::Paint(ctx, *item.Page->Screen, pageOptions);
				if (!pageResult.Ok() && !m_PaintProblemReported)
				{
					m_PaintProblemReported = true;
					const std::string first = pageResult.Errors.empty() ? std::string("(unknown)")
						: pageResult.Errors.front().Message;
					WLD_CORE_WARN("[ui] {0} node(s) skipped while painting page '{1}': {2}",
						pageResult.SkippedNodes, item.Page->Name, first);
				}
			}
			return;
		}

		const UI::UiPaintResult result = UI::UiPainter::Paint(ctx, m_Screen, options);
		if (!result.Ok() && !m_PaintProblemReported)
		{
			m_PaintProblemReported = true;
			const std::string first = result.Errors.empty() ? std::string("(unknown)")
				: result.Errors.front().Message;
			WLD_CORE_WARN("[ui] {0} node(s) skipped while painting '{1}': {2}",
				result.SkippedNodes, m_DocumentPath, first);
		}
	}

	bool UiHost::WriteAccessibilityDump(const std::filesystem::path& path) const
	{
		const std::filesystem::path target = path.empty() ? m_A11yDumpPath : path;
		if (!m_Enabled || target.empty())
			return false;

		const std::string json = Wui::WuiAccessibility::Get().Serialize();
		std::ofstream file(target, std::ios::binary | std::ios::trunc);
		if (!file)
		{
			WLD_CORE_WARN("[ui] failed to open accessibility dump '{0}'", target.string());
			return false;
		}
		file << json;
		if (!file.good())
		{
			WLD_CORE_WARN("[ui] failed to write accessibility dump '{0}'", target.string());
			return false;
		}
		WLD_CORE_INFO("[ui] accessibility dump written ({0} bytes): {1}", json.size(), target.string());
		return true;
	}

	void UiHost::EndFrame()
	{
		if (!m_Enabled || m_A11yDumpWritten || m_A11yDumpPath.empty())
			return;

		m_A11yDumpWritten = true;
		WriteAccessibilityDump();
	}


	UiHost::DocumentStamp UiHost::ReadDocumentStamp(const std::filesystem::path& path)
	{
		std::error_code error;
		const uintmax_t size = std::filesystem::file_size(path, error);
		if (error)
			return DocumentStamp {};
		const std::filesystem::file_time_type writeTime = std::filesystem::last_write_time(path, error);
		if (error)
			return DocumentStamp {};

		DocumentStamp stamp;
		stamp.Exists = true;
		stamp.Size = size;
		stamp.Modified = static_cast<long long>(writeTime.time_since_epoch().count());
		return stamp;
	}

	bool UiHost::Reload(std::string* error)
	{
		const auto fail = [error](const std::string& message) {
			if (error)
				*error = message;
			return false;
		};

		if (!m_Enabled || m_DocumentPath.empty())
			return fail("no .wui document is loaded");

		const std::filesystem::path documentPath(m_DocumentPath);
		const DocumentStamp stampBefore = ReadDocumentStamp(documentPath);

		std::vector<std::pair<std::string, glm::vec2>> scrollOffsets;
		for (const UI::UiNodeInstance& node : m_Screen.Nodes())
		{
			const glm::vec2 offset = m_Screen.ScrollOffset(node.Id);
			if (offset.x != 0.0f || offset.y != 0.0f)
				scrollOffsets.emplace_back(node.Id, offset);
		}
		const std::string focusedId = m_Router.FocusedId();
		const UI::UiFocusDomain focusDomain = m_Router.FocusDomain();

		struct PageRecord
		{
			UI::UiLayer Layer = UI::UiLayer::Page;
			std::string Name;
			const UI::UiScreen* Screen = nullptr;
		};
		std::vector<PageRecord> recordedPages;
		for (int layer = 0; layer < UI::kUiLayerCount; ++layer)
		{
			const UI::UiLayer current = static_cast<UI::UiLayer>(layer);
			for (const UI::UiPage& page : m_Navigator.LayerPages(current))
				recordedPages.push_back(PageRecord { current, page.Name, page.Screen });
		}

		UI::UiDocument document;
		std::string loadError;
		if (!UI::UiDocumentIO::LoadFile(documentPath, document, &loadError))
		{
			m_DocumentStamp = stampBefore;
			m_LastReloadError = loadError.empty()
				? "cannot read '" + m_DocumentPath + "'" : loadError;
			return fail(m_LastReloadError);
		}

		std::string typeError;
		if (!ValidateNodeTypes(document, &typeError))
		{
			m_DocumentStamp = stampBefore;
			m_LastReloadError = typeError;
			return fail(m_LastReloadError);
		}

		std::string buildError;
		if (!m_Screen.Build(document, &buildError))
		{
			m_DocumentStamp = stampBefore;
			m_LastReloadError = buildError.empty() ? std::string("cannot build UI screen") : buildError;
			return fail(m_LastReloadError);
		}

		m_DocumentStamp = ReadDocumentStamp(documentPath);
		m_LastReloadError.clear();

		m_Bindings.Attach(m_Screen);
		m_Overrides.Clear();
		m_BindingProblemReported = false;
		m_PaintProblemReported = false;
		m_WorldProblemReported = false;

		if (m_Screen.Viewport().Scale > 0.0f)
			m_Screen.Layout(m_Screen.Viewport());

		for (const auto& [id, offset] : scrollOffsets)
			m_Screen.SetScrollOffset(id, offset);
		if (!focusedId.empty() && !m_Router.SetFocus(m_Screen, focusedId, focusDomain))
			m_Router.ClearFocus();

		std::size_t reloadedPages = 0;
		for (HostedPage& hosted : m_Pages)
		{
			if (hosted.Screen == nullptr || hosted.DocumentPath.empty())
				continue;
			UI::UiDocument pageDocument;
			std::string pageError;
			const bool pageLoaded = UI::UiDocumentIO::LoadFile(hosted.DocumentPath, pageDocument, &pageError)
				&& ValidateNodeTypes(pageDocument, &pageError)
				&& hosted.Screen->Build(pageDocument, &pageError);
			hosted.Stamp = ReadDocumentStamp(hosted.DocumentPath);
			if (!pageLoaded)
			{
				WLD_CORE_WARN("[ui] page document '{0}' kept the previous version: {1}",
					hosted.DocumentPath.string(), pageError);
				continue;
			}
			++reloadedPages;
		}

		if (!recordedPages.empty())
		{
			m_Navigator.Reset();
			std::size_t restoredPages = 0;
			for (int layer = 0; layer < UI::kUiLayerCount; ++layer)
			{
				const UI::UiLayer current = static_cast<UI::UiLayer>(layer);
				for (const PageRecord& record : recordedPages)
				{
					if (record.Layer != current || record.Screen == nullptr)
						continue;
					const UI::UiPage page = UI::MakeUiPage(*record.Screen, record.Name);
					const bool pushed = current == UI::UiLayer::Page ? m_Navigator.Push(page)
						: current == UI::UiLayer::Modal ? m_Navigator.PushModal(page)
						: m_Navigator.PushLayer(current, page);
					if (pushed)
						++restoredPages;
				}
			}
			WLD_CORE_INFO("[ui] page stack migrated across reload: {0}/{1} page(s) restored, "
				"{2} page document(s) re-read, {3} modal(s), top '{4}'",
				restoredPages, recordedPages.size(), reloadedPages, m_Navigator.ModalCount(),
				m_Navigator.Top() != nullptr ? m_Navigator.Top()->Name : std::string("(none)"));
		}

		WLD_CORE_INFO("[ui] document reloaded: '{0}' (screen '{1}', {2} nodes, {3} scroll offset(s) kept, focus '{4}')",
			m_DocumentPath, m_Screen.Document().Screen, m_Screen.Count(), scrollOffsets.size(),
			m_Router.FocusedId());
		return true;
	}

	void UiHost::PollDocumentChanges()
	{
		if (!m_Enabled || m_DocumentPath.empty())
			return;

		bool dirty = false;
		const DocumentStamp current = ReadDocumentStamp(std::filesystem::path(m_DocumentPath));
		if (current.Exists && !(current.Exists == m_DocumentStamp.Exists
			&& current.Size == m_DocumentStamp.Size && current.Modified == m_DocumentStamp.Modified))
			dirty = true;
		for (const HostedPage& hosted : m_Pages)
		{
			if (dirty)
				break;
			if (hosted.Screen == nullptr || hosted.DocumentPath.empty())
				continue;
			const DocumentStamp stamp = ReadDocumentStamp(hosted.DocumentPath);
			if (stamp.Exists && !(stamp.Exists == hosted.Stamp.Exists && stamp.Size == hosted.Stamp.Size
				&& stamp.Modified == hosted.Stamp.Modified))
				dirty = true;
		}
		if (!dirty)
			return;

		std::string error;
		if (!Reload(&error))
			WLD_CORE_WARN("[ui] document reload failed, keeping the previous version: {0}", error);
	}


	float UiHost::PlatformContentScale()
	{
		if (!Application::HasInstance())
			return 1.0f;
		void* nativeWindow = Application::Get().GetWindow().GetNativeWindow();
		if (nativeWindow == nullptr)
			return 1.0f;
		float xScale = 0.0f;
		float yScale = 0.0f;
		glfwGetWindowContentScale(static_cast<GLFWwindow*>(nativeWindow), &xScale, &yScale);
		(void)yScale;
		if (!(xScale > 0.0f))
			return 1.0f;
		return xScale;
	}

	Wui::WuiInputState UiPlatformInputSampler::Sample(glm::vec2 viewportSize, const std::string& windowKey,
		bool applyScriptedInput, bool suppressDevicePointer)
	{
		Wui::WuiInputState state;
		state.ViewportSize = viewportSize;
		if (!Application::HasInstance())
			return state;

		if (suppressDevicePointer)
		{
			if (applyScriptedInput)
			{
				Wui::WuiScriptedInput::Get().Apply(windowKey, state);
			}
			for (int button = 0; button < 3; ++button)
				m_PrevDown[button] = state.MouseDown[button];
			return state;
		}

		const float scale = Wui::UiScale() > 0.0f ? Wui::UiScale() : 1.0f;
		const auto position = Input::GetMousePosition();
		state.MousePos = glm::vec2(position.first, position.second) / scale;

		for (int button = 0; button < 3; ++button)
		{
			const bool down = Input::IsMouseButtonPressed(button);
			state.MouseDown[button] = down;
			state.MouseClicked[button] = down && !m_PrevDown[button];
				m_PrevDown[button] = down;
		}

		state.Wheel = Input::GetScrollDelta().second;

		if (applyScriptedInput)
		{
			Wui::WuiScriptedInput::Get().Apply(windowKey, state);
			for (int button = 0; button < 3; ++button)
				m_PrevDown[button] = state.MouseDown[button];
		}
		return state;
	}

	bool UiHost::RouteInput(const Wui::WuiInputState& input)
	{
		if (!m_Enabled)
			return false;

		const UI::UiScreen* top = m_Navigator.TopInteractiveScreen();
		if (top != nullptr && top != &m_Screen)
		{
			m_Router.SetCommandQueue(&m_Commands);
			m_Router.Update(m_Navigator, input);
			const UI::UiInputFrame& pageFrame = m_Router.LastFrame();
			return pageFrame.PointerConsumed || pageFrame.WheelConsumed;
		}
		m_Router.Update(m_Screen, input, m_Commands);
		const UI::UiInputFrame& frame = m_Router.LastFrame();
		return frame.PointerConsumed || frame.WheelConsumed;
	}

	void UiHost::SetProperty(std::string nodeId, std::string prop, std::string value)
	{
		m_Overrides.Set(nodeId, prop, value);
		m_ScriptOverrides.Set(std::move(nodeId), std::move(prop), std::move(value));
	}

	std::string UiHost::GetProperty(std::string_view nodeId, std::string_view prop) const
	{
		if (const std::string* over = m_Overrides.Find(nodeId, prop))
			return *over;
		if (const UI::UiNodeInstance* node = m_Screen.Find(nodeId))
			if (node->Source)
				if (const UI::UiProp* p = node->Source->FindProp(prop))
					return p->Value;
		return {};
	}

	void UiHost::ClearScriptOverrides()
	{
		m_ScriptOverrides.Clear();
	}

	void UiHost::SetEditingText(std::string_view nodeId, std::string text)
	{
		m_Router.SetEditingText(nodeId, std::move(text));
	}

	void UiHost::SetBindingRuntime(const UI::UiBindingContext& runtime, uint64_t version)
	{
		m_BindingRuntime = runtime;
		m_BindingVersion = version;
		m_HasBindingRuntime = true;
	}


	bool UiHost::LoadPageDocument(UI::UiLayer layer, const std::filesystem::path& documentPath, std::string* error)
	{
		const auto fail = [error](const std::string& message) {
			if (error)
				*error = message;
			return false;
		};

		std::filesystem::path candidate = documentPath;
		if (candidate.is_relative())
			candidate = m_ContentRoot / candidate;
		const std::filesystem::path resolved = FirstUiDocument(candidate);
		if (resolved.empty())
			return fail("no .wui document at '" + candidate.string() + "'");

		UI::UiDocument document;
		std::string loadError;
		if (!UI::UiDocumentIO::LoadFile(resolved, document, &loadError))
			return fail(loadError.empty() ? "cannot read '" + resolved.string() + "'" : loadError);
		if (!ValidateNodeTypes(document, &loadError))
			return fail(loadError);

		auto screen = std::make_unique<UI::UiScreen>();
		std::string buildError;
		if (!screen->Build(document, &buildError))
			return fail(buildError.empty() ? std::string("cannot build UI screen") : buildError);

		const UI::UiPage page = UI::MakeUiPage(*screen);
		const bool pushed = layer == UI::UiLayer::Page ? m_Navigator.Push(page)
			: layer == UI::UiLayer::Modal ? m_Navigator.PushModal(page)
			: m_Navigator.PushLayer(layer, page);
		if (!pushed)
			return fail("navigator rejected the page");
		m_Pages.push_back(HostedPage { layer, resolved, ReadDocumentStamp(resolved), std::move(screen) });
		WLD_CORE_INFO("[ui] page loaded from '{0}' (screen '{1}', layer {2}, {3} nodes)",
			resolved.string(), page.Name, UI::UiLayerName(layer), m_Pages.back().Screen->Count());
		return true;
	}

	void UiHost::SeedPagesFromEnvironment()
	{
		if (!m_Enabled)
			return;

		const auto seed = [this](const char* variable, UI::UiLayer layer) {
			const char* raw = std::getenv(variable);
			if (raw == nullptr || raw[0] == '\0')
				return;
			const std::string value(raw);
			std::size_t start = 0;
			for (;;)
			{
				const std::size_t separator = value.find(';', start);
				const std::string item = separator == std::string::npos
					? value.substr(start) : value.substr(start, separator - start);
				if (!item.empty())
				{
					std::string error;
					if (!LoadPageDocument(layer, item, &error))
						WLD_CORE_WARN("[ui] {0}='{1}' ignored: {2}", variable, item, error);
				}
				if (separator == std::string::npos)
					break;
				start = separator + 1;
			}
		};
		seed("WLD_UI_PAGE", UI::UiLayer::Page);
		seed("WLD_UI_MODAL", UI::UiLayer::Modal);
	}

	void UiHost::ClearPages()
	{
		m_Navigator.Reset();
		m_Pages.clear();
	}
}
