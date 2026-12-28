#include "wldpch.h"
#include "WUI/Panels/UiDesignerPanel.h"
#include "World/WUI/WuiLocalization.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiWidgets.h"
#include <fstream>

namespace World
{
	void UiDesignerPanel::StartSimulation(PanelHost& host)
	{
		CommitNodeEdit();
		SyncSession();
		if (!m_Session || !m_Session->Valid() || m_Session->HasConflicts())
		{
			m_Status = Wui::Tr("panel.ui_designer.sim.invalid", "Resolve invalid fields or conflicts before starting a simulation.");
			if (m_Simulation) m_Simulation->Error = m_Status;
			return;
		}

		auto next = std::make_unique<Simulation>();
		const auto root = ContentRoot();
		next->Host.InitializeSimulation(root, [root](const auto& logical, UI::UiDocument& doc, std::string& error) {
			auto source = UiDocumentSession::Open(root / logical, &error);
			if (!source || !source->Refresh(&error) || !source->Valid() || source->HasConflicts())
			{
				if (error.empty()) error = Wui::Tr("panel.ui_designer.sim.invalid", "Resolve invalid fields or conflicts before starting a simulation.");
				return false;
			}
			doc = source->Document();
			return true;
		});
		// UiHost validates the logical path and resolved project boundary before
		// calling this loader. The shell owns the panel, including while undocked.
		next->Host.SetBehaviorLoader([root, &host](const auto& logical, std::string& bytes, std::string& diagnostic) {
			const auto path = root / logical;
			if (host.ReadUiScriptDraft(path, bytes, diagnostic)) return diagnostic.empty();
			std::ifstream file(path, std::ios::binary);
			if (file)
			{
				bytes.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
				if (!file.bad()) return true;
			}
			diagnostic = Wui::Tr("panel.script.error.read_failed", "Failed to read script file: ") + logical.generic_u8string();
			return false;
		});
		std::string error;
		if (!next->Host.OpenDraft(m_Session->Document(), m_Session->File(), &error))
		{
			m_Status = error;
			if (m_Simulation) m_Simulation->Error = error;
			return;
		}
		next->Draft = m_Session;
		next->Revision = m_Session->Revision();
		CancelDrag();
		m_Simulation = std::move(next);
		m_SourceDetails = m_ReviewConflicts = false;
		m_SimulationTab = true;
		m_Status = Wui::Tr("panel.ui_designer.sim.local", "Simulation records game requests without sending them.");
	}

	void UiDesignerPanel::UpdateSimulation()
	{
		auto& sim = *m_Simulation;
		if (!sim.Host.Enabled() || !sim.Draft) return;
		const auto now = std::chrono::steady_clock::now();
		const bool poll = now >= sim.NextDependencyCheck;
		if (poll) sim.NextDependencyCheck = now + std::chrono::milliseconds(400);
		if (poll) sim.Draft->Refresh();
		std::string error;
		if (sim.Draft->Revision() == sim.Revision)
		{
			if (!poll) return;
			if (sim.Host.CheckSimulationDependencies(&error))
			{
				if (!sim.RestartRequired) return;
			}
			else
			{
				sim.RestartRequired = true;
				sim.Error = Wui::Tr("panel.ui_designer.sim.stale", "Still running the previous version. Restart to apply structural changes.") + " " + error;
				return;
			}
		}
		sim.Revision = sim.Draft->Revision();
		const bool compatible = sim.Draft->Valid() && !sim.Draft->HasConflicts() &&
			sim.Draft->File() == std::filesystem::u8path(sim.Host.DocumentPath()) &&
			sim.Host.RefreshSimulation(sim.Draft->Document(), &error);
		sim.RestartRequired = !compatible;
		sim.Error = compatible ? std::string() :
			Wui::Tr("panel.ui_designer.sim.stale", "Still running the previous version. Restart to apply structural changes.") + " " + error;
	}

	void UiDesignerPanel::ShowSimulationSource()
	{
		if (!m_Simulation || m_Simulation->Requests.empty()) return;
		const auto request = m_Simulation->Requests.back();
		const auto file = m_Simulation->RequestFile;
		if (file != m_Path && !LoadFrom(file)) return;
		const UI::UiNode* found = nullptr;
		if (request.DocumentKey == m_Document.DocumentKey)
			m_Document.ForEachNode([&](const UI::UiNode& node, const std::string&) {
				if (request.NodeKey.empty() ? node.Id == request.NodeId : node.NodeKey == request.NodeKey) found = &node;
			});
		if (!found)
		{
			m_Status = Wui::Tr("panel.ui_designer.sim.missing", "The original control has changed or was removed.");
			return;
		}
		ClearSelection();
		m_SelectedId = found->Id;
		m_SimulationTab = false;
		if (m_Simulation) { m_Simulation->Host.CancelInput(); m_Simulation->Keyboard = false; m_Simulation->LastPaint = {}; }
		m_PropertyScroll = 0;
		m_Status = request.Event + " / " + request.Command;
	}

	void UiDesignerPanel::RenderSimulation(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		auto& sim = *m_Simulation;
		if (!sim.Host.Enabled()) return;
		Wui::ClipScope clip(ctx, rect);
		const auto extent = PreviewResolution() * CanvasFitScale(rect);
		const Wui::WuiRect box { rect.X + (rect.W - extent.x) * .5f, rect.Y + (rect.H - extent.y) * .5f, extent.x, extent.y };
		Wui::PanelBackground(ctx, box, host.Theme().ContentBg);
		sim.Host.SetSimulationWindow(ctx.WindowKey());
		sim.Host.SetOrigin({box.X, box.Y});
		sim.Host.SetSurface({PreviewResolution(), m_DeviceDpi, m_PreviewTextScale, CanvasFitScale(rect)});
		sim.Host.SetReducedMotion(m_PreviewReducedMotion);
		auto input = ctx.Input();
		// This surface owns the gesture until release. Consuming just the down
		// edge would cancel WUI capture and drop the up edge inside the game UI.
		const auto surfaceId = Wui::HashId("ui_designer.sim.surface");
		ctx.RegisterFocusable(surfaceId, box);
		const auto pointer = ctx.RouteDragTarget(surfaceId, box,
			"simulation-surface", true, sim.Host.PageInstance(sim.Host.Screen()));
		ctx.CopyPointerEvents(pointer.Generation, input);
		const bool inside = ctx.IsHovered(box) && ctx.IsHovered(rect) && !ctx.IsPointerClickConsumed();
		const bool shown = sim.Mount == ctx.Mount() && sim.Presented != 0 && sim.Presented == ctx.PresentedFrame();
		if (!shown || pointer.Cancelled || !host.PanelHasEditingFocus(Id()))
		{
			sim.Host.CancelInput();
			sim.Keyboard = false;
		}
		if (input.MouseClicked[0])
		{
			sim.Keyboard = inside && shown;
			if (sim.Keyboard) ctx.SetFocus(surfaceId);
			if (!inside) sim.Host.CancelInput();
		}
		if (!inside)
		{
			input.MousePos = {-10000, -10000};
			input.Wheel = 0;
			for (int i = 0; i < 3; ++i) input.MouseClicked[i] = input.MouseDoubleClicked[i] = false;
		}
		if (!sim.Keyboard || !shown || ctx.IsTextInputActive()) UiPlatformInputSampler::SuppressKeyboard(input);
		if (!shown || pointer.Cancelled) UiPlatformInputSampler::SuppressPointer(input);
		sim.Host.RouteInput(input);
		if (sim.Host.InputRouter().IsEditing()) ctx.SetTextInputActive(true);
		const auto commands = sim.Host.Commands().Commands();
		sim.Host.ClearCommands();
		for (const auto& command : commands)
		{
			if (command.PageInstance && command.PageInstance != sim.Host.PageInstance(sim.Host.Screen())) continue;
			std::string error;
			if (sim.Host.HandleLocalCommand(command.Command, &error))
			{
				if (!error.empty()) m_Status = error;
				else if (!sim.Host.Enabled())
				{
					m_SimulationTab = false;
					m_Simulation.reset();
					return;
				}
				else
				{
					sim.Draft = UiDocumentSession::Open(std::filesystem::u8path(sim.Host.DocumentPath()), &error);
					sim.Revision = 0;
					UpdateSimulation();
					sim.Captured = false;
					m_Status = sim.Host.DocumentPath();
				}
				break;
			}
			// The editor records origin and command only. Do not retain text field
			// values or pass the request to a gameplay VM, event bus or service.
			auto recorded = command;
			recorded.Value.clear();
			if (sim.Requests.size() == 64) sim.Requests.erase(sim.Requests.begin());
			sim.Requests.push_back(std::move(recorded));
			sim.RequestFile = std::filesystem::u8path(sim.Host.DocumentPath());
			m_Status = Wui::Tr("panel.ui_designer.sim.recorded", "Recorded only") + "  " + command.NodeId + " / " + command.Command;
			ctx.RecordOp("simulation", "record", command.NodeId, command.Command);
		}
		Wui::ClipScope surface(ctx, box);
		const auto focus = ctx.Focus();
		const auto now = std::chrono::steady_clock::now();
		const float elapsed = sim.LastPaint.time_since_epoch().count() ? std::chrono::duration<float>(now - sim.LastPaint).count() : 0.0f;
		sim.LastPaint = now;
		auto& access = Wui::WuiAccessibility::Get();
		const auto previousParent = access.SetInputParent(pointer.Generation);
		sim.Host.DrawFrame(ctx, input, elapsed);
		access.SetInputParent(previousParent);
		if (!sim.Host.LastBehaviorError().empty()) m_Status = sim.Host.LastBehaviorError();
		ctx.SetFocus(focus);
		sim.Mount = ctx.Mount();
		sim.Presented = ctx.Frame();
	}
}
