#include "World/WUI/WuiLocalization.h"
#include "wldpch.h"
#include "WUI/Panels/PhysicsPainterPanel.h"
#include "WUI/Common/AssetReferenceField.h"

#include "World/WUI/WuiWidgets.h"
#include "World/WUI/Widgets/WuiChrome.h"
#include "World/Scene/Components.h"
#include "World/Scene/Hierarchy.h"
#include "World/Command/CommandHistory.h"

#include <random>
#include <cmath>
#include <algorithm>
#include <glm/gtc/quaternion.hpp>
#define GLM_ENABLE_EXPERIMENTAL
#include <glm/gtx/quaternion.hpp>

namespace World
{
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
		float curY = rect.Y + 6.0f;

		const Wui::WuiRect bannerRect { startX, curY, contentW, 36.0f };
		const Wui::WuiColor bannerBg = s_Active
			? Wui::WuiColor{ 0.12f, 0.32f, 0.18f, 0.95f }
			: Wui::WuiColor{ 0.18f, 0.20f, 0.24f, 0.95f };
		Wui::PanelBackground(ctx, bannerRect, bannerBg, 4.0f);
		Wui::HighlightOutline(ctx, bannerRect, s_Active ? theme.Success : theme.Border, 4.0f, 1.0f);

		const std::string statusTitle = s_Active
			? Wui::Tr("panel.physics_painter.status.active", "[已激活] 点击视口可在地面或网格上投射散布物体")
			: Wui::Tr("panel.physics_painter.status.inactive", "[未激活] 点击右侧按钮开启视口画笔");
		Wui::Label(ctx, { bannerRect.X + 10.0f, bannerRect.Y + 10.0f }, statusTitle,
			s_Active ? theme.Success : theme.TextMuted, 13.0f);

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

		char statBuf[128];
		std::snprintf(statBuf, sizeof(statBuf), "%s: %zu", Wui::Tr("panel.physics_painter.stat.painted", "本次会话已散布实体").c_str(), s_TotalPaintedCount);
		Wui::Label(ctx, { startX, curY + 2.0f }, statBuf, theme.TextMuted, theme.FontSizeSmall);

		const float clearBtnW = 120.0f;
		const Wui::WuiRect clearBtnRect { startX + contentW - clearBtnW, curY, clearBtnW, 22.0f };
		if (Wui::Button(ctx, Wui::HashId("painter.clear_btn"), clearBtnRect, Wui::Tr("panel.physics_painter.btn.clear", "清空全部已画物体"), theme))
		{
			Ref<Scene> sc = host.GetActiveScene();
			if (sc)
			{
				sc->DeferStructuralChange([](Scene& s) {
					std::vector<Entity> toDestroy;
					for (const auto h : s.GetRegistry().view<TagComponent>())
					{
						Entity e(&s, h);
						if (StringPool::Get().NameOf(e.GetComponent<TagComponent>().Tag).find("Painted_") == 0)
							toDestroy.push_back(e);
					}
					for (auto& e : toDestroy)
						s.DestroyEntity(e);
				});
				s_TotalPaintedCount = 0;
				host.Notify("Cleared all scattered objects");
				host.MarkDocumentDirty();
			}
		}
		Wui::Tooltip(ctx, clearBtnRect, "Painted_");
	}

	void PhysicsPainterPanel::PaintAt(Scene& scene, const glm::vec3& center, const glm::vec3& normal, PanelHost& host)
	{
		if (s_BrushDensity <= 0)
			return;

		const float cosSlope = std::clamp(glm::dot(glm::normalize(normal), glm::vec3(0.0f, 1.0f, 0.0f)), -1.0f, 1.0f);
		const float slopeDeg = std::acos(cosSlope) * 57.2957795f;
		if (slopeDeg > s_MaxSlope)
			return;

		static std::mt19937 s_Rng(1337);
		std::uniform_real_distribution<float> dist01(0.0f, 1.0f);

		scene.DeferStructuralChange([center, normal, &host, dist01](Scene& s) mutable {
			for (int i = 0; i < s_BrushDensity; ++i)
			{
				const float r = s_BrushRadius * std::sqrt(dist01(s_Rng));
				const float theta = dist01(s_Rng) * 6.2831853f;
				const glm::vec3 localOffset(r * std::cos(theta), 0.0f, r * std::sin(theta));
				const glm::vec3 spawnPos = center + localOffset;

				Entity spawned = Entity::CreateEntity(&s, "Painted_" + std::to_string(s_TotalPaintedCount++));
				auto& xf = spawned.AddComponent<TransformComponent>();
				xf.SetLocation(spawnPos);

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
					{
						if (!s_CustomModelPath.empty())
						{
							auto& mr = spawned.AddComponent<MeshRendererComponent>();
							mr.Mesh = AssetRef{ StringPool::Get().InternPath(s_CustomModelPath), AssetId{} };
						}
						else
						{
							auto& wb = spawned.AddComponent<WhiteboxComponent>();
							wb.Shape = static_cast<uint8_t>(WhiteboxComponent::ShapeType::Box);
							wb.Dimensions = glm::vec3(1.0f);
						}
					}
					break;
				}
			}
			host.MarkDocumentDirty();
		});
	}
}
