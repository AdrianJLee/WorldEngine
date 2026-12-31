#include "MaterialEditorPanel_Internal.h"
#include "WUI/Shell/EditorShell.h"
#include "World/Renderer/SceneRenderer.h"
#include "World/Renderer/MaterialSlotRuntime.h"

namespace World
{
	bool MaterialEditorPanel::MaterialBinding::operator==(const MaterialBinding& other) const
	{
		return Object == other.Object && ObjectId == other.ObjectId && Skinned == other.Skinned
			&& Model.Path == other.Model.Path && Model.Identity == other.Model.Identity
			&& MeshIndex == other.MeshIndex && Slot == other.Slot && SlotPath == other.SlotPath
			&& ExplicitSlot == other.ExplicitSlot && Base.Path == other.Base.Path && Base.Identity == other.Base.Identity;
	}

	MaterialEditorPanel::MaterialBinding MaterialEditorPanel::RendererBinding(Entity object, bool skinned)
	{
		MaterialBinding binding;
		if (!object.IsValid() || object.GetScene()->IsPendingDestroy(object) || !object.HasComponent<UUIDComponent>())
			return binding;
		const auto read = [&](const auto& renderer)
		{
			binding.Object = object;
			binding.ObjectId = static_cast<uint64_t>(object.GetComponent<UUIDComponent>().ID);
			binding.Skinned = skinned;
			binding.Model = renderer.Mesh;
			binding.MeshIndex = renderer.MeshIndex;
			binding.Base = renderer.Material;
		};
		if (skinned && object.HasComponent<SkinnedMeshRendererComponent>())
			read(object.GetComponent<SkinnedMeshRendererComponent>());
		else if (!skinned && object.HasComponent<MeshRendererComponent>())
			read(object.GetComponent<MeshRendererComponent>());
		return binding;
	}

	MaterialEditorPanel::MaterialBinding MaterialEditorPanel::SlotBinding(const Editor::SlotTarget& target)
	{
		auto binding = RendererBinding(target.Object, target.Skinned);
		if (!binding.Object.IsValid()) return binding;
		binding.Slot = target.Slot;
		if (target.Slot >= 0 && size_t(target.Slot) < target.Slots.size())
			binding.SlotPath = StringPool::Get().InternPath(target.Slots[target.Slot]);
		// Mirror ResolveSlotMaterial: a slot assignment takes precedence over
		// the whole renderer. A patch without a material still inherits.
		const auto* record = FindMaterialSlot(target.Object, target.Skinned, target.MeshIndex,
			target.Slot, target.ModelPath, target.Slots);
		if (record && !record->MaterialPath.empty())
		{
			binding.ExplicitSlot = true;
			binding.Base = { StringPool::Get().InternPath(record->MaterialPath), record->MaterialId };
		}
		return binding;
	}

	bool MaterialEditorPanel::CheckAssignmentBinding(Entity selected, bool verify)
	{
		if (!selected.IsValid()) return false;
		const auto current = RendererBinding(selected, selected.HasComponent<SkinnedMeshRendererComponent>());
		if (!verify) m_AssignmentBinding = current;
		return current.Object.IsValid() && current == m_AssignmentBinding;
	}

	bool MaterialEditorPanel::SyncLocalBinding(PanelHost& host)
	{
		const auto binding = SlotBinding(m_LocalTarget);
		const bool changed = m_LocalBinding.Object != Entity{} && !(binding == m_LocalBinding);
		m_LocalBinding = binding;
		if (changed && m_LevelPreview)
		{
			if (auto* shell = dynamic_cast<EditorShell*>(&host)) shell->ReleaseMaterialPreview(m_PanelId);
			EndScenePreview();
		}
		return changed;
	}

	bool MaterialEditorPanel::LevelBindingValid(PanelHost& host) const
	{
		return m_LevelPreview && !host.IsReadOnlyMode() && PreviewMaterial() && m_LevelTarget.Valid(host)
			&& SlotBinding(m_LevelTarget) == m_LevelBinding;
	}

	bool MaterialEditorPanel::FinishScenePreviewFrame(PanelHost& host, bool viewportVisible)
	{
		// The start action may run after this frame's image pass. From the
		// next frame on a docked trial needs a successfully submitted image.
		const bool visible = m_LevelFloating ? viewportVisible : m_LevelStarting || m_LevelResultDrawn;
		m_LevelStarting = m_LevelResultDrawn = false;
		return visible && LevelBindingValid(host);
	}

	void MaterialEditorPanel::CloseLevelMenu(Wui::WuiContext& ctx)
	{
		if (m_LevelMenu) ctx.ClosePopup(m_LevelMenu);
		m_LevelMenu = 0;
		m_LevelOptions.clear();
	}

	void MaterialEditorPanel::ReleaseLevelPreview()
	{
		// The private scene renderer owns command buffers and attachments for
		// every frame slot. Deleting a target can end the trial one frame after
		// submission. Drain that work before unregistering or destroying its view.
		if (m_LevelView && Renderer::GetDevice())
			Renderer::WaitForGpu();
		if (m_LevelTexture && m_LevelTextureGeneration == Wui::WuiTextureRegistry::Get().Generation())
			Wui::WuiTextureRegistry::Get().Update(m_LevelTexture, {});
		m_LevelTexture = 0;
		if (m_LevelView) m_LevelView->Shutdown();
		m_LevelView.reset();
	}

	void MaterialEditorPanel::EndScenePreview()
	{
		m_LevelPreview = m_LevelFloating = false;
		m_LevelStarting = m_LevelResultDrawn = false;
		m_LevelTarget = {};
		m_LevelBinding = {};
		ReleaseLevelPreview();
	}

	void MaterialEditorPanel::FocusLevelTarget()
	{
		auto e = m_LevelTarget.Object;
		if (!e.IsValid()) return;
		glm::mat4 world(1);
		if (e.HasComponent<WorldTransformComponent>()) world = e.GetComponent<WorldTransformComponent>().Matrix;
		else if (e.HasComponent<TransformComponent>()) world = e.GetComponent<TransformComponent>().GetLocalMatrix();
		glm::vec3 center {};
		float radius = 1.f;
		if (!m_LevelTarget.ModelPath.empty())
		{
			if (auto mesh = Mesh::LoadWModel(m_LevelTarget.ModelPath))
			{
				MeshBounds bounds = mesh->GetBounds();
				if (size_t(m_LevelTarget.MeshIndex) < mesh->GetMeshes().size())
				{
					const auto& range = mesh->GetMeshes()[m_LevelTarget.MeshIndex];
					bool first = true;
					for (uint32_t i=0; i<range.SubmeshCount && range.FirstSubmesh+i<mesh->GetSubmeshes().size(); ++i)
					{
						const auto& part = mesh->GetSubmeshes()[range.FirstSubmesh+i];
						if (part.MaterialSlot != m_LevelTarget.Slot) continue;
						if (first) bounds = part.Bounds;
						else
						{
							bounds.Min = glm::min(bounds.Min, part.Bounds.Min);
							bounds.Max = glm::max(bounds.Max, part.Bounds.Max);
						}
						first = false;
					}
				}
				center = bounds.GetCenter();
				radius = bounds.GetRadius();
			}
		}
		radius *= std::max({ glm::length(glm::vec3(world[0])),glm::length(glm::vec3(world[1])),glm::length(glm::vec3(world[2])) });
		radius = std::max(.01f, radius);
		m_LevelCamera.Set2DMode(false);
		m_LevelCamera.SetProjection(ViewportProjection::Perspective);
		const float halfFov = std::atan(std::tan(glm::radians(m_LevelCamera.GetFOV() * .5f))
			* std::min(1.f, m_LevelCamera.GetAspectRatio()));
		const float distance = 1.15f * radius / std::max(.01f, std::sin(halfFov));
		m_LevelCamera.SetClipPlanes(std::max(.0001f, radius * .001f), std::max(1000.f, distance+radius*4));
		m_LevelCamera.FocusOn(glm::vec3(world * glm::vec4(center,1)), distance);
	}

	void MaterialEditorPanel::DrawScenePreviewToggle(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		using namespace Wui;
		auto* shell = dynamic_cast<EditorShell*>(&host);
		const auto& theme = host.Theme();
		const auto clipped = ctx.ClippedRect(rect);
		const bool floating = ctx.WindowKey().rfind("float:", 0) == 0;
		if (clipped.W < theme.ControlHeight - theme.PadSmall || clipped.H < theme.ControlHeight - theme.PadSmall)
		{
			CloseLevelMenu(ctx);
			return; // No usable stop button: do not renew ownership.
		}
		NoteFocusOwningRect(rect);
		if (m_LevelPreview && !LevelBindingValid(host))
		{
			if (shell) shell->ReleaseMaterialPreview(m_PanelId);
			EndScenePreview();
			return;
		}
		if (m_LevelPreview)
		{
			const auto stop = Tr("material.level.end","End preview");
			if (!shell || !shell->ClaimMaterialPreview(m_PanelId) ||
				ToolbarCommand(ctx, HashId("material.level.stop"), rect, "stop", stop, stop + "\n" + m_LevelTarget.Label(), theme, true, true))
			{
				if (shell) shell->ReleaseMaterialPreview(m_PanelId);
				EndScenePreview();
				return;
			}
			m_LevelFloating = floating;
			if (m_LevelFloating && m_LevelView) ReleaseLevelPreview();
			return;
		}

		std::vector<Editor::SlotTarget> targets;
		if (IsLocalMaterial()) targets.push_back(m_LocalTarget);
		else if (const auto entity = host.GetSelectedEntity(); entity.IsValid())
		{
			targets = Editor::EnumerateSlots(entity,false);
			auto skin = Editor::EnumerateSlots(entity,true);
			targets.insert(targets.end(),skin.begin(),skin.end());
		}
		const bool hasView = !floating || (shell && shell->IsViewportRendered());
		const bool enabled = shell && hasView && !targets.empty() && !host.IsReadOnlyMode() && PreviewMaterial();
		const auto title = Tr("material.level.preview","In scene");
		const auto tip = !hasView ? Tr("material.level.viewport","Show the main viewport to preview in scene.")
			: host.IsReadOnlyMode() ? Tr("material.level.readonly","Stop Play or Simulate before previewing in scene.")
			: Tr("material.level.tip","Select a mesh and preview this draft on one part without assigning it.");
		// The combo is a live list. Never let an old row select the new occupant
		// of the same index when the selection or a binding changes underneath.
		const auto remember = [&] {
			m_LevelOptions.clear();
			for (const auto& target : targets) m_LevelOptions.push_back(SlotBinding(target));
			m_LevelMenuRevision = host.SceneDocumentRevision();
		};
		const auto stillCurrent = [&] {
			return enabled && m_LevelMenuRevision == host.SceneDocumentRevision()
				&& m_LevelOptions.size() == targets.size()
				&& std::equal(m_LevelOptions.begin(), m_LevelOptions.end(), targets.begin(),
					[](const MaterialBinding& before, const Editor::SlotTarget& now) { return before == SlotBinding(now); });
		};
		if (m_LevelMenu && (!ctx.IsPopupOpen(m_LevelMenu) || !stillCurrent()))
		{
			CloseLevelMenu(ctx);
			return;
		}
		int choice = 0;
		if (enabled && targets.size() > 1)
		{
			std::vector<std::string> labels;
			for (const auto& target : targets) labels.push_back(target.Label());
			choice = -1;
			const auto comboId = HashId(("material.level.select/" + m_PanelId).c_str());
			const bool chosen = Combo(ctx,comboId,rect,title,labels,choice,theme,title);
			if (!m_LevelMenu && ctx.IsPopupOpen(comboId))
			{
				m_LevelMenu = comboId;
				remember();
			}
			const bool valid = chosen && choice >= 0 && size_t(choice) < targets.size() && stillCurrent();
			if (!ctx.IsPopupOpen(comboId)) CloseLevelMenu(ctx);
			if (!valid)
			{
				Tooltip(ctx,rect,tip);
				return;
			}
		}
		else
		{
			if (enabled && ctx.Input().MouseClicked[0] && ctx.IsHovered(rect)) remember();
			const bool start = ToolbarCommand(ctx,HashId("material.level.start"),rect,"scene",title,title + "\n" + tip,theme,enabled);
			const bool valid = enabled && (m_LevelOptions.empty() || stillCurrent());
			if (!ctx.Input().MouseDown[0]) m_LevelOptions.clear();
			if (!start || !valid) return;
		}
		if (!targets[choice].Valid(host)) return;
		if (!shell->ClaimMaterialPreview(m_PanelId))
		{
			host.Notify(Tr("material.level.busy","End the current material preview in the other window first."));
			return;
		}
		m_LevelTarget = targets[choice];
		m_LevelBinding = SlotBinding(m_LevelTarget);
		m_LevelPreview = true;
		m_LevelStarting = true;
		m_LevelFloating = floating;
		m_LevelCamera = shell->MaterialCamera();
		FocusLevelTarget();
	}

	std::unique_ptr<SlotPreviewScope> MaterialEditorPanel::BeginMainPreview(PanelHost& host, SceneRenderer* view)
	{
		if (!m_LevelFloating || !view || !LevelBindingValid(host)) return {};
		return std::make_unique<SlotPreviewScope>(view,m_LevelTarget.Object,m_LevelTarget.Skinned,
			m_LevelTarget.MeshIndex,m_LevelTarget.Slot,PreviewMaterial());
	}

	bool MaterialEditorPanel::DrawLevelPreview(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		using namespace Wui;
		if (m_LevelFloating || !LevelBindingValid(host)) return false;
		const auto& theme = host.Theme();
		const float header = theme.ControlHeight + theme.PadSmall;
		const WuiRect area {rect.X, rect.Y + header, rect.W, rect.H - header};
		const auto visible = ctx.ClippedRect(area);
		if (visible.W < theme.ControlHeight || visible.H < theme.ControlHeight) return false;
		const auto label = Tr("material.level.preview","In scene") + " · " + m_LevelTarget.Label();
		LiteralLabel(ctx, { rect.X, rect.Y, std::max(0.f, rect.W - header - theme.PadSmall), theme.ControlHeight },
			label, theme.TextMuted, theme.FontSizeSmall);
		const auto w = uint32_t(std::max(1.f,std::round(area.W*UiScale())));
		const auto h = uint32_t(std::max(1.f,std::round(area.H*UiScale())));
		const double now = ShaderWallClockSeconds();
		if (!m_LevelView)
		{
			m_LevelView = CreateRef<SceneRenderer>();
			m_LevelView->OnResize(w,h);
			m_LevelView->Init();
			m_LevelCamera.SetViewportSize(w,h);
			FocusLevelTarget();
		}
		else if (w != m_LevelWidth || h != m_LevelHeight) m_LevelResizeAt = now+.09;
		else if (now >= m_LevelResizeAt && (m_LevelView->GetRequestedWidth()!=w || m_LevelView->GetRequestedHeight()!=h))
		{
			m_LevelView->OnResize(w,h);
			m_LevelCamera.SetViewportSize(w,h);
		}
		m_LevelWidth=w;
		m_LevelHeight=h;
		const auto id = HashId("material.level.image");
		const bool allowInput = !HasPanelModal() && !ctx.HasOpenPopup();
		const auto drag = ctx.RouteDragTarget(id,area,"image",allowInput,HashId(m_LevelTarget.Key().c_str()));
		if (drag.Pressed) { m_LevelMouse = drag.PressPosition; ctx.SetFocus(id); }
		if (drag.Held && !drag.Cancelled)
		{
			const auto delta = ctx.Input().MousePos-m_LevelMouse;
			m_LevelCamera.Orbit(delta.x*.35f, -delta.y*.35f);
			m_LevelMouse = ctx.Input().MousePos;
		}
		const bool allowNavigation = allowInput && !ctx.IsTextInputActive() && !WuiTextFocus::Get().BlocksShortcuts();
		if (allowNavigation && ctx.IsHovered(area) && ctx.Input().Wheel)
		{
			m_LevelCamera.SetDistance(m_LevelCamera.GetDistance()*std::pow(.9f,ctx.Input().Wheel));
			ctx.Input().Wheel = 0;
		}
		const auto frameLabel = Tr("material.level.frame","Frame");
		if (ToolbarCommand(ctx,HashId("material.level.frame"),{rect.X+rect.W-header,rect.Y,header,theme.ControlHeight},
				"locate",frameLabel,frameLabel + " (F)",theme,allowInput)
			|| (allowNavigation && (drag.DoubleClicked || (ctx.Focus()==id && ctx.WasKeyPressed(KeyCodes::F)))))
			FocusLevelTarget();
		const auto scene = host.GetActiveScene();
		SlotPreviewScope preview(m_LevelView.get(),m_LevelTarget.Object,m_LevelTarget.Skinned,
			m_LevelTarget.MeshIndex,m_LevelTarget.Slot,PreviewMaterial());
		m_LevelView->SetDeltaSeconds(0.f);
		m_LevelView->BeginScene(scene.get(), {});
		m_LevelView->SubmitScene(Camera(m_LevelCamera.GetProjectionMatrix(false)), glm::inverse(m_LevelCamera.GetViewMatrix()));
		m_LevelView->EndScene();
		const auto color = m_LevelView->GetColorTexture();
		if (!color) return false;
		auto& registry = WuiTextureRegistry::Get();
		if (!m_LevelTexture || m_LevelTextureGeneration != registry.Generation())
		{
			m_LevelTexture = registry.Register(color);
			m_LevelTextureGeneration = registry.Generation();
		}
		else registry.Update(m_LevelTexture,color);
		Icon(ctx, area, m_LevelTexture, {0,1,1,-1}, WuiColor{}, theme);
		NoteFocusOwningRect(area);
		RegisterReadOnlyNode(id,label,m_LevelTarget.Key(),area,Tr("material.level.orbit","Drag to orbit, scroll to zoom, double-click to frame."),"image");
		m_LevelResultDrawn = true;
		return true;
	}
}
