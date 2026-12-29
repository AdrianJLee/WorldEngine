#include "World/WUI/WuiLocalization.h"
#include "wldpch.h"
#include "WUI/Panels/PhysicsPainterPanel.h"
#include "WUI/Common/AssetReferenceField.h"

#include "World/WUI/WuiWidgets.h"
#include "World/WUI/Widgets/WuiChrome.h"
#include "World/Scene/Components.h"
#include "World/Scene/Hierarchy.h"
#include "World/Command/CommandHistory.h"
#include "World/Level/PhysicsPainter.h"
#include "World/Renderer/Mesh.h"
#include <map>

#include <random>
#include <cmath>
#include <algorithm>
#include <glm/gtc/quaternion.hpp>
#define GLM_ENABLE_EXPERIMENTAL
#include <glm/gtx/quaternion.hpp>

namespace World
{
	namespace
	{
		class PaintStroke final : public IEditorCommand
		{
		public:
			PaintStroke(const Ref<Scene>& scene, std::shared_ptr<CompoundCommand> commands)
				: m_Scene(scene), m_Commands(std::move(commands)) {}
			void Execute() override { if (auto scene = m_Scene.lock()) m_Commands->Redo(); }
			void Undo() override { if (auto scene = m_Scene.lock()) m_Commands->Undo(); }
			std::string_view GetName() const override { return "Physics Brush Stroke"; }
			size_t GetMemorySize() const override { return sizeof(*this) + m_Commands->GetMemorySize(); }

		private:
			std::weak_ptr<Scene> m_Scene;
			std::shared_ptr<CompoundCommand> m_Commands;
		};
	}

	PhysicsPainterPanel::PhysicsPainterPanel() = default;
	PhysicsPainterPanel::PhysicsPainterPanel(PanelHost&) {}

	void PhysicsPainterPanel::OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		if (rect.W <= 16.0f || rect.H <= 16.0f)
			return;
		m_PanelTitle = Wui::Tr("panel.physics_painter.title", "物理画笔与散布");
		const Wui::WuiTheme& theme = host.Theme();
		const float pad = 8.0f;
		const float startX = rect.X + pad;
		const float contentW = std::max(100.0f, rect.W - pad * 2.0f);
		const bool zh = Wui::GetLanguage().rfind("zh", 0) == 0;
		const float scrollHeight = 548.0f;
		if (!Wui::BeginScrollArea(ctx, rect, scrollHeight, m_ScrollY, theme, Wui::HashId("painter.scroll"))) return;
		float curY = rect.Y + 8.0f - m_ScrollY;

		const Wui::WuiRect bannerRect { startX, curY, contentW, 36.0f };
		const Wui::WuiColor bannerBg = s_Active
			? Wui::WuiColor{ 0.12f, 0.32f, 0.18f, 0.95f }
			: Wui::WuiColor{ 0.18f, 0.20f, 0.24f, 0.95f };
		Wui::PanelBackground(ctx, bannerRect, bannerBg, 4.0f);
		Wui::HighlightOutline(ctx, bannerRect, s_Active ? theme.Success : theme.Border, 4.0f, 1.0f);

		const std::string statusTitle = s_Active
			? Wui::Tr("panel.physics_painter.status.active", "[已激活] 点击视口可在地面或网格上投射散布物体")
			: Wui::Tr("panel.physics_painter.status.inactive", "[未激活] 点击右侧按钮开启视口画笔");
		Wui::Label(ctx, { bannerRect.X + 8.0f, bannerRect.Y + 8.0f },
			Wui::EllipsizeMiddleToWidth(ctx, statusTitle, std::max(1.0f, contentW - 124.0f), theme.FontSizeSmall),
			s_Active ? theme.Success : theme.TextMuted, theme.FontSizeSmall);

		const float toggleBtnW = 100.0f;
		const Wui::WuiRect toggleBtnRect { bannerRect.X + bannerRect.W - toggleBtnW - 6.0f, bannerRect.Y + 6.0f, toggleBtnW, 24.0f };
		if (Wui::Button(ctx, Wui::HashId("painter.toggle_btn"), toggleBtnRect,
			s_Active ? Wui::Tr("panel.physics_painter.btn.disable", "停用画笔") : Wui::Tr("panel.physics_painter.btn.enable", "开启画笔"), theme))
		{
			s_Active = !s_Active;
		}
		Wui::Tooltip(ctx, toggleBtnRect, Wui::Tr("panel.physics_painter.btn.toggle_tip", "切换视口地面射线拾取散布画笔状态"));
		curY += 44.0f;

		const float cardPad = 8.0f;
		Wui::Label(ctx, { startX, curY }, Wui::Tr("panel.physics_painter.brush.title", "画笔规格参数"), theme.Accent, theme.FontSizeSmall);
		curY += 20.0f;

		const Wui::WuiRect brushCardRect { startX, curY, contentW, 90.0f };
		Wui::PanelBackground(ctx, brushCardRect, theme.ContentBg, 4.0f);
		Wui::HighlightOutline(ctx, brushCardRect, theme.Border, 4.0f, 1.0f);

		float bY = brushCardRect.Y + cardPad;
		const float labelW = 110.0f;
		const float fieldW = brushCardRect.W - cardPad * 2.0f - labelW - 4.0f;

		Wui::Label(ctx, { brushCardRect.X + cardPad, bY + 3.0f }, Wui::Tr("panel.physics_painter.brush.radius", "画笔半径 (m):"), theme.Text, theme.FontSizeSmall);
		float rad = s_BrushRadius;
		if (Wui::DragFloat(ctx, Wui::HashId("painter.brush_radius"),
			{ brushCardRect.X + cardPad + labelW, bY, fieldW, 22.0f }, rad, 0.2f, 0.5f, 50.0f, theme))
		{
			s_BrushRadius = std::clamp(rad, 0.5f, 50.0f);
		}
		Wui::Tooltip(ctx, { brushCardRect.X + cardPad + labelW, bY, fieldW, 22.0f }, "Ground ring and scatter radius (0.5 ~ 50 m)");
		bY += 26.0f;

		Wui::Label(ctx, { brushCardRect.X + cardPad, bY + 3.0f }, Wui::Tr("panel.physics_painter.brush.count", "单次散布数量:"), theme.Text, theme.FontSizeSmall);
		int64_t dens = s_BrushDensity;
		if (Wui::DragInt(ctx, Wui::HashId("painter.brush_density"),
			{ brushCardRect.X + cardPad + labelW, bY, fieldW, 22.0f }, dens, 1, 30, theme))
		{
			s_BrushDensity = static_cast<int>(std::clamp(dens, int64_t(1), int64_t(30)));
		}
		Wui::Tooltip(ctx, { brushCardRect.X + cardPad + labelW, bY, fieldW, 22.0f }, "Entities spawned per viewport click (1 ~ 30)");
		bY += 26.0f;

		Wui::Label(ctx, { brushCardRect.X + cardPad, bY + 3.0f }, Wui::Tr("panel.physics_painter.brush.slope", "最大着陆坡度 (度):"), theme.Text, theme.FontSizeSmall);
		float slope = s_MaxSlope;
		if (Wui::DragFloat(ctx, Wui::HashId("painter.max_slope"),
			{ brushCardRect.X + cardPad + labelW, bY, fieldW, 22.0f }, slope, 0.5f, 0.0f, 60.0f, theme))
		{
			s_MaxSlope = std::clamp(slope, 0.0f, 60.0f);
		}
		Wui::Tooltip(ctx, { brushCardRect.X + cardPad + labelW, bY, fieldW, 22.0f }, "Maximum landing slope (steeper placements are discarded)");
		curY += brushCardRect.H + 12.0f;

		Wui::Label(ctx, { startX, curY }, Wui::Tr("panel.physics_painter.transform.title", "空间变换随机扰动"), theme.Accent, theme.FontSizeSmall);
		curY += 20.0f;

		const Wui::WuiRect orientCardRect { startX, curY, contentW, 116.0f };
		Wui::PanelBackground(ctx, orientCardRect, theme.ContentBg, 4.0f);
		Wui::HighlightOutline(ctx, orientCardRect, theme.Border, 4.0f, 1.0f);

		float oY = orientCardRect.Y + cardPad;

		bool randYaw = s_RandomYaw;
		if (Wui::Checkbox(ctx, Wui::HashId("painter.rand_yaw"),
			{ orientCardRect.X + cardPad, oY, orientCardRect.W - cardPad * 2.0f, 22.0f },
			Wui::Tr("panel.physics_painter.transform.random_yaw", "随机水平旋转 (0~360° 偏航)"), randYaw, theme))
		{
			s_RandomYaw = randYaw;
		}
		Wui::Tooltip(ctx, { orientCardRect.X + cardPad, oY, orientCardRect.W - cardPad * 2.0f, 22.0f }, "Apply a random rotation around the object local Y axis");
		oY += 26.0f;

		bool alignNorm = s_AlignToNormal;
		if (Wui::Checkbox(ctx, Wui::HashId("painter.align_normal"),
			{ orientCardRect.X + cardPad, oY, orientCardRect.W - cardPad * 2.0f, 22.0f },
			Wui::Tr("panel.physics_painter.transform.align_normal", "自动贴合地表坡度法线"), alignNorm, theme))
		{
			s_AlignToNormal = alignNorm;
		}
		Wui::Tooltip(ctx, { orientCardRect.X + cardPad, oY, orientCardRect.W - cardPad * 2.0f, 22.0f }, "Orient the object so its base aligns with the terrain or slope normal");
		oY += 26.0f;

		Wui::Label(ctx, { orientCardRect.X + cardPad, oY + 2.0f },
			Wui::Tr("panel.physics_painter.transform.scale_range", "统一随机缩放范围 (最小 / 最大):").c_str(),
			theme.Text, theme.FontSizeSmall);
		oY += 22.0f;

		const float scaleFieldW = (orientCardRect.W - cardPad * 2.0f - 6.0f) * 0.5f;
		float scMin = s_ScaleMin;
		float scMax = s_ScaleMax;
		if (Wui::DragFloat(ctx, Wui::HashId("painter.scale_min"),
			{ orientCardRect.X + cardPad, oY, scaleFieldW, 22.0f }, scMin, 0.05f, 0.2f, 5.0f, theme))
		{
			s_ScaleMin = std::clamp(scMin, 0.2f, s_ScaleMax);
		}
		if (Wui::DragFloat(ctx, Wui::HashId("painter.scale_max"),
			{ orientCardRect.X + cardPad + scaleFieldW + 6.0f, oY, scaleFieldW, 22.0f }, scMax, 0.05f, s_ScaleMin, 5.0f, theme))
		{
			s_ScaleMax = std::clamp(scMax, s_ScaleMin, 5.0f);
		}
		Wui::Tooltip(ctx, { orientCardRect.X + cardPad, oY, orientCardRect.W - cardPad * 2.0f, 22.0f },
			Wui::Tr("panel.physics_painter.transform.scale_range_tip", "生成时应用的随机统一缩放范围"));
		curY += orientCardRect.H + 12.0f;

		Wui::Label(ctx, { startX, curY }, Wui::Tr("panel.physics_painter.model.title", "散布预设与模型"), theme.Accent, theme.FontSizeSmall);
		curY += 20.0f;

		const Wui::WuiRect modelCardRect { startX, curY, contentW, 64.0f };
		Wui::PanelBackground(ctx, modelCardRect, theme.ContentBg, 4.0f);
		Wui::HighlightOutline(ctx, modelCardRect, theme.Border, 4.0f, 1.0f);

		const std::vector<std::string> modelOptions = {
			Wui::Tr("panel.physics_painter.model.opt_rock", "白盒岩石"),
			Wui::Tr("panel.physics_painter.model.opt_crate", "白盒木箱"),
			Wui::Tr("panel.physics_painter.model.opt_pillar", "白盒石柱"),
			Wui::Tr("panel.physics_painter.model.opt_custom", "自定义模型资产")
		};

		int modelIdx = s_PresetModelIdx;
		const Wui::WuiRect comboRect { modelCardRect.X + cardPad, modelCardRect.Y + cardPad, modelCardRect.W - cardPad * 2.0f, 22.0f };
		if (Wui::SearchableCombo(ctx, Wui::HashId("painter.model_preset_combo"), comboRect, "",
			modelOptions, modelIdx, theme, "", false) && modelIdx != s_PresetModelIdx)
		{
			s_PresetModelIdx = modelIdx;
		}
		Wui::Tooltip(ctx, comboRect, "Select the prototype geometry or model asset to paint");

		if (s_PresetModelIdx == 3)
		{
			Editor::AssetFieldOptions model;
			model.Extensions = ".wmodel";
			model.Enabled = !host.IsReadOnlyMode();
			model.Owner = "physics-painter/custom-model";
			model.EmptyLabel = Wui::Tr("panel.physics_painter.model.pick_btn", "Choose a model (.wmodel)");
			model.Tooltip = Wui::Tr("panel.physics_painter.model.custom_tip", "Choose a static model for brush scattering.");
			Editor::AssetReferenceField(ctx, Wui::HashId("painter.pick_custom_model"),
				{ modelCardRect.X + cardPad, modelCardRect.Y + cardPad + 28.0f, modelCardRect.W - cardPad * 2.0f, 24.0f },
				Wui::Tr("panel.physics_painter.model.opt_custom", "Custom model"), s_CustomModelPath, model, host);
		}
		curY += modelCardRect.H + 12.0f;

		const auto scene = host.GetActiveScene();
		if (m_BatchScene.lock() != scene)
		{
			m_BatchScene = scene;
			m_SelectedBatch = 0;
			m_ObservedBatch = 0;
		}
		std::map<uint64_t, std::vector<entt::entity>> batches;
		if (scene)
		{
			for (auto [handle, origin] : std::as_const(*scene).GetRegistry().view<PhysicsPaintSourceComponent>().each())
				if (origin.Batch) batches[origin.Batch].push_back(handle);
		}
		if (m_ObservedBatch != s_LastBatch && batches.count(s_LastBatch))
			m_SelectedBatch = m_ObservedBatch = s_LastBatch;
		if (!batches.count(m_SelectedBatch))
			m_SelectedBatch = batches.size() == 1 ? batches.begin()->first : 0;

		std::vector<std::string> names { zh ? "请选择一个批次…" : "Choose a paint batch…" };
		std::vector<uint64_t> ids { 0 };
		int index = 0;
		for (const auto& [batch, handles] : batches)
		{
			if (batch == m_SelectedBatch) index = static_cast<int>(ids.size());
			ids.push_back(batch);
			names.push_back(std::to_string(batch) + " · " + std::to_string(handles.size()) + (zh ? " 个实体" : " entities"));
		}
		Wui::Label(ctx, { startX, curY }, zh ? "按笔触清理 · 仅当前场景" : "Clear a stroke · Current scene only",
			theme.Accent, theme.FontSizeSmall);
		curY += 20.0f;
		if (Wui::Combo(ctx, Wui::HashId("painter.batch"), { startX, curY, contentW, 24.0f }, "", names, index, theme))
			m_SelectedBatch = ids.at(index);
		curY += 28.0f;
		const auto* members = m_SelectedBatch ? &batches.at(m_SelectedBatch) : nullptr;
		if (members)
		{
			const auto text = (zh ? "清理此批次 · " : "Clear this batch · ") + std::to_string(members->size());
			const Wui::WuiRect button { startX, curY, contentW, 24.0f };
			if (Wui::Button(ctx, Wui::HashId("painter.clear_btn"), button, text, theme) && scene
				&& !host.IsReadOnlyMode() && !scene->IsActive())
			{
				auto cleanup = std::make_unique<CompoundCommand>("Clear Physics Brush Batch");
				bool valid = true;
				for (const auto handle : *members)
				{
					Entity entity(scene.get(), handle);
					const auto* children = scene->GetRegistry().try_get<HierarchyChildrenComponent>(handle);
					if ((children && !children->Children.empty()) || !entity.HasComponent<UUIDComponent>())
					{
						valid = false;
						break;
					}
					auto command = std::make_unique<EntityDestroyCommand>(entity);
					if (command->GetSnapshotYaml().empty()) { valid = false; break; }
					cleanup->AddCommand(std::move(command));
				}
				if (valid)
				{
					const auto selected = host.GetSelectedEntity();
					if (selected.IsValid() && selected.GetScene() == scene.get()
						&& std::find(members->begin(), members->end(), static_cast<entt::entity>(selected)) != members->end())
						host.SetSelectedEntity({});
					cleanup->Execute();
					host.PushCommand(std::move(cleanup));
					host.MarkDocumentDirty();
					host.Notify(zh ? "已清理该批次，可撤销。" : "Batch cleared. Undo is available.");
				}
				else host.Notify(zh ? "批次含子层级或无法备份的实体，未清理。" : "Batch has children or cannot be backed up. No changes.");
			}
			Wui::Tooltip(ctx, button, zh ? "仅删除具有此批次标记的实体。Ctrl+Z 可整批恢复。"
				: "Only entities tagged with this batch ID are removed. Ctrl+Z restores them together.");
			curY += 28.0f;
		}
		const std::string assignment = zh ? "旧对象可在属性中添加“物理画笔来源”并分批。"
			: "Assign older objects via Physics Paint Source in Properties.";
		Wui::Label(ctx, { startX, curY }, Wui::EllipsizeMiddleToWidth(ctx, assignment, contentW, theme.FontSizeSmall),
			theme.TextMuted, theme.FontSizeSmall);
		Wui::Tooltip(ctx, { startX, curY, contentW, 20.0f }, assignment);
		Wui::EndScrollArea(ctx);
		if (rect.H < scrollHeight)
			Wui::ScrollBar(ctx, Wui::HashId("painter.scrollbar"), { rect.X + rect.W - 8.0f, rect.Y, 8.0f, rect.H },
				scrollHeight, rect.H, m_ScrollY, theme, false);
	}

	void PhysicsPainterPanel::PaintAt(Scene& scene, const glm::vec3& center, const PhysicsPaintSurface& surface,
		uint64_t batch, std::shared_ptr<CompoundCommand>& stroke, PanelHost& host)
	{
		if (!batch || host.IsReadOnlyMode() || scene.IsActive() || host.GetActiveScene().get() != &scene) return;
		MeshBounds prototype;
		if (s_PresetModelIdx == 3)
		{
			const auto mesh = s_CustomModelPath.empty() ? nullptr : Mesh::LoadWModel(s_CustomModelPath);
			if (!mesh)
			{
				host.Notify(Wui::GetLanguage().rfind("zh", 0) == 0 ? "请选择有效模型资产。" : "Choose a valid model asset.");
				return;
			}
			prototype = mesh->GetBounds();
		}
		static std::mt19937 s_Rng(1337);
		std::uniform_real_distribution<float> dist01(0.0f, 1.0f);
		const auto candidates = PhysicsPainter::ScatterPoints(center, s_BrushRadius,
			static_cast<uint32_t>(s_BrushDensity), 0.0f, s_Rng());
		const float minUp = std::cos(glm::radians(s_MaxSlope));
		std::vector<TerrainRaycastHit> placements;
		for (const auto& candidate : candidates)
		{
			TerrainRaycastHit hit;
			if (surface.Project(candidate, s_BrushRadius, hit) && hit.Normal.y >= minUp)
				placements.push_back(hit);
		}
		if (placements.empty()) return;
		const bool first = !stroke;
		if (first) stroke = std::make_shared<CompoundCommand>("Physics Brush Stroke");
		for (const auto& hit : placements)
		{
			const auto& normal = hit.Normal;
			Entity spawned = Entity::CreateEntity(&scene, "Painted_" + std::to_string(batch)
				+ "_" + std::to_string(stroke->CommandCount() + 1));
			spawned.AddComponent<PhysicsPaintSourceComponent>().Batch = batch;
			auto& xf = spawned.AddComponent<TransformComponent>();

			glm::quat rotation(1.0f, 0.0f, 0.0f, 0.0f);
			if (s_AlignToNormal)
			{
				const glm::vec3 up(0.0f, 1.0f, 0.0f);
				const glm::vec3 norm = glm::normalize(normal);
				if (glm::length(glm::cross(up, norm)) > 1e-4f)
				{
					rotation = glm::rotation(up, norm);
				}
			}

			if (s_RandomYaw)
			{
				const float yaw = dist01(s_Rng) * 6.2831853f;
				const glm::quat yawRot = glm::angleAxis(yaw, glm::vec3(0.0f, 1.0f, 0.0f));
				rotation = rotation * yawRot;
			}
			xf.SetRotationQuat(rotation);

			const float scaleVal = s_ScaleMin + dist01(s_Rng) * (s_ScaleMax - s_ScaleMin);
			xf.SetScale(glm::vec3(scaleVal));

			switch (s_PresetModelIdx)
			{
			case 0:
				{
					auto& wb = spawned.AddComponent<WhiteboxComponent>();
					wb.Shape = static_cast<uint8_t>(WhiteboxComponent::ShapeType::Wedge);
					wb.Dimensions = glm::vec3(1.2f, 0.8f, 1.4f);
					wb.GenerateCollision = 1;
					auto& col = spawned.AddComponent<BoxCollider3DComponent>();
					col.HalfExtents = wb.Dimensions * 0.5f;
				}
				break;
			case 1:
				{
					auto& wb = spawned.AddComponent<WhiteboxComponent>();
					wb.Shape = static_cast<uint8_t>(WhiteboxComponent::ShapeType::Box);
					wb.Dimensions = glm::vec3(1.0f, 1.0f, 1.0f);
					wb.BevelSize = 0.05f;
					wb.GenerateCollision = 1;
					auto& col = spawned.AddComponent<BoxCollider3DComponent>();
					col.HalfExtents = glm::vec3(0.5f);
				}
				break;
			case 2:
				{
					auto& wb = spawned.AddComponent<WhiteboxComponent>();
					wb.Shape = static_cast<uint8_t>(WhiteboxComponent::ShapeType::Cylinder);
					wb.Dimensions = glm::vec3(0.8f, 2.5f, 0.8f);
					wb.Subdivisions = 12;
					wb.GenerateCollision = 1;
					auto& col = spawned.AddComponent<BoxCollider3DComponent>();
					col.HalfExtents = glm::vec3(0.4f, 1.25f, 0.4f);
				}
				break;
			case 3:
				spawned.AddComponent<MeshRendererComponent>().Mesh = AssetRef::FromPath(s_CustomModelPath);
				break;
			}
			if (spawned.HasComponent<BoxCollider3DComponent>())
			{
				const auto& box = spawned.GetComponent<BoxCollider3DComponent>();
				prototype.Min = box.Offset - box.HalfExtents;
				prototype.Max = box.Offset + box.HalfExtents;
			}
			// Rest the scaled lower support plane on the sample instead of burying
			// half the mesh. Transforming the normal accounts for random yaw.
			const auto localNormal = glm::inverse(rotation) * normal;
			const float lift = scaleVal * (glm::dot(glm::abs(localNormal), prototype.GetExtents())
				- glm::dot(localNormal, prototype.GetCenter()));
			const auto offset = s_AlignToNormal ? normal * lift : glm::vec3(0.0f, lift / normal.y, 0.0f);
			xf.SetLocation(hit.Point + offset);
			stroke->AddCommand(std::make_unique<EntityCreateCommand>(spawned));
		}
		s_LastBatch = batch;
		if (first) host.PushCommand(std::make_unique<PaintStroke>(host.GetActiveScene(), stroke));
		host.MarkDocumentDirty();
	}
}
