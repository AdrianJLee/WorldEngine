#include "wldpch.h"
#include "World/UI/UiHost.h"

#include "World/Core/Log.h"
#include "World/Core/Application.h"
#include "World/Core/Input.h"
#include "World/Core/KeyCodes.h"
#include "World/Core/Window.h"
#include "World/Gameplay/Runtime/GameApp.h"
#include "World/Scene/Scene.h"
#include "World/UI/UiDocument.h"
#include "World/UI/UiEntryResolver.h"
#include "World/UI/UiCommandRouter.h"
#include "World/UI/UiNodeRegistry.h"
#include "World/UI/UiPageSource.h"
#include "World/UI/UiPainter.h"
#include "World/UI/UiResources.h"
#include "World/UI/UiResponsive.h"
#include "World/UI/UiTypes.h"
#include "World/UI/UiWorldProjector.h"
#include "World/Utils/Paths.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiRhiBackend.h"
#include "World/WUI/WuiScriptedInput.h"

#include <GLFW/glfw3.h>

#include <algorithm>
#include <atomic>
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

		bool UiFailure(std::string* error, std::string reason)
		{
			if (error) *error = std::move(reason);
			return false;
		}

		size_t PageNodeBytes(const std::vector<UI::UiNode>& nodes)
		{
			size_t bytes = nodes.capacity() * sizeof(UI::UiNode);
			for (const auto& node : nodes)
			{
				bytes += node.Id.capacity() + node.Type.capacity() + node.NodeKey.capacity() +
					node.DisplayName.capacity() + node.World.Target.capacity() + 5;
				bytes += UI::Detail::PropertyBytes(node.Props) + PageNodeBytes(node.Children);
				bytes += node.Bind.capacity() * sizeof(UI::UiBindingDecl) + node.On.capacity() * sizeof(UI::UiCommandDecl);
				for (const auto& field : node.Bind) bytes += field.Target.capacity() + field.Source.capacity() + 2;
				for (const auto& command : node.On) bytes += command.Event.capacity() + command.Command.capacity() + 2;
			}
			return bytes;
		}

		size_t PageBytes(const UI::UiDocument& doc)
		{
			size_t bytes = sizeof(doc) + doc.Screen.capacity() + doc.Theme.capacity() + doc.DocumentKey.capacity() + 3;
			bytes += doc.Parameters.capacity() * sizeof(UI::UiParamDecl);
			for (const auto& p : doc.Parameters) bytes += p.Name.capacity() + p.Type.capacity() + p.Default.capacity() + 3;
			return bytes + UI::Detail::StyleBytes(doc.Styles) + UI::Detail::StyleBytes(doc.Tokens) + PageNodeBytes(doc.Nodes);
		}

		std::shared_ptr<const UI::UiDocument> ReadPageSource(const std::filesystem::path* root,
			const std::filesystem::path& path, std::string* error)
		{
			if (!root || UI::IsUiLayoutModule(path))
			{
				auto doc = std::make_shared<UI::UiDocument>();
				return UI::UiDocumentIO::LoadFile(path, *doc, error) ? doc : nullptr;
			}
			std::vector<uint8_t> bytes;
			if (!UI::ReadUiBytes(path, bytes))
			{
				UiFailure(error, "cannot read UI layout: " + path.u8string());
				return {};
			}
			// UiScreen::Build still validates each document, expands current
			// components and copies the source before applying per-page state.
			static thread_local UI::Detail::PageSourceCache<UI::UiDocument, 4, 256 * 1024> pages;
			if (auto hit = pages.Find(*root, path, bytes)) return hit;
			auto doc = std::make_shared<UI::UiDocument>();
			const std::string_view source(reinterpret_cast<const char*>(bytes.data()), bytes.size());
			if (!UI::UiDocumentIO::Parse(source, *doc, error)) return {};
			pages.Remember(path, std::move(bytes), doc, PageBytes(*doc));
			return doc;
		}

		// Strip only presentational differences. Hierarchy, bindings, actions,
		// parameters, world anchors and unrecognised dependencies must still match.
		UI::UiDocument SimulationContract(UI::UiDocument document)
		{
			const auto presentation = [](const UI::UiProp& prop)
			{
				if (UI::IsUiResponsiveMetadata(prop.Name)) return true;
				static constexpr std::string_view names[] = {
					"text", "label", "align", "fontSize", "bold", "italic", "underline", "lineHeight",
					"color", "bg", "border", "radius", "fillColor", "trackColor", "tint", "knobColor",
					"padding", "gap", "grow", "shrink", "basis", "rowHeight", "cellW", "cellH", "shadowSize", "bevel", "trackHeight",
					"knobSize", "visible", "disabled", "enabled", "durationMs", "curve", "reducedMotion"
				};
				if (std::find(std::begin(names), std::end(names), prop.Name) != std::end(names))
					return true;
				return prop.Name.rfind("bg.", 0) == 0 || prop.Name.rfind("border.", 0) == 0 ||
					prop.Name.rfind("text.", 0) == 0;
			};
			const auto strip = [&](std::vector<UI::UiProp>& props) {
				props.erase(std::remove_if(props.begin(), props.end(), presentation), props.end());
			};
			document.Design = {};
			document.SafeArea = {};
			for (auto& style : document.Styles) strip(style.Props);
			for (auto& token : document.Tokens) strip(token.Props);
			document.ForEachNode([&](UI::UiNode& node, const std::string&) {
				node.Anchor = {};
				node.Layout = {};
				node.DisplayName.clear();
				strip(node.Props);
			});
			return document;
		}

		bool IsDisplayField(const UI::UiNodeInstance& node, const std::string& name, const std::string& value)
		{
			const auto* type = UI::UiNodeRegistry::Find(node.Type);
			if (!node.Source || !type || type->Type == "TextField" ||
				(node.Source->NodeKey.empty() && node.Source->IdWasGenerated) || value.find('\0') != std::string::npos)
				return false;
			if (name == "text" || name == "label")
				return type->Type == "Text" || type->Type == "Label" || type->Type == "Button" ||
					type->Type == "ProgressBar" || type->Type == "Image" || type->Type == "Slider";
			if (name == "disabled" || name == "visible" || name == "enabled" || name == "checked")
				return value == "true" || value == "false" || value == "0" || value == "1";
			if (name == "value" && (type->Type == "ProgressBar" || type->Type == "Slider"))
			{
				char* end = nullptr;
				const auto parsed = std::strtof(value.c_str(), &end);
				return end != value.c_str() && !*end && std::isfinite(parsed);
			}
			if (type->Type != "Image" || (name != "texture" && name != "atlas" && name != "sprite"))
				return false;
			if (value.empty()) return true;
			if (value.find_first_of(":\\") != std::string::npos || value.front() == '/' ||
				value.find("..") != std::string::npos || value.find("/./") != std::string::npos)
				return false;
			return name != "sprite" || value.find('/') == std::string::npos;
		}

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
		const auto document = [](const std::filesystem::path& path) {
			return UI::ResolveUiEntry(path.filename().generic_u8string(), {}).Mode == UI::UiEntryMode::Document;
		};
		if (UI::UiResourceExists(candidate))
			return document(candidate) ? candidate : std::filesystem::path {};
		const auto packedHud = [&]() -> std::filesystem::path {
			if (candidate.filename() != "ui") return {};
			std::vector<uint8_t> name;
			if (UI::ReadUiBytes(candidate / ".wui-default", name))
			{
				const auto file = std::filesystem::u8path(std::string(name.begin(), name.end()));
				if (file == file.filename() && document(file)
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
			if (document(entry.path()) && entry.is_regular_file(entryError))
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
		if (m_Simulation)
			Shutdown();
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
		InitializeForLevels(contentRoot);
		if (autoLoadDefault || std::getenv("WLD_UI_DOC"))
		{
			const auto path = ResolveDocumentPath();
			if (!path.empty())
				OpenDocument(path);
		}
	}

	void UiHost::InitializeForLevels(const std::filesystem::path& contentRoot)
	{
		Shutdown();
		s_ActiveUiHost = this;
		m_ContentRoot = std::filesystem::absolute(contentRoot.empty() ? Paths::AssetRoot() : contentRoot).lexically_normal();

		UI::RegisterBuiltinBindingSources(Gameplay::GameApp::TryGet());
	}

	bool UiHost::ActivateLevel(const UI::UiEntryDecision& entry, std::string* error)
	{
		if (error) error->clear();
		if (m_Simulation || s_ActiveUiHost != this)
			return UiFailure(error, "level activation requires the active game host");
		if (entry.Mode == UI::UiEntryMode::Invalid)
			return UiFailure(error, entry.Error);
		if (entry.Mode == UI::UiEntryMode::Document)
		{
			std::filesystem::path logical;
			if (!UI::UiDocumentLogicalPath(m_ContentRoot, std::filesystem::u8path(entry.Target), logical, error))
				return false;
			const auto path = m_ContentRoot / logical;
			// Never substitute a different document with the same basename.
			const auto document = ReadPageSource(&m_ContentRoot, path, error);
			return document && InstallDocument(*document, path, error);
		}
		if (entry.Mode == UI::UiEntryMode::Legacy && std::getenv("WLD_UI_DOC"))
		{
			const auto path = ResolveDocumentPath();
			if (!path.empty()) return OpenDocument(path);
		}
		CloseDocument();
		return true;
	}

	void UiHost::InitializeSimulation(const std::filesystem::path& contentRoot, DraftLoader loader)
	{
		Shutdown();
		m_Simulation = true;
		m_Commands.m_Simulation = true;
		m_DraftLoader = std::move(loader);
		m_ContentRoot = std::filesystem::absolute(contentRoot.empty() ? Paths::AssetRoot() : contentRoot).lexically_normal();
		m_A11yMode = UiHostAccessibilityMode::SharedChannel;
		static std::atomic<uint64_t> nextPanel { 1 };
		m_PanelId = "UiSimulation/" + std::to_string(nextPanel.fetch_add(1, std::memory_order_relaxed));
	}

	void UiHost::SetSimulationWindow(std::string key)
	{
		if (m_Simulation) SetWindowKey(std::move(key));
	}

	void UiHost::SetWindowKey(std::string key)
	{
		if (key.empty() || key == m_WindowKey) return;
		CancelInput();
		Wui::WuiAccessibility::Get().ClearPanel(m_WindowKey, m_PanelId);
		m_WindowKey = std::move(key);
		InvalidatePresentation();
	}

	bool UiHost::SimulationBack(std::string* error)
	{
		if (!m_Simulation || m_SimulationHistory.empty())
			return UiFailure(error, "no previous simulation page");
		auto& previous = m_SimulationHistory.back();
		if (!InstallDocument(previous.Draft, previous.Path, error, &previous))
			return false;
		m_MainFrame.ScriptOverrides = std::move(previous.Overrides);
		m_Presentation = std::move(previous.Presentation);
		PreparePage(m_Screen, m_MainFrame, m_HasSurface ? m_Surface : UI::UiSurface {});
		for (const auto& [id, offset] : previous.Scroll)
			m_Screen.SetScrollOffset(id, offset);
		if (!previous.Focus.empty())
			m_Router.RestoreFocus(m_Screen, previous.Focus, m_MainFrame.Instance);
		m_PresentedRevision = m_Navigator.Revision();
		m_SimulationHistory.pop_back();
		return true;
	}

	bool UiHost::HandleLocalCommand(std::string_view command, std::string* error)
	{
		if (error) error->clear();
		const auto first = command.find_first_not_of(" \r\n\t");
		if (first == std::string_view::npos) return false;
		command = command.substr(first, command.find_last_not_of(" \r\n\t") - first + 1);
		if (!UI::UiCommandRouter::IsLocalCommand(std::string(command))) return false;
		if (command.substr(0, 8) == "ui.open:")
		{
			const auto entry = UI::ResolveUiEntry(command.substr(8), {});
			if (entry.Mode != UI::UiEntryMode::Document)
				UiFailure(error, "ui.open requires a content-relative .wui or .ui.luau path");
			else if (m_Simulation)
			{
				if (!OpenDocument(std::filesystem::u8path(entry.Target)))
					UiFailure(error, m_LastReloadError.empty() ? "cannot open the requested draft" : m_LastReloadError);
			}
			else
			{
				std::filesystem::path logical;
				if (UI::UiDocumentLogicalPath(m_ContentRoot, std::filesystem::u8path(entry.Target), logical, error))
				{
					if (!m_Enabled)
						ActivateLevel(entry, error);
					else if (LoadPageDocument(UI::UiLayer::Page, logical, error))
						CancelInput();
				}
			}
		}
		else if (m_Navigator.Back())
			CancelInput();
		else if (m_Simulation && !m_SimulationHistory.empty())
			SimulationBack(error);
		else if (command == "ui.close")
			CloseDocument();
		else
			UiFailure(error, "no previous UI page");
		return true;
	}

	bool UiHost::OpenDraft(const UI::UiDocument& document, const std::filesystem::path& logicalPath, std::string* error)
	{
		if (!m_Simulation)
			return UiFailure(error, "drafts may only be opened in a simulation");
		std::filesystem::path logical;
		if (!UI::UiDocumentLogicalPath(m_ContentRoot, logicalPath, logical, error))
			return false;
		if (!InstallDocument(document, m_ContentRoot / logical, error))
			return false;
		m_SimulationHistory.clear();
		return true;
	}

	bool UiHost::OpenDocument(const std::filesystem::path& path)
	{
		if (m_Simulation)
		{
			std::filesystem::path logical;
			UI::UiDocument document;
			m_LastReloadError.clear();
			if (!UI::UiDocumentLogicalPath(m_ContentRoot, path, logical, &m_LastReloadError))
				return false;
			const bool loaded = m_DraftLoader ? m_DraftLoader(logical, document, m_LastReloadError) :
				UI::UiDocumentIO::LoadFile(m_ContentRoot / logical, document, &m_LastReloadError);
			if (!loaded) return false;
			const bool savePrevious = m_Enabled && m_SimulationDraft != nullptr;
			SimulationPage previous;
			if (savePrevious)
			{
				previous.Path = std::filesystem::u8path(m_DocumentPath);
				previous.Draft = *m_SimulationDraft;
				previous.Contract = *m_SimulationContract;
				previous.Behavior = m_MainBehavior->SaveState();
				previous.Overrides = m_MainFrame.ScriptOverrides;
				previous.Presentation = m_Presentation;
				previous.Focus = m_Router.FocusedId();
				for (const auto& node : m_Screen.Nodes())
					if (m_Screen.IsScrollContainer(node))
						previous.Scroll.emplace_back(node.Id, m_Screen.ScrollOffset(node.Id));
			}
			if (!InstallDocument(document, m_ContentRoot / logical, &m_LastReloadError))
				return false;
			if (savePrevious) m_SimulationHistory.push_back(std::move(previous));
			return true;
		}
		std::filesystem::path documentPath = path;
		if (documentPath.is_relative())
			documentPath = m_ContentRoot / documentPath;

		std::string error;
		auto document = ReadPageSource(&m_ContentRoot, documentPath, &error);
		if (!document)
		{
			const auto alt = m_ContentRoot / "ui" / path.filename();
			if (UI::UiResourceExists(documentPath) || alt == documentPath ||
				!(document = ReadPageSource(&m_ContentRoot, alt, &error)))
			{
				WLD_CORE_WARN("[ui] cannot load '{0}': {1}", documentPath.string(), error);
				return false;
			}
			documentPath = alt;
		}

		if (!InstallDocument(*document, documentPath, &error))
		{
			WLD_CORE_WARN("[ui] cannot open '{0}': {1}", documentPath.u8string(), error);
			return false;
		}
		return true;
	}

	bool UiHost::BuildForHost(UI::UiScreen& screen, const UI::UiDocument& document,
		PageDependencies& dependencies, std::string* error) const
	{
		const bool watch = !m_Simulation && !UI::UiPackageOnly();
		const auto component = [&](const std::string& source, UI::UiDocument& out, std::string* why) {
			std::filesystem::path logical;
			if (!UI::UiDocumentLogicalPath(m_ContentRoot, std::filesystem::u8path(source), logical, why))
				return false;
			const auto file = m_ContentRoot / logical;
			if (watch) dependencies.Files[file] = ReadDocumentStamp(file);
			std::string diagnostic;
			const bool loaded = m_Simulation && m_DraftLoader ? m_DraftLoader(logical, out, diagnostic) :
				UI::UiDocumentIO::LoadFile(file, out, &diagnostic);
			if (!loaded) return UiFailure(why, source + ": " + (diagnostic.empty() ? "component unavailable" : diagnostic));
			if (m_Simulation) dependencies.Drafts[logical] = out;
			return true;
		};
		if (!screen.Build(document, error, component) || !ValidateNodeTypes(screen.Document(), error))
			return false;
		// Watch prospective scripts before compiling them. Fixing a newly linked
		// module must retry even when the layout itself no longer changes.
		if (watch)
			screen.Document().ForEachNode([&](const UI::UiNode& node, const std::string&) {
				const auto* module = node.FindProp("uiScript");
				if (!module || !UI::IsUiBehaviorPath(module->Value)) return;
				const auto file = m_ContentRoot / std::filesystem::u8path(module->Value);
				if (!dependencies.Files.count(file)) dependencies.Files[file] = ReadDocumentStamp(file);
			});
		return true;
	}

	std::shared_ptr<UI::UiBehavior> UiHost::PrepareBehavior(const UI::UiDocument& document, std::string* error) const
	{
		auto behavior = std::make_shared<UI::UiBehavior>();
		std::string diagnostic;
		if (behavior->Prepare(document, m_ContentRoot, m_BehaviorLoader, diagnostic)) return behavior;
		if (error) *error = diagnostic;
		return {};
	}

	bool UiHost::CheckSimulationDependencies(std::string* error) const
	{
		if (error) error->clear();
		if (!m_Simulation || !m_Enabled || !m_MainBehavior)
			return UiFailure(error, "no running simulation");
		std::string diagnostic;
		if (!m_MainBehavior->CheckDependencies(m_BehaviorLoader, diagnostic))
			return UiFailure(error, diagnostic);
		const auto unchanged = [&](const PageDependencies& dependencies) {
			for (const auto& [logical, source] : dependencies.Drafts)
			{
				UI::UiDocument current;
				std::filesystem::path checked;
				if (!UI::UiDocumentLogicalPath(m_ContentRoot, logical, checked, error)) return false;
				const bool loaded = m_DraftLoader ? m_DraftLoader(checked, current, diagnostic) :
					UI::UiDocumentIO::LoadFile(m_ContentRoot / checked, current, &diagnostic);
				if (!loaded || !UI::UiDocumentsEquivalent(current, source))
					return UiFailure(error, logical.generic_u8string() + ": component changed. Restart simulation to apply");
			}
			return true;
		};
		if (!unchanged(m_MainDependencies)) return false;
		for (const auto& page : m_Pages)
		{
			if (!unchanged(page.Dependencies)) return false;
			if (page.Behavior && !page.Behavior->CheckDependencies(m_BehaviorLoader, diagnostic))
				return UiFailure(error, diagnostic);
		}
		return true;
	}

	bool UiHost::RefreshSimulation(const UI::UiDocument& document, std::string* error)
	{
		if (!m_Simulation || !m_Enabled || !m_SimulationDraft)
			return UiFailure(error, "no running simulation");
		if (!CheckSimulationDependencies(error)) return false;
		UI::UiScreen next;
		PageDependencies dependencies;
		if (!BuildForHost(next, document, dependencies, error))
			return false;
		if (!m_SimulationContract || m_Screen.Count() != next.Count() ||
			!UI::UiDocumentsEquivalent(*m_SimulationContract, SimulationContract(next.Document())))
			return UiFailure(error, "structure, behavior or dependencies changed. Restart simulation to apply");

		UI::UiFrameState candidate;
		candidate.Attach(next, m_MainFrame.Instance);
		candidate.Timeline.KeepPlayback(m_MainFrame.Timeline);
		candidate.ScriptOverrides = m_MainFrame.ScriptOverrides;
		const UI::UiBindingDataSource source { 0, nullptr, true };
		auto display = m_Presentation;
		for (const auto& field : candidate.ScriptOverrides.Entries())
			display.Set(field.NodeId, field.Property, field.Value);
		candidate.Resolve(&source, &display);
		const auto surface = m_HasSurface ? m_Surface : UI::UiSurface { m_Screen.Viewport().PhysicalSize, 1 };
		auto viewport = UI::ComputeUiViewport(next.Document(), surface);
		viewport.PhysicalOrigin += m_Origin;
		if (!next.Layout(viewport))
			return UiFailure(error, "candidate layout failed");
		for (const auto& node : m_Screen.Nodes())
			if (m_Screen.IsScrollContainer(node))
				next.SetScrollOffset(node.Id, m_Screen.ScrollOffset(node.Id));

		// Keep the router attached to the stable address of m_Screen. Await a
		// paint before accepting input for geometry the user has not seen yet.
		bool geometryChanged = viewport.Scale != m_Screen.Viewport().Scale ||
			viewport.TextScale != m_Screen.Viewport().TextScale || viewport.LayoutScale != m_Screen.Viewport().LayoutScale ||
			viewport.PhysicalOrigin != m_Screen.Viewport().PhysicalOrigin;
		for (size_t i = 0; i < next.Count(); ++i)
		{
			const auto& before = m_Screen.Nodes()[i];
			const auto& after = next.Nodes()[i];
			const auto& a = before.Rect;
			const auto& b = after.Rect;
			if (a.X != b.X || a.Y != b.Y || a.W != b.W || a.H != b.H || before.LayoutVisible != after.LayoutVisible ||
				before.HasLayoutClip != after.HasLayoutClip || (after.HasLayoutClip &&
				(before.LayoutClip.X != after.LayoutClip.X || before.LayoutClip.Y != after.LayoutClip.Y ||
				before.LayoutClip.W != after.LayoutClip.W || before.LayoutClip.H != after.LayoutClip.H)) ||
				UI::UiInputRouter::CanFocus(m_Screen, before) != UI::UiInputRouter::CanFocus(next, after))
			{
				geometryChanged = true;
				if (m_Router.IsDragging() && m_Router.DraggingId() == before.Id)
					m_Router.CancelCapture();
			}
		}
		candidate.Motion = std::move(m_MainFrame.Motion);
		m_Screen = std::move(next);
		m_MainDependencies = std::move(dependencies);
		m_MainFrame = std::move(candidate);
		*m_SimulationDraft = document;
		m_ReportedPaintWarnings.clear();
		m_PaintProblemReported = false;
		if (geometryChanged) InvalidatePresentation();
		return true;
	}

	bool UiHost::CapturePresentation(uint64_t instance, UI::UiPresentationSnapshot& out, std::string* error) const
	{
		if (!m_Presented && m_SettlePresentation) m_SettlePresentation();
		const auto* top = m_Navigator.TopInteractivePage();
		const auto visible = top ? top->Instance : m_MainFrame.Instance;
		if (!instance) instance = visible;
		if (m_Simulation || !m_Enabled || !m_Presented || m_PresentedRevision != m_Navigator.Revision() ||
			instance != visible || (!top && !m_MainPresented))
			return UiFailure(error, "select a game page that has finished painting");
		const auto* screen = FindPage(instance);
		const UI::UiFrameState* frame = nullptr;
		std::filesystem::path path;
		if (instance == m_MainFrame.Instance)
		{
			frame = &m_MainFrame;
			path = std::filesystem::u8path(m_DocumentPath);
		}
		else for (const auto& page : m_Pages)
		{
			if (page.Frame.Instance != instance) continue;
			frame = &page.Frame;
			path = page.DocumentPath;
			break;
		}
		if (!frame || !screen || path.empty())
			return UiFailure(error, "the active page has no document identity");
		UI::UiPresentationSnapshot snapshot;
		snapshot.ContentRoot = m_ContentRoot;
		if (!UI::UiDocumentLogicalPath(m_ContentRoot, path, snapshot.Document, error))
			return false;
		const auto& doc = screen->Document();
		snapshot.DocumentKey = doc.DocumentKey;
		snapshot.Screen = doc.Screen;
		snapshot.FormatVersion = doc.FormatVersion;
		snapshot.Fields = m_PaintedFields;
		if (snapshot.Fields.empty())
			return UiFailure(error, "the game page has no capturable display values");
		out = std::move(snapshot);
		return true;
	}

	bool UiHost::ApplyPresentation(const UI::UiPresentationSnapshot& snapshot, std::string* error)
	{
		const auto& doc = m_Screen.Document();
		if (!m_Simulation || !m_Enabled || snapshot.Fields.empty() || snapshot.ContentRoot != m_ContentRoot ||
			snapshot.Document != std::filesystem::u8path(m_DocumentPath).lexically_relative(m_ContentRoot) ||
			snapshot.FormatVersion != doc.FormatVersion || snapshot.DocumentKey != doc.DocumentKey ||
			(doc.DocumentKey.empty() && snapshot.Screen != doc.Screen))
			return UiFailure(error, "capture does not match the project and running document");
		UI::UiPropertyOverrideTable display;
		for (const auto& field : snapshot.Fields)
		{
			const auto* node = UI::FindUiNodeByKey(m_Screen, field.NodeKey);
			if (!node || node->Type != field.NodeType || !IsDisplayField(*node, field.Property, field.Value))
				return UiFailure(error, "incompatible captured field at " + field.NodeKey + "." + field.Property);
			display.Set(node->Id, field.Property, field.Value);
		}
		m_Presentation = std::move(display);
		ResolveProperties(m_MainFrame);
		InvalidatePresentation();
		if (error) error->clear();
		return true;
	}

	void UiHost::ClearPresentation()
	{
		if (!m_Simulation || m_Presentation.Empty()) return;
		m_Presentation.Clear();
		ResolveProperties(m_MainFrame);
		InvalidatePresentation();
	}

	bool UiHost::InstallDocument(const UI::UiDocument& document, const std::filesystem::path& documentPath,
		std::string* error, const SimulationPage* restoring)
	{
		// EndDocument unpublishes the host before notifying outgoing pages.
		// A synchronous exit handler must not install a page into that teardown.
		if (!m_Enabled && m_MainFrame.Instance)
			return UiFailure(error, "cannot open a document while the host is closing");
		UI::UiScreen replacement;
		PageDependencies dependencies;
		{
			const UI::Detail::PageOpenScope open(m_Simulation ? nullptr : &m_ContentRoot);
			if (!BuildForHost(replacement, document, dependencies, error))
				return false;
		}
		auto behavior = PrepareBehavior(replacement.Document(), error);
		if (!behavior) return false;
		auto draft = m_Simulation ? std::make_unique<UI::UiDocument>(document) : nullptr;
		auto contract = m_Simulation ? std::make_unique<UI::UiDocument>(SimulationContract(replacement.Document())) : nullptr;
		if (restoring && (!contract || !UI::UiDocumentsEquivalent(*contract, restoring->Contract) ||
			!behavior->RestoreState(restoring->Behavior)))
			return UiFailure(error, "previous page dependencies changed. Restart simulation to apply");

		if (!m_Presented && m_SettlePresentation) m_SettlePresentation();
		EndDocument(!m_Simulation && m_Presented && !m_ReducedMotion && !m_Navigator.TopInteractivePage() &&
			m_Screen.Document().FormatVersion >= 2 && document.FormatVersion >= 2 &&
			document.DocumentKey != m_Screen.Document().DocumentKey);
		m_Screen = std::move(replacement);
		m_DocumentPath = documentPath.u8string();
		m_SimulationDraft = std::move(draft);
		m_SimulationContract = std::move(contract);
		m_MainDependencies = std::move(dependencies);
		m_MainBehavior = std::move(behavior);
		m_MainFrame.Attach(m_Screen, UI::UiNavigator::AllocateInstance());
		if (!m_MainFrame.Timeline.Diagnostics().empty())
			WLD_CORE_WARN("[ui] {}", m_MainFrame.Timeline.Diagnostics().front());
		m_A11yDumpWritten = false;
		m_Presented = false;
		m_BindingProblemReported = false;
		if (!m_Simulation)
			if (const char* dump = std::getenv("WLD_UI_A11Y_DUMP"); dump && *dump)
				m_A11yDumpPath = dump;

		if (m_A11yMode == UiHostAccessibilityMode::OwnChannel)
			Wui::WuiAccessibility::Get().SetEnabled(true);
		m_Enabled = true;
		if (!m_Simulation)
			m_DocumentStamp = ReadDocumentStamp(documentPath);
		m_LastReloadError.clear();
		if (error) error->clear();

		WLD_CORE_INFO("[ui] game UI opened from '{0}' (screen '{1}', {2} nodes)",
			m_DocumentPath, m_Screen.Document().Screen, m_Screen.Count());

		if (!m_Simulation)
		{
			const auto instance = m_MainFrame.Instance;
			SeedPagesFromEnvironment();
			if (instance != m_MainFrame.Instance)
				return UiFailure(error, "UI document closed or replaced during entry");
		}
		return true;
	}

	void UiHost::CloseDocument()
	{
		EndDocument(false);
		m_SimulationHistory.clear();
	}

	void UiHost::EndDocument(bool fadeOut)
	{
		if (!m_Presented && m_SettlePresentation) m_SettlePresentation();
		m_Outgoing.reset();
		m_FadeTime = 0;
		if (!m_Enabled)
			return;

		if (m_A11yMode == UiHostAccessibilityMode::OwnChannel)
		{
			if (m_Presented && !m_A11yDumpPath.empty())
				WriteAccessibilityDump();
			Wui::WuiAccessibility::Get().SetEnabled(false);
		}
		else
		{
			const std::string panel = m_PanelId.empty() ? m_Screen.Document().Screen : m_PanelId;
			Wui::WuiAccessibility::Get().ClearPanel(m_WindowKey, panel);
		}

		CancelInput();
		m_Enabled = false;
		ClearPages();
		m_SimulationDraft.reset();
		m_SimulationContract.reset();
		m_MainBehavior.reset();
		m_MainDependencies = {};
		m_FailedDependencies.clear();
		m_LastBehaviorError.clear();
		m_ReportedPaintWarnings.clear();
		m_PaintProblemReported = false;
		m_Presentation.Clear();
		m_PaintedFields.clear();
		InvalidatePresentation();
		m_PresentedMount = 0;
		m_PresentedModal = false;
		m_MainFrame = {};
		if (fadeOut) m_Outgoing = std::make_unique<UI::UiScreen>(std::move(m_Screen));
		m_Screen = UI::UiScreen {};
		m_DocumentPath.clear();
		m_A11yDumpPath.clear();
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
		if (m_Simulation)
		{
			m_A11yMode = UiHostAccessibilityMode::OwnChannel;
			m_PanelId.clear();
			m_WindowKey = "main";
		}
		m_DraftLoader = {};
		m_BehaviorLoader = {};
		m_Simulation = m_Commands.m_Simulation = false;
		m_LastPaint = {};
		m_ClockMount = 0;
		m_ClockScene = nullptr;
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

	void UiHost::InvalidatePresentation()
	{
		++*m_PresentationSerial;
		m_Presented = m_MainPresented = false;
		m_Router.CancelCapture();
	}

	void UiHost::SetSurface(const UI::UiSurface& surface)
	{
		if (!m_HasSurface || m_Surface.PhysicalSize != surface.PhysicalSize || m_Surface.DpiScale != surface.DpiScale ||
			m_Surface.TextScale != surface.TextScale || m_Surface.Projection != surface.Projection ||
			m_Surface.DeviceInsets != surface.DeviceInsets || m_Surface.PhysicalOrigin != surface.PhysicalOrigin ||
			m_Surface.LogicalUnits != surface.LogicalUnits || m_Surface.UiScale != surface.UiScale ||
			m_Surface.MinScale != surface.MinScale || m_Surface.MaxScale != surface.MaxScale)
			InvalidatePresentation();
		m_Surface = surface;
		m_HasSurface = true;
	}

	void UiHost::SetOrigin(glm::vec2 origin)
	{
		if (m_Origin != origin)
			InvalidatePresentation();
		m_Origin = origin;
	}

	void UiHost::ClearSurface()
	{
		InvalidatePresentation();
		m_HasSurface = false;
		m_Origin = glm::vec2 { 0.0f, 0.0f };
	}

	void UiHost::ResolveProperties(UI::UiFrameState& frame)
	{
		const UI::UiBindingDataSource source { m_BindingVersion, m_Simulation ? nullptr : &m_BindingRuntime, m_Simulation };
		const auto* display = m_Simulation && &frame == &m_MainFrame && !m_Presentation.Empty()
			? &m_Presentation : nullptr;
		UI::UiPropertyOverrideTable filtered;
		if (display && !frame.ScriptOverrides.Empty())
		{
			for (const auto& field : m_Presentation.Entries())
				if (!frame.ScriptOverrides.Find(field.NodeId, field.Property))
					filtered.Set(field.NodeId, field.Property, field.Value);
			display = filtered.Empty() ? nullptr : &filtered;
		}
		frame.Resolve(m_Simulation || m_HasBindingRuntime ? &source : nullptr, display);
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
		UI::UiViewport viewport = UI::ComputeUiViewport(document, surface);
		viewport.PhysicalOrigin += m_Origin;
		if (!screen.Layout(viewport))
			return false;
		// Only a real responsive reflow should bring keyboard focus back into
		// view. Legacy layouts report every node each frame, including on wheel.
		if (frame.Responsive && screen.LayoutChanges() && m_Router.PageInstance() == frame.Instance &&
			!m_Router.FocusedId().empty())
		{
			const auto* top = m_Navigator.TopInteractivePage();
			const auto* focused = frame.Instance == (top ? top->Instance : m_MainFrame.Instance)
				? screen.Find(m_Router.FocusedId()) : nullptr;
			if (focused && focused->LayoutVisible)
			{
				for (int parent = focused->Parent; parent >= 0;)
				{
					const auto& container = screen.Nodes()[static_cast<size_t>(parent)];
					if (screen.IsScrollContainer(container)) screen.EnsureScrollVisible(container.Id, focused->Id);
					parent = container.Parent;
				}
			}
		}
		if (m_WorldSpaceEnabled && !m_Simulation)
		{
			UI::UiWorldCamera worldCamera = m_WorldCamera;
			// Project NDC into the same coordinate space as the presented page.
			// Host framebuffers may use another scale or a docked sub-viewport.
			worldCamera.ScreenSize = viewport.PhysicalSize;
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
		if (m_ClockMount != ctx.Mount() || m_ClockFrame != ctx.Frame()) m_LastPaint = now;
		float gameSeconds = dt;
		if (!m_Simulation && m_HasBindingRuntime && m_BindingRuntime.Scene)
		{
			const auto& time = m_BindingRuntime.Scene->GetTime();
			gameSeconds = m_ClockScene == m_BindingRuntime.Scene && m_ClockGameFrame == time.FrameCount
				? 0.f : time.DeltaSeconds;
			m_ClockScene = m_BindingRuntime.Scene;
			m_ClockGameFrame = time.FrameCount;
		}
		DrawFrame(ctx, input, dt, gameSeconds);
	}

	void UiHost::DrawFrame(Wui::WuiContext& ctx, const Wui::WuiInputState& input, float elapsedSeconds)
	{
		DrawFrame(ctx, input, elapsedSeconds, elapsedSeconds);
	}

	bool UiHost::ControlTimeline(uint64_t instance, const UI::UiTimelineControl& command)
	{
		if (!m_Enabled || !FindPage(instance)) return false;
		auto* frame = FindFrame(instance);
		return frame && frame->Timeline.Control(command);
	}

	void UiHost::DrawFrame(Wui::WuiContext& ctx, const Wui::WuiInputState& input, float uiSeconds, float gameSeconds)
	{
		if (!m_Enabled)
			return;
		const auto mount = ctx.Mount();
		const bool advance = m_ClockMount != mount || m_ClockFrame != ctx.Frame();
		m_ClockMount = mount;
		m_ClockFrame = ctx.Frame();
		const float dt = advance && std::isfinite(uiSeconds) ? std::max(0.0f, uiSeconds) : 0;
		const float gameDt = advance && std::isfinite(gameSeconds) ? std::max(0.0f, gameSeconds) : 0;
		if (advance) m_FrameElapsed = dt;
		if (m_PresentedMount && m_PresentedMount != mount) CancelInput();
		if ((!m_Presented && advance) || m_PresentedRevision != m_Navigator.Revision())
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
		const uint64_t revision = m_Navigator.Revision();
		const uint64_t serial = ++*m_PresentationSerial;
		bool painted = false, mainPainted = false;
		std::weak_ptr<UI::UiBehavior> timedBehavior;
		m_MainPresented = false;
		const uint64_t interactive = top ? top->Instance : m_MainFrame.Instance;
		m_Presented = false;
		float opacity = 1;
		if (m_Outgoing)
		{
			const auto& vp = m_Outgoing->Viewport();
			m_FadeTime += dt;
			const auto incoming = UI::ComputeUiViewport(m_Screen.Document(), surface);
			if (!top && !m_ReducedMotion && vp.PhysicalOrigin == incoming.PhysicalOrigin + m_Origin &&
				vp.PhysicalSize == incoming.PhysicalSize)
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
		const auto paint = [&](UI::UiScreen& screen, UI::UiFrameState& frame, const std::shared_ptr<UI::UiBehavior>& behavior,
			const std::string& page, int layer) {
			frame.Timeline.Advance(dt, gameDt, m_ReducedMotion);
			const auto* dragging = m_Router.PageInstance() == frame.Instance && m_Router.IsDragging()
				? screen.Find(m_Router.DraggingId()) : nullptr;
			const auto beforeDrag = dragging ? dragging->Rect : Wui::WuiRect {};
			if (!PreparePage(screen, frame, surface))
				return;
			if (dragging && (!dragging->LayoutVisible || beforeDrag.X != dragging->Rect.X ||
				beforeDrag.Y != dragging->Rect.Y || beforeDrag.W != dragging->Rect.W || beforeDrag.H != dragging->Rect.H))
				m_Router.CancelCapture();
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
					const auto focus = m_Simulation ? m_PanelId + "/" + options.EditingNodeId : options.EditingNodeId;
					ctx.SetFocus(Wui::HashId(focus.c_str()));
					ctx.SetTextInputActive(true);
				}
			}
			const auto start = ctx.Commands().size();
			const auto result = UI::UiPainter::Paint(ctx, screen, options);
			if (options.InteractivePage && result.Ok())
			{
				painted = true;
				timedBehavior = behavior;
			}
			if (&frame == &m_MainFrame && result.Ok()) mainPainted = true;
			if (!m_Simulation && options.InteractivePage && result.Ok())
			{
				// RouteInput may resolve the next binding version before the designer
				// requests a capture. Retain only what this paint actually displayed.
				size_t count = 0;
				if (!frame.Overrides.Empty() && !UI::UiPackageOnly())
				{
					const UI::UiNodeInstance* node = nullptr;
					for (const auto& field : frame.Overrides.Entries())
					{
						if (!node || node->Id != field.NodeId) node = screen.Find(field.NodeId);
						if (!node || !IsDisplayField(*node, field.Property, field.Value)) continue;
						if (count == m_PaintedFields.size()) m_PaintedFields.emplace_back();
						auto& painted = m_PaintedFields[count++];
						painted.NodeKey = node->Source->NodeKey.empty() ? node->Id : node->Source->NodeKey;
						painted.NodeType = node->Type;
						painted.Property = field.Property;
						painted.Value = field.Value;
					}
				}
				m_PaintedFields.resize(count);
			}
			ApplyPageAlpha(ctx, start, opacity);
			// Recoverable paint fallbacks leave the page interactive. Keep their
			// diagnostic budget separate from errors that reject a presentation.
			for (const auto& warning : result.Warnings)
			{
				if (m_ReportedPaintWarnings.size() >= 32) break;
				auto key = std::to_string(frame.Instance) + "\n" + warning.Path + "\n" + warning.Message;
				if (std::find(m_ReportedPaintWarnings.begin(), m_ReportedPaintWarnings.end(), key) !=
					m_ReportedPaintWarnings.end()) continue;
				m_ReportedPaintWarnings.push_back(std::move(key));
				WLD_CORE_WARN("[ui] paint warning on '{}' at '{}': {}", page, warning.Path, warning.Message);
			}
			if (!result.Ok() && !m_PaintProblemReported)
			{
				m_PaintProblemReported = true;
				WLD_CORE_WARN("[ui] {0} node(s) skipped while painting '{1}': {2}", result.SkippedNodes,
					page, result.Errors.empty() ? std::string("(unknown)") : result.Errors.front().Message);
			}
		};

		if (!top)
			paint(m_Screen, m_MainFrame, m_MainBehavior, m_Screen.Document().Screen, 0);
		else
		{
			for (const auto& item : m_Navigator.Layers())
			{
				if (!item.Page)
					continue;
				for (auto& hosted : m_Pages)
					if (hosted.Frame.Instance == item.Page->Instance)
						paint(*hosted.Screen, hosted.Frame, hosted.Behavior, item.Page->Name, static_cast<int>(item.Layer));
			}
		}
		// Geometry now belongs to a candidate frame. A rejected submission,
		// inactive tab or superseded receipt must never make it interactive.
		const std::weak_ptr<uint64_t> lifetime = m_PresentationSerial;
		ctx.OnFramePresented([this, lifetime, serial, revision, mount, painted, mainPainted, timedBehavior](bool success) {
			const auto current = lifetime.lock();
			if (!current || *current != serial) return;
			if (!success || !painted || revision != m_Navigator.Revision())
			{
				InvalidatePresentation();
				return;
			}
			m_Presented = true;
			m_MainPresented = mainPainted;
			m_PresentedRevision = revision;
			m_PresentedMount = mount;
			m_PresentedModal = m_Navigator.TopLayer() != UI::UiLayer::Page;
			if (const auto behavior = timedBehavior.lock()) behavior->Advance(m_FrameElapsed);
			EndFrame();
		});
		// The context now owns text focus until the next BeginFrame.
		Wui::WuiTextFocus::Get().BeginContextFrame(this);
	}

	bool UiHost::WriteAccessibilityDump(const std::filesystem::path& path) const
	{
		const std::filesystem::path target = path.empty() ? m_A11yDumpPath : path;
		if (m_Simulation || !m_Enabled || target.empty())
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
		if (!m_Enabled || !m_Presented || m_A11yDumpWritten || m_A11yDumpPath.empty())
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

	void UiHost::CommitPreparedPage(UI::UiScreen& screen, UI::UiFrameState& frame, UI::UiScreen&& next)
	{
		const auto& document = next.Document();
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
	}

	bool UiHost::Reload(std::string* error)
	{
		if (m_Simulation)
			return UiFailure(error, "use RefreshSimulation with the current draft");
		if (!m_Enabled || m_DocumentPath.empty())
		{
			if (error)
				*error = "no UI document is loaded";
			return false;
		}
		SyncPages();
		m_LastReloadError.clear();
		m_FailedDependencies.clear();
		struct Candidate
		{
			UI::UiScreen* Screen = nullptr;
			UI::UiFrameState* Frame = nullptr;
			std::shared_ptr<UI::UiBehavior>* Destination = nullptr;
			PageDependencies* LiveDependencies = nullptr;
			PageDependencies Dependencies;
			UI::UiScreen Replacement;
			std::shared_ptr<UI::UiBehavior> Behavior;
		};
		std::vector<Candidate> pending;
		pending.reserve(m_Pages.size() + 1);
		const auto prepare = [&](const std::filesystem::path& path, DocumentStamp& stamp,
			UI::UiScreen& screen, UI::UiFrameState& frame, std::shared_ptr<UI::UiBehavior>& target,
			PageDependencies& dependencies) {
			stamp = ReadDocumentStamp(path);
			auto& candidate = pending.emplace_back();
			candidate.Screen = &screen;
			candidate.Frame = &frame;
			candidate.Destination = &target;
			candidate.LiveDependencies = &dependencies;
			UI::UiDocument document;
			std::string problem;
			if (!UI::UiDocumentIO::LoadFile(path, document, &problem) ||
				!BuildForHost(candidate.Replacement, document, candidate.Dependencies, &problem) ||
				!(candidate.Behavior = PrepareBehavior(candidate.Replacement.Document(), &problem)))
			{
				m_FailedDependencies = std::move(candidate.Dependencies.Files);
				m_LastReloadError = path.u8string() + ": " + (problem.empty() ? "reload failed" : problem);
				return false;
			}
			return true;
		};

		// Validate the whole stack before replacing any live screen or VM.
		if (!prepare(std::filesystem::u8path(m_DocumentPath), m_DocumentStamp, m_Screen, m_MainFrame,
			m_MainBehavior, m_MainDependencies))
			return UiFailure(error, m_LastReloadError);
		for (auto& hosted : m_Pages)
			if (!hosted.DocumentPath.empty() &&
				!prepare(hosted.DocumentPath, hosted.Stamp, *hosted.Screen, hosted.Frame, hosted.Behavior, hosted.Dependencies))
				return UiFailure(error, m_LastReloadError);
		for (auto& item : pending)
		{
			CommitPreparedPage(*item.Screen, *item.Frame, std::move(item.Replacement));
			*item.Destination = std::move(item.Behavior);
			*item.LiveDependencies = std::move(item.Dependencies);
		}
		InvalidatePresentation();
		m_Commands.Clear();
		m_LastBehaviorError.clear();
		Wui::WuiTextFocus::Get().BeginContextFrame(this);
		m_BindingProblemReported = m_PaintProblemReported = m_WorldProblemReported = false;
		m_ReportedPaintWarnings.clear();
		if (error) error->clear();
		return true;
	}

	void UiHost::PollDocumentChanges()
	{
		if (m_Simulation || !m_Enabled || m_DocumentPath.empty() || UI::UiPackageOnly())
			return;

		bool dirty = false;
		const auto observe = [&](const std::filesystem::path& path, DocumentStamp& old) {
			const auto stamp = ReadDocumentStamp(path);
			if (stamp.Exists != old.Exists || stamp.Size != old.Size || stamp.Modified != old.Modified)
				dirty = true;
			old = stamp;
		};
		observe(std::filesystem::u8path(m_DocumentPath), m_DocumentStamp);
		for (auto& [path, stamp] : m_MainDependencies.Files) observe(path, stamp);
		for (auto& [path, stamp] : m_FailedDependencies) observe(path, stamp);
		for (auto& hosted : m_Pages)
		{
			if (hosted.Screen == nullptr || hosted.DocumentPath.empty())
				continue;
			observe(hosted.DocumentPath, hosted.Stamp);
			for (auto& [path, stamp] : hosted.Dependencies.Files) observe(path, stamp);
		}
		if (!dirty)
			return;

		std::string error;
		if (!Reload(&error))
			WLD_CORE_WARN("[ui] document reload failed, keeping the previous version: {0}", error);
	}


	float UiHost::PlatformContentScale()
	{
		const auto* target = Input::InputWindow();
		if (!target) return 1.0f;
		void* nativeWindow = target->GetNativeWindow();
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
		input.Events.erase(std::remove_if(input.Events.begin(), input.Events.end(), [](const auto& event) {
			using Kind = Wui::WuiEventKind;
			return event.Kind == Kind::PointerMove || event.Kind == Kind::PointerDown ||
				event.Kind == Kind::PointerUp || event.Kind == Kind::PointerCancel || event.Kind == Kind::Wheel;
		}), input.Events.end());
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
		input.Events.erase(std::remove_if(input.Events.begin(), input.Events.end(), [](const auto& event) {
			using Kind = Wui::WuiEventKind;
			return event.Kind == Kind::KeyDown || event.Kind == Kind::KeyRepeat ||
				event.Kind == Kind::KeyUp || event.Kind == Kind::Text;
		}), input.Events.end());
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
		if (!focused) SuppressKeyboard(state);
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
		return m_Enabled && (m_BlockKeyboard || m_Router.IsEditing() || m_PresentedModal || m_Navigator.ModalCount() > 0 ||
			std::find(m_ConsumedKeys.begin(), m_ConsumedKeys.end(), key) != m_ConsumedKeys.end());
	}

	void UiHost::FilterUnderlyingInput(Wui::WuiInputState& input) const
	{
		if (m_BlockPointer || m_PresentedModal || m_Navigator.ModalCount())
			UiPlatformInputSampler::SuppressPointer(input);
		else if (m_BlockWheel)
		{
			input.Wheel = 0.0f;
			input.Events.erase(std::remove_if(input.Events.begin(), input.Events.end(), [](const auto& event) {
				return event.Kind == Wui::WuiEventKind::Wheel;
			}), input.Events.end());
		}
		if (m_BlockKeyboard || m_PresentedModal || m_Navigator.ModalCount() || m_Router.LastFrame().KeyboardConsumed)
			UiPlatformInputSampler::SuppressKeyboard(input);
	}

	bool UiHost::CanDeferIdleInput(const Wui::WuiInputState& input) const
	{
		// Only the plain, already mounted main page can be idle. A UI timer
		// can emit a command even on a frame with no device input.
		if (!m_Enabled || m_Simulation || !m_PresentedMount || m_Outgoing || !m_Pages.empty() ||
			m_PresentedModal || m_Navigator.TopInteractivePage() || m_Navigator.ModalCount() ||
			m_PresentedRevision != m_Navigator.Revision() || (m_MainBehavior && m_MainBehavior->HasTimers()) ||
			!m_Commands.Empty() || !m_ConsumedKeys.empty() || m_BlockPointer || m_BlockKeyboard || m_BlockWheel ||
			m_Router.HasCapture() || m_Router.IsEditing() || !m_Router.FocusedId().empty() ||
			!m_Router.LastFrame().HitId.empty() || m_Router.LastFrame().KeyboardConsumed)
			return false;
		if ((input.SourceMount && input.SourceMount != m_PresentedMount) ||
			(m_HasSurface && input.ViewportSize != m_Surface.PhysicalSize) ||
			!input.Events.empty() || input.Wheel != 0 || input.WantKeyboard || input.Ctrl || input.Shift ||
			input.Alt || !input.KeyDown.empty() || !input.KeyPressed.empty() ||
			!input.KeyRepeated.empty() || !input.TextInput.empty())
			return false;
		for (size_t button = 0; button < std::size(input.MouseDown); ++button)
			if (input.MouseDown[button] || input.MouseClicked[button] || input.MouseDoubleClicked[button] ||
				input.MouseReleased[button])
				return false;
		return true;
	}

	bool UiHost::RouteInput(const Wui::WuiInputState& input)
	{
		if (!m_Enabled)
			return false;

		if (!m_Presented && m_SettlePresentation) m_SettlePresentation();
		m_Commands.Clear();
		Wui::WuiTextFocus::Get().BeginContextFrame(this);
		SyncPages();
		const auto* page = m_Navigator.TopInteractivePage();
		const uint64_t instance = page ? page->Instance : m_MainFrame.Instance;
		const bool modal = m_PresentedModal || m_Navigator.TopLayer() != UI::UiLayer::Page;
		const bool hadCapture = m_Router.HasCapture();
		m_BlockPointer = m_BlockWheel = m_BlockKeyboard = modal;
		m_ConsumedKeys.erase(std::remove_if(m_ConsumedKeys.begin(), m_ConsumedKeys.end(), [&](uint32_t key) {
			return std::find(input.KeyDown.begin(), input.KeyDown.end(), key) == input.KeyDown.end();
		}), m_ConsumedKeys.end());
		const bool wrongMount = m_PresentedMount && ((input.SourceMount && input.SourceMount != m_PresentedMount) ||
			std::any_of(input.Events.begin(), input.Events.end(), [&](const auto& event) {
				return event.Mount && event.Mount != m_PresentedMount;
			}));
		if (wrongMount)
		{
			m_Router.Reset();
			m_BlockKeyboard = m_BlockPointer = m_BlockWheel = true;
			return true;
		}

		// Never route a press to an unpresented page, or against geometry from
		// before a surface/stack change. A pending release belongs to the old page.
		if (!m_Presented || m_PresentedRevision != m_Navigator.Revision())
		{
			if (m_PresentedRevision != m_Navigator.Revision())
				m_Router.Reset();
			else
				m_Router.CancelCapture();
			m_BlockPointer |= hadCapture || input.MouseClicked[0] || input.MouseReleased[0] || input.MouseDown[0] ||
				std::any_of(input.Events.begin(), input.Events.end(), [](const auto& event) {
					using Kind = Wui::WuiEventKind;
					return event.Kind == Kind::PointerDown || event.Kind == Kind::PointerUp || event.Kind == Kind::PointerCancel;
				});
			m_BlockKeyboard |= m_Router.IsEditing();
			m_BlockWheel |= input.Wheel != 0 || std::any_of(input.Events.begin(), input.Events.end(),
				[](const auto& event) { return event.Kind == Wui::WuiEventKind::Wheel; });
			return m_BlockPointer || m_BlockWheel;
		}

		UI::UiScreen* screen = &m_Screen;
		UI::UiFrameState* frame = &m_MainFrame;
		auto* behavior = m_MainBehavior.get();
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
			behavior = found->Behavior.get();
		}
		ResolveProperties(*frame);
		const bool wasEditing = m_Router.IsEditing();
		m_Router.SetCommandQueue(&m_Commands);
		m_Router.UpdatePage(*screen, input, instance, modal, screen);
		if (behavior)
		{
			std::string diagnostic;
			const bool activated = !m_Commands.Empty();
			behavior->Process(*screen, *frame, m_Commands, diagnostic);
			if (!diagnostic.empty() && diagnostic != m_LastBehaviorError)
				WLD_CORE_WARN("[ui] {}", diagnostic);
			if (activated || !diagnostic.empty()) m_LastBehaviorError = std::move(diagnostic);
		}
		const auto& routed = m_Router.LastFrame();
		m_BlockPointer |= routed.PointerConsumed || !routed.HitId.empty() || m_Router.HasCapture();
		m_BlockWheel |= routed.WheelConsumed;
		m_BlockKeyboard |= wasEditing || m_Router.IsEditing() || routed.TextConsumed;
		if (m_Router.IsEditing())
		{
			const auto focus = m_Simulation ? m_PanelId + "/" + m_Router.EditingNodeId() : m_Router.EditingNodeId();
			Wui::WuiTextFocus::Get().Set(this, Wui::HashId(focus.c_str()), m_WindowKey, m_PanelId);
		}
		if (routed.KeyboardConsumed)
		{
			const auto claim = [&](uint32_t key) {
				if (m_BlockKeyboard || key == Tab || key == Enter || key == KPEnter || key == Space || key == Escape ||
					key == Up || key == Down || key == Left || key == Right)
					if (std::find(m_ConsumedKeys.begin(), m_ConsumedKeys.end(), key) == m_ConsumedKeys.end())
						m_ConsumedKeys.push_back(key);
			};
			for (uint32_t key : input.KeyPressed) claim(key);
			for (const auto& event : input.Events)
				if (event.Kind == Wui::WuiEventKind::KeyDown || event.Kind == Wui::WuiEventKind::KeyRepeat) claim(event.Code);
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
		if (!m_Navigator.TopInteractivePage())
		{
			m_Pages.clear();
			return;
		}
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
			if (!BuildForHost(*hosted.Screen, item.Page->Screen->Document(), hosted.Dependencies, &m_LastBehaviorError))
				continue;
			hosted.Behavior = PrepareBehavior(hosted.Screen->Document(), &m_LastBehaviorError);
			if (!hosted.Behavior) continue;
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
		if (m_Simulation) return;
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

		std::string loadError;
		const auto* root = m_Simulation ? nullptr : &m_ContentRoot;
		const auto document = ReadPageSource(root, resolved, &loadError);
		if (!document)
			return fail(loadError.empty() ? "cannot read '" + resolved.string() + "'" : loadError);
		auto screen = std::make_unique<UI::UiScreen>();
		std::string buildError;
		PageDependencies dependencies;
		{
			const UI::Detail::PageOpenScope open(root);
			if (!BuildForHost(*screen, *document, dependencies, &buildError))
				return fail(buildError.empty() ? std::string("cannot build UI screen") : buildError);
		}
		auto behavior = PrepareBehavior(screen->Document(), error);
		if (!behavior) return false;

		const UI::UiPage page = UI::MakeUiPage(*screen);
		const bool pushed = layer == UI::UiLayer::Page ? m_Navigator.Push(page)
			: layer == UI::UiLayer::Modal ? m_Navigator.PushModal(page)
			: m_Navigator.PushLayer(layer, page);
		if (!pushed)
			return fail("navigator rejected the page");
		// OnEnter can synchronously close this document, pop the page, or
		// push another one. Never use the new top as the identity of our page.
		const auto layers = m_Navigator.Layers();
		const auto entry = std::find_if(layers.begin(), layers.end(), [&](const UI::UiDrawItem& item) {
			return item.Page && item.Page->Screen == screen.get();
		});
		if (entry == layers.end())
			return fail("page closed or replaced during entry");
		const auto instance = entry->Page->Instance;
		HostedPage hosted;
		hosted.Layer = entry->Layer;
		hosted.DocumentPath = resolved;
		hosted.Dependencies = std::move(dependencies);
		hosted.Behavior = std::move(behavior);
		hosted.Stamp = ReadDocumentStamp(resolved);
		hosted.Screen = std::move(screen);
		hosted.Frame.Attach(*hosted.Screen, instance);
		// SetPageProperty from OnEnter may already have materialized a
		// temporary copy via SyncPages. Retain its writes and one frame only.
		const auto existing = std::find_if(m_Pages.begin(), m_Pages.end(), [instance](const HostedPage& item) {
			return item.Frame.Instance == instance;
		});
		if (existing != m_Pages.end())
		{
			hosted.Frame.ScriptOverrides = std::move(existing->Frame.ScriptOverrides);
			*existing = std::move(hosted);
		}
		else
			m_Pages.push_back(std::move(hosted));
		WLD_CORE_INFO("[ui] page loaded from '{0}' (screen '{1}', layer {2}, {3} nodes)",
			resolved.string(), page.Name, UI::UiLayerName(entry->Layer), page.Screen->Count());
		return true;
	}

	void UiHost::SeedPagesFromEnvironment()
	{
		if (!m_Enabled)
			return;

		const auto seed = [this, instance = m_MainFrame.Instance](const char* variable, UI::UiLayer layer) {
			const char* raw = std::getenv(variable);
			if (raw == nullptr || raw[0] == '\0')
				return;
			const std::string value(raw);
			std::size_t start = 0;
			while (instance == m_MainFrame.Instance)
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
