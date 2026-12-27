#include "wldpch.h"
#include "World/UI/UiHost.h"

#include "World/Core/Log.h"
#include "World/Core/Application.h"
#include "World/Core/KeyCodes.h"
#include "World/Core/Window.h"
#include "World/Gameplay/Runtime/GameApp.h"
#include "World/UI/UiDocument.h"
#include "World/UI/UiNodeRegistry.h"
#include "World/UI/UiPainter.h"
#include "World/UI/UiResources.h"
#include "World/UI/UiTypes.h"
#include "World/UI/UiWorldProjector.h"
#include "World/Utils/Paths.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiRhiBackend.h"
#include "World/WUI/WuiScriptedInput.h"

#include <GLFW/glfw3.h>

#include <algorithm>
#include <cstdlib>
#include <cmath>
#include <fstream>
#include <system_error>
#include <vector>

namespace World
{
	namespace
	{
		UiHost* s_ActiveUiHost = nullptr;

		void ApplyPageAlpha(Wui::WuiContext& ctx, size_t start, float alpha)
		{
			if (alpha >= 1.0f) return;
			auto& commands = ctx.Commands();
			for (size_t i = start; i < commands.size(); ++i)
			{
				auto& c = commands[i];
				c.Color.A *= alpha;
				c.ShadowColor.A *= alpha;
				c.TextShadowColor.A *= alpha;
				c.TextOutlineColor.A *= alpha;
				for (auto& corner : c.Corners) corner.A *= alpha;
			}
		}

		float PageOpacity(const UI::UiScreen& screen, float elapsed)
		{
			float duration = screen.GameTheme().AnimFastMs;
			auto curve = UI::UiAnimator::FindCurve(UI::kUiCurveEaseInOut);
			if (!screen.Document().Nodes.empty())
			{
				const auto& root = screen.Document().Nodes.front();
				if (const auto* p = root.FindProp("reducedMotion"); p && UI::IsUiPropertyTruthy(p->Value))
					return 1.0f;
				if (const auto* p = root.FindProp("durationMs"))
				{
					char* end = nullptr;
					const float ms = std::strtof(p->Value.c_str(), &end);
					if (end != p->Value.c_str() && !*end && std::isfinite(ms))
						duration = std::clamp(ms, 0.0f, 2000.0f);
				}
				if (const auto* p = root.FindProp("curve"))
					if (auto custom = UI::UiAnimator::FindCurve(p->Value)) curve = custom;
			}
			if (!(duration > 0) || elapsed * 1000 >= duration) return 1.0f;
			const float t = elapsed * 1000 / duration;
			return std::clamp(curve ? curve(t) : t, 0.0f, 1.0f);
		}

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
		if (UI::UiResourceExists(candidate))
			return (candidate.extension() == UI::kUiDocumentExtension || UI::IsUiLayoutModule(candidate))
				? candidate : std::filesystem::path {};
		const auto packedHud = [&]() -> std::filesystem::path {
			if (candidate.filename() != "ui") return {};
			std::vector<uint8_t> name;
			if (UI::ReadUiBytes(candidate / ".wui-default", name))
			{
				const auto file = std::filesystem::u8path(std::string(name.begin(), name.end()));
				if (file == file.filename() && (file.extension() == ".wui" || UI::IsUiLayoutModule(file))
					&& UI::UiResourceExists(candidate / file))
					return candidate / file;
			}
			if (UI::UiResourceExists(candidate / "hud.wui")) return candidate / "hud.wui";
			return {};
		};
		if (UI::UiPackageOnly() || !std::filesystem::is_directory(candidate, error))
			return packedHud();

		std::vector<std::filesystem::path> documents;
		std::filesystem::directory_iterator iterator(candidate, error);
		const std::filesystem::directory_iterator end;
		for (; !error && iterator != end; iterator.increment(error))
		{
			const std::filesystem::directory_entry& entry = *iterator;
			std::error_code entryError;
			if ((entry.path().extension() == UI::kUiDocumentExtension || UI::IsUiLayoutModule(entry.path())) && entry.is_regular_file(entryError))
				documents.push_back(entry.path());
		}
		if (documents.empty())
			return packedHud();
		std::sort(documents.begin(), documents.end());
		return documents.front();
	}

	UiHost* UiHost::GetActive()
	{
		return s_ActiveUiHost;
	}

	UiHost::~UiHost()
	{
		if (s_ActiveUiHost == this)
			s_ActiveUiHost = nullptr;
		Wui::WuiTextFocus::Get().BeginContextFrame(this);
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

		UI::UiDocument document;
		std::string error;
		if (!UI::UiDocumentIO::LoadFile(documentPath, document, &error))
		{
			const auto alt = m_ContentRoot / "ui" / path.filename();
			if (UI::UiResourceExists(documentPath) || alt == documentPath ||
				!UI::UiDocumentIO::LoadFile(alt, document, &error))
			{
				WLD_CORE_WARN("[ui] cannot load '{0}': {1}", documentPath.string(), error);
				return false;
			}
			documentPath = alt;
		}

		std::string typeError;
		if (!ValidateNodeTypes(document, &typeError))
		{
			WLD_CORE_WARN("[ui] game UI disabled: {0} (document '{1}')",
				typeError, documentPath.string());
			return false;
		}

		std::string buildError;
		UI::UiScreen replacement;
		if (!replacement.Build(document, &buildError))
		{
			WLD_CORE_WARN("[ui] game UI disabled: {0} (document '{1}')",
				buildError, documentPath.string());
			return false;
		}

		EndDocument(m_Presented && !m_ReducedMotion && !m_Navigator.TopInteractivePage() &&
			m_Screen.Document().FormatVersion >= 2 && document.FormatVersion >= 2 &&
			document.DocumentKey != m_Screen.Document().DocumentKey);
		m_Screen = std::move(replacement);
		m_DocumentPath = documentPath.string();
		m_MainFrame.Attach(m_Screen, UI::UiNavigator::AllocateInstance());
		m_A11yDumpWritten = false;
		m_Presented = false;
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
		EndDocument(false);
	}

	void UiHost::EndDocument(bool fadeOut)
	{
		m_Outgoing.reset();
		m_FadeTime = 0;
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

		CancelInput();
		ClearPages();
		m_MainFrame = {};
		if (fadeOut) m_Outgoing = std::make_unique<UI::UiScreen>(std::move(m_Screen));
		m_Screen = UI::UiScreen {};
		m_DocumentPath.clear();
		m_A11yDumpPath.clear();
		m_Enabled = false;
		m_DocumentStamp = DocumentStamp {};
		m_Presented = false;
		m_BindingRuntime = {};
		m_HasBindingRuntime = false;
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
		if (!m_HasSurface || m_Surface.PhysicalSize != surface.PhysicalSize || m_Surface.DpiScale != surface.DpiScale)
			m_Presented = false;
		m_Surface = surface;
		m_HasSurface = true;
	}

	void UiHost::SetOrigin(glm::vec2 origin)
	{
		if (m_Origin != origin)
			m_Presented = false;
		m_Origin = origin;
	}

	void UiHost::ClearSurface()
	{
		m_Presented = false;
		m_HasSurface = false;
		m_Origin = glm::vec2 { 0.0f, 0.0f };
	}

	void UiHost::ResolveProperties(UI::UiFrameState& frame)
	{
		const UI::UiBindingDataSource source { m_BindingVersion, &m_BindingRuntime };
		frame.Resolve(m_HasBindingRuntime ? &source : nullptr);
		if (!frame.Bindings.Warnings().empty() && !m_BindingProblemReported)
		{
			m_BindingProblemReported = true;
			const auto& first = frame.Bindings.Warnings().front();
			WLD_CORE_WARN("[ui] binding '{0}' (node '{1}', target '{2}') not resolved: {3}",
				first.Source, first.NodeId, first.Target, first.Message);
		}
	}

	bool UiHost::PreparePage(UI::UiScreen& screen, UI::UiFrameState& frame, const UI::UiSurface& surface)
	{
		ResolveProperties(frame);
		const auto& document = screen.Document();
		UI::UiViewport viewport = UI::ComputeUiViewport(document.Design, document.SafeArea, surface);
		viewport.PhysicalOrigin = m_Origin;
		if (!screen.Layout(viewport))
			return false;
		if (m_WorldSpaceEnabled)
		{
			UI::UiWorldCamera worldCamera = m_WorldCamera;
			// Project NDC into the same coordinate space as the presented page.
			// Host framebuffers may use another scale or a docked sub-viewport.
			worldCamera.ScreenSize = surface.PhysicalSize;
			const UI::UiWorldResult world = UI::ApplyWorldAnchors(screen, viewport, worldCamera, m_WorldResolver);
			if (!world.Warnings.empty() && !m_WorldProblemReported)
			{
				m_WorldProblemReported = true;
				WLD_CORE_WARN("[ui] world-space anchor: {0}", world.Warnings.front());
			}
		}
		return true;
	}

	void UiHost::DrawFrame(Wui::WuiContext& ctx, const Wui::WuiInputState& input)
	{
		const auto now = std::chrono::steady_clock::now();
		const float dt = m_LastPaint.time_since_epoch().count() ? std::chrono::duration<float>(now - m_LastPaint).count() : 0;
		m_LastPaint = now;
		DrawFrame(ctx, input, dt);
	}

	void UiHost::DrawFrame(Wui::WuiContext& ctx, const Wui::WuiInputState& input, float elapsedSeconds)
	{
		const float dt = std::isfinite(elapsedSeconds) ? std::max(0.0f, elapsedSeconds) : 0;
		if (!m_Enabled)
			return;
		if (!m_Presented || m_PresentedRevision != m_Navigator.Revision())
		{
			m_Router.CancelCapture();
			if (m_PresentedRevision != m_Navigator.Revision())
				m_Router.Reset();
		}
		SyncPages();
		const UI::UiSurface surface = m_HasSurface ? m_Surface : UI::UiSurface { input.ViewportSize, 1.0f };
		const std::string panel = m_PanelId.empty() ? m_Screen.Document().Screen : m_PanelId;
		if (m_A11yMode == UiHostAccessibilityMode::OwnChannel)
			Wui::WuiAccessibility::Get().ClearPanel(m_WindowKey, panel);

		const auto* top = m_Navigator.TopInteractivePage();
		const uint64_t interactive = top ? top->Instance : m_MainFrame.Instance;
		m_Presented = false;
		float opacity = 1;
		if (m_Outgoing)
		{
			const auto& vp = m_Outgoing->Viewport();
			m_FadeTime += dt;
			if (!top && !m_ReducedMotion && vp.PhysicalOrigin == m_Origin && vp.PhysicalSize == surface.PhysicalSize)
				opacity = PageOpacity(m_Screen, m_FadeTime);
			if (opacity < 1)
			{
				UI::UiPaintOptions retired;
				retired.RegisterAccessibility = false;
				retired.InteractivePage = false;
				const auto start = ctx.Commands().size();
				UI::UiPainter::Paint(ctx, *m_Outgoing, retired);
				ApplyPageAlpha(ctx, start, 1 - opacity);
			}
			else m_Outgoing.reset();
		}
		const auto paint = [&](UI::UiScreen& screen, UI::UiFrameState& frame, const std::string& page, int layer) {
			if (!PreparePage(screen, frame, surface))
				return;
			UI::UiPaintOptions options;
			options.WindowKey = m_WindowKey;
			options.PanelId = panel;
			options.Page = page;
			options.Layer = layer;
			frame.Motion.Advance(dt);
			options.Motion = &frame.Motion;
			options.ReducedMotion = m_ReducedMotion;
			options.PageInstance = frame.Instance;
			options.InteractivePage = interactive == frame.Instance && opacity > 0;
			options.RegisterAccessibility = true;
			options.Overrides = &frame.Overrides;
			if (options.InteractivePage)
			{
				m_Presented = true;
				m_Router.Refresh(screen, input.MousePos);
				options.HoveredNodeId = m_Router.LastFrame().HitId;
				if (!m_Router.PressCancelled())
					options.PressedNodeId = m_Router.PressedId();
				options.FocusedNodeId = m_Router.FocusedId();
				if (m_Router.IsDragging())
					options.DraggingNodeId = m_Router.DraggingId();
				if (m_Router.IsEditing())
				{
					options.EditingNodeId = m_Router.EditingNodeId();
					options.EditingText = m_Router.EditingText();
					ctx.SetFocus(Wui::HashId(options.EditingNodeId.c_str()));
					ctx.SetTextInputActive(true);
				}
			}
			const auto start = ctx.Commands().size();
			const auto result = UI::UiPainter::Paint(ctx, screen, options);
			ApplyPageAlpha(ctx, start, opacity);
			if (!result.Ok() && !m_PaintProblemReported)
			{
				m_PaintProblemReported = true;
				WLD_CORE_WARN("[ui] {0} node(s) skipped while painting '{1}': {2}", result.SkippedNodes,
					page, result.Errors.empty() ? std::string("(unknown)") : result.Errors.front().Message);
			}
		};

		if (!top)
			paint(m_Screen, m_MainFrame, m_Screen.Document().Screen, 0);
		else
		{
			for (const auto& item : m_Navigator.Layers())
			{
				if (!item.Page)
					continue;
				for (auto& hosted : m_Pages)
					if (hosted.Frame.Instance == item.Page->Instance)
						paint(*hosted.Screen, hosted.Frame, item.Page->Name, static_cast<int>(item.Layer));
			}
		}
		m_PresentedRevision = m_Navigator.Revision();
		// The context now owns text focus until the next BeginFrame.
		Wui::WuiTextFocus::Get().BeginContextFrame(this);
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

	bool UiHost::RebuildPage(UI::UiScreen& screen, UI::UiFrameState& frame,
		const UI::UiDocument& document, std::string& error)
	{
		UI::UiScreen next;
		if (!ValidateNodeTypes(document, &error) || !next.Build(document, &error))
			return false;

		const auto& previous = screen.Document();
		const bool sameDocument = document.FormatVersion == previous.FormatVersion &&
			(document.DocumentKey.empty() ? document.Screen == previous.Screen :
				document.DocumentKey == previous.DocumentKey);
		const auto migrated = [&](std::string_view alias) -> const UI::UiNodeInstance* {
			const auto* old = sameDocument ? screen.Find(alias) : nullptr;
			if (!old || !old->Source || (old->Source->NodeKey.empty() && old->Source->IdWasGenerated))
				return nullptr;
			const auto* replacement = UI::FindUiNodeByKey(next,
				old->Source->NodeKey.empty() ? old->Id : old->Source->NodeKey);
			return replacement && replacement->Type == old->Type ? replacement : nullptr;
		};

		const bool hadInput = frame.Instance == m_Router.PageInstance();
		const auto* focus = hadInput ? migrated(m_Router.FocusedId()) : nullptr;
		const std::string focusId = focus ? focus->Id : std::string();
		std::vector<std::pair<std::string, glm::vec2>> scroll;
		for (const auto& node : screen.Nodes())
		{
			if (!screen.IsScrollContainer(node))
				continue;
			const auto* target = migrated(node.Id);
			if (target && next.IsScrollContainer(*target))
				scroll.emplace_back(target->Id, screen.ScrollOffset(node.Id));
		}
		UI::UiPropertyOverrideTable overrides;
		for (const auto& entry : frame.ScriptOverrides.Entries())
			if (const auto* target = migrated(entry.NodeId))
				overrides.Set(target->Id, entry.Property, entry.Value);

		uint64_t instance = frame.Instance;
		if (!sameDocument)
			instance = &screen == &m_Screen ? UI::UiNavigator::AllocateInstance() : m_Navigator.RenewInstance(instance);
		const auto viewport = screen.Viewport();
		screen = std::move(next);
		frame.Attach(screen, instance);
		frame.ScriptOverrides = std::move(overrides);
		ResolveProperties(frame);
		screen.Layout(viewport);
		for (const auto& [alias, offset] : scroll)
			screen.SetScrollOffset(alias, offset);
		if (hadInput)
		{
			m_Router.Reset();
			if (!focusId.empty())
				m_Router.RestoreFocus(screen, focusId, instance);
		}
		return true;
	}

	bool UiHost::Reload(std::string* error)
	{
		if (!m_Enabled || m_DocumentPath.empty())
		{
			if (error)
				*error = "no UI document is loaded";
			return false;
		}
		SyncPages();
		m_LastReloadError.clear();
		const auto reload = [&](const std::filesystem::path& path, DocumentStamp& stamp,
			UI::UiScreen& screen, UI::UiFrameState& frame) {
			stamp = ReadDocumentStamp(path);
			UI::UiDocument document;
			std::string problem;
			if (!UI::UiDocumentIO::LoadFile(path, document, &problem) ||
				!RebuildPage(screen, frame, document, problem))
			{
				if (m_LastReloadError.empty())
					m_LastReloadError = path.string() + ": " + (problem.empty() ? "reload failed" : problem);
				return false;
			}
			return true;
		};

		// The navigator stores addresses of the hosted screens. Replace their
		// contents in place: no Reset/Push, transition restart or lifecycle callbacks.
		const bool primary = reload(m_DocumentPath, m_DocumentStamp, m_Screen, m_MainFrame);
		bool changed = primary;
		for (auto& hosted : m_Pages)
			if (!hosted.DocumentPath.empty())
				changed |= reload(hosted.DocumentPath, hosted.Stamp, *hosted.Screen, hosted.Frame);
		if (changed)
		{
			m_Presented = false;
			m_Router.CancelCapture();
			m_Commands.Clear();
			Wui::WuiTextFocus::Get().BeginContextFrame(this);
			m_BindingProblemReported = m_PaintProblemReported = m_WorldProblemReported = false;
		}
		if (error)
			*error = m_LastReloadError;
		return primary && m_LastReloadError.empty();
	}

	void UiHost::PollDocumentChanges()
	{
		if (!m_Enabled || m_DocumentPath.empty() || UI::UiPackageOnly())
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

	void UiPlatformInputSampler::SuppressPointer(Wui::WuiInputState& input)
	{
		input.MousePos = { -10000.0f, -10000.0f };
		input.Wheel = 0.0f;
		for (int button = 0; button < 3; ++button)
		{
			input.MouseDown[button] = input.MouseClicked[button] = false;
			input.MouseReleased[button] = input.MouseDoubleClicked[button] = false;
		}
	}

	void UiPlatformInputSampler::SuppressKeyboard(Wui::WuiInputState& input)
	{
		input.KeyPressed.clear();
		input.KeyDown.clear();
		input.KeyRepeated.clear();
		input.TextInput.clear();
		input.Shift = input.Ctrl = input.Alt = input.WantKeyboard = false;
	}

	Wui::WuiInputState UiPlatformInputSampler::Sample(glm::vec2 viewportSize, const std::string& windowKey,
		bool applyScriptedInput, bool suppressDevicePointer)
	{
		Wui::WuiInputState state;
		state.ViewportSize = viewportSize;
		if (!Application::HasInstance())
			return state;

		const auto& window = Application::Get().GetWindow();
		const bool focused = window.IsFocused();
		m_LostFocus = !focused && m_Focused;
		m_Focused = focused;
		const float scale = Wui::UiScale() > 0.0f ? Wui::UiScale() : 1.0f;
		Wui::WuiRhiBackend::PeekMainInput(state, viewportSize / scale, focused);
		if (suppressDevicePointer || !focused)
			SuppressPointer(state);
		if (applyScriptedInput)
			Wui::WuiScriptedInput::Get().Apply(windowKey, state);
		return state;
	}

	void UiHost::CancelInput()
	{
		m_Router.Reset();
		m_Commands.Clear();
		m_ConsumedKeys.clear();
		m_BlockKeyboard = m_BlockPointer = m_BlockWheel = false;
		Wui::WuiTextFocus::Get().BeginContextFrame(this);
	}

	bool UiHost::BlocksGameplayKey(uint32_t key) const
	{
		return m_Enabled && (m_BlockKeyboard || m_Router.IsEditing() || m_Navigator.ModalCount() > 0 ||
			std::find(m_ConsumedKeys.begin(), m_ConsumedKeys.end(), key) != m_ConsumedKeys.end());
	}

	void UiHost::FilterUnderlyingInput(Wui::WuiInputState& input) const
	{
		if (m_BlockPointer)
			UiPlatformInputSampler::SuppressPointer(input);
		else if (m_BlockWheel)
			input.Wheel = 0.0f;
		if (m_BlockKeyboard || m_Router.LastFrame().KeyboardConsumed)
			UiPlatformInputSampler::SuppressKeyboard(input);
	}

	bool UiHost::RouteInput(const Wui::WuiInputState& input)
	{
		if (!m_Enabled)
			return false;

		m_Commands.Clear();
		Wui::WuiTextFocus::Get().BeginContextFrame(this);
		SyncPages();
		const auto* page = m_Navigator.TopInteractivePage();
		const uint64_t instance = page ? page->Instance : m_MainFrame.Instance;
		const bool modal = m_Navigator.TopLayer() != UI::UiLayer::Page;
		const bool hadCapture = m_Router.HasCapture();
		m_BlockPointer = m_BlockWheel = m_BlockKeyboard = modal;
		m_ConsumedKeys.erase(std::remove_if(m_ConsumedKeys.begin(), m_ConsumedKeys.end(), [&](uint32_t key) {
			return std::find(input.KeyDown.begin(), input.KeyDown.end(), key) == input.KeyDown.end();
		}), m_ConsumedKeys.end());

		// Never route a press to an unpresented page, or against geometry from
		// before a surface/stack change. A pending release belongs to the old page.
		if (!m_Presented || m_PresentedRevision != m_Navigator.Revision())
		{
			if (m_PresentedRevision != m_Navigator.Revision())
				m_Router.Reset();
			else
				m_Router.CancelCapture();
			m_BlockPointer |= hadCapture || input.MouseClicked[0] || input.MouseReleased[0];
			return m_BlockPointer;
		}

		UI::UiScreen* screen = &m_Screen;
		UI::UiFrameState* frame = &m_MainFrame;
		if (page)
		{
			const auto found = std::find_if(m_Pages.begin(), m_Pages.end(),
				[instance](const HostedPage& hosted) { return hosted.Frame.Instance == instance; });
			if (found == m_Pages.end())
			{
				m_Router.Reset();
				return modal;
			}
			screen = found->Screen.get();
			frame = &found->Frame;
		}
		ResolveProperties(*frame);
		const bool wasEditing = m_Router.IsEditing();
		m_Router.SetCommandQueue(&m_Commands);
		m_Router.UpdatePage(*screen, input, instance, modal, screen);
		const auto& routed = m_Router.LastFrame();
		m_BlockPointer |= routed.PointerConsumed || !routed.HitId.empty() || m_Router.HasCapture();
		m_BlockWheel |= routed.WheelConsumed;
		m_BlockKeyboard |= wasEditing || m_Router.IsEditing();
		if (m_Router.IsEditing())
			Wui::WuiTextFocus::Get().Set(this, Wui::HashId(m_Router.EditingNodeId().c_str()), m_WindowKey, m_PanelId);
		if (routed.KeyboardConsumed)
		{
			for (uint32_t key : input.KeyPressed)
			{
				if (m_BlockKeyboard || key == Tab || key == Enter || key == KPEnter || key == Space ||
					key == Up || key == Down || key == Left || key == Right)
					if (std::find(m_ConsumedKeys.begin(), m_ConsumedKeys.end(), key) == m_ConsumedKeys.end())
						m_ConsumedKeys.push_back(key);
			}
		}
		return modal || routed.PointerConsumed || routed.WheelConsumed;
	}

	uint64_t UiHost::PageInstance(const UI::UiScreen& screen) const
	{
		if (!m_Enabled)
			return 0;
		if (&screen == &m_Screen)
			return m_MainFrame.Instance;
		for (const auto& hosted : m_Pages)
			if (hosted.Screen.get() == &screen && m_Navigator.FindInstance(hosted.Frame.Instance))
				return hosted.Frame.Instance;
		const auto layers = m_Navigator.Layers();
		for (auto item = layers.rbegin(); item != layers.rend(); ++item)
			if (item->Page && item->Page->Screen == &screen)
				return item->Page->Instance;
		return 0;
	}

	const UI::UiScreen* UiHost::FindPage(uint64_t instance) const
	{
		if (!m_Enabled || !instance)
			return nullptr;
		if (m_MainFrame.Instance == instance)
			return &m_Screen;
		const auto* page = m_Navigator.FindInstance(instance);
		if (!page)
			return nullptr;
		for (const auto& hosted : m_Pages)
			if (hosted.Frame.Instance == instance)
				return hosted.Screen.get();
		return page->Screen;
	}

	UI::UiFrameState* UiHost::FindFrame(uint64_t instance)
	{
		if (instance == m_MainFrame.Instance)
			return &m_MainFrame;
		for (auto& hosted : m_Pages)
			if (hosted.Frame.Instance == instance)
				return &hosted.Frame;
		return nullptr;
	}

	void UiHost::SyncPages()
	{
		const auto layers = m_Navigator.Layers();
		m_Pages.erase(std::remove_if(m_Pages.begin(), m_Pages.end(), [&](const HostedPage& hosted) {
			// A client can re-push an existing hosted screen. Keep that source
			// alive until its last navigator reference has gone away.
			return std::none_of(layers.begin(), layers.end(), [&](const auto& item) {
				return item.Page && (item.Page->Instance == hosted.Frame.Instance ||
					item.Page->Screen == hosted.Screen.get());
			});
		}), m_Pages.end());
		// Public navigator clients can push the same const screen more than once.
		// Each instance gets independent scroll, bindings and property storage.
		for (const auto& item : layers)
		{
			if (!item.Page || !item.Page->Screen || FindFrame(item.Page->Instance))
				continue;
			HostedPage hosted;
			hosted.Layer = item.Layer;
			hosted.Screen = std::make_unique<UI::UiScreen>();
			if (!hosted.Screen->Build(item.Page->Screen->Document()))
				continue;
			hosted.Frame.Attach(*hosted.Screen, item.Page->Instance);
			m_Pages.push_back(std::move(hosted));
		}
	}

	bool UiHost::SetPageProperty(uint64_t instance, std::string_view nodeKey, std::string_view prop,
		std::string_view value)
	{
		if (!m_Enabled || !instance || prop.empty())
			return false;
		SyncPages();
		auto* frame = FindFrame(instance);
		const auto* screen = FindPage(instance);
		const auto* node = screen ? UI::FindUiNodeByKey(*screen, nodeKey) : nullptr;
		if (!frame || !node)
			return false;
		frame->ScriptOverrides.Set(node->Id, std::string(prop), std::string(value));
		return true;
	}

	bool UiHost::GetPageProperty(uint64_t instance, std::string_view nodeKey,
		std::string_view prop, std::string& value) const
	{
		const auto* screen = FindPage(instance);
		const auto* node = screen ? UI::FindUiNodeByKey(*screen, nodeKey) : nullptr;
		if (!node || !node->Source || prop.empty())
			return false;
		const UI::UiFrameState* frame = instance == m_MainFrame.Instance ? &m_MainFrame : nullptr;
		for (const auto& hosted : m_Pages)
			if (hosted.Frame.Instance == instance)
				frame = &hosted.Frame;
		if (const auto* script = frame ? frame->ScriptOverrides.Find(node->Id, prop) : nullptr)
			value = *script;
		else if (const auto* source = node->Source->FindProp(prop))
			value = source->Value;
		else
			return false;
		return true;
	}

	void UiHost::SetProperty(std::string nodeId, std::string prop, std::string value)
	{
		if (m_Enabled && m_Screen.Find(nodeId) && !prop.empty())
			m_MainFrame.ScriptOverrides.Set(std::move(nodeId), std::move(prop), std::move(value));
	}

	std::string UiHost::GetProperty(std::string_view nodeId, std::string_view prop) const
	{
		if (const auto* over = m_MainFrame.ScriptOverrides.Find(nodeId, prop))
			return *over;
		if (const auto* node = m_Screen.Find(nodeId); node && node->Source)
			if (const auto* p = node->Source->FindProp(prop))
				return p->Value;
		return {};
	}

	void UiHost::ClearScriptOverrides()
	{
		m_MainFrame.ScriptOverrides.Clear();
		ResolveProperties(m_MainFrame);
		for (auto& hosted : m_Pages)
		{
			hosted.Frame.ScriptOverrides.Clear();
			ResolveProperties(hosted.Frame);
		}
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
		const auto resolved = FirstUiDocument(candidate);
		if (resolved.empty())
			return fail("no UI document at '" + candidate.string() + "'");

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
		HostedPage hosted;
		hosted.Layer = layer;
		hosted.DocumentPath = resolved;
		hosted.Stamp = ReadDocumentStamp(resolved);
		hosted.Screen = std::move(screen);
		hosted.Frame.Attach(*hosted.Screen, m_Navigator.LayerPages(layer).back().Instance);
		m_Pages.push_back(std::move(hosted));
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
