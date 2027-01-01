#include "wldpch.h"
#include "WUI/Common/EditorViewState.h"
#include "WUI/Common/PanelTargets.h"
#include "WUI/Common/AssetReferenceField.h"
#include "WUI/Panels/ParticleEditorPanel.h"
#include "World/WUI/WuiLocalization.h"
#include "WUI/Language/SlangHighlight.h"
#include "World/WUI/WuiCodeEditor.h"
#include "World/Core/Application.h"
#include "WUI/Panels/ViewportPanel.h"
#include "World/WUI/WuiWidgets.h"
#include "World/WUI/Widgets/WuiChrome.h"
#include "World/WUI/Widgets/WuiModal.h"
#include <yaml-cpp/yaml.h>
#include "World/Renderer/Renderer.h"
#include "World/Renderer/ParticleAsset.h"
#include "World/Renderer/VfxModule.h"
#include "World/Renderer/VfxComputeGenerator.h"
#include "World/Renderer/ParticleSystem.h"
#include "World/RHI/Rhi.h"
#include "World/Scene/Components.h"
#include "World/Utils/Paths.h"
#include "World/Core/KeyCodes.h"
#include "World/Core/UUID.h"
#include "World/Utils/PlatformUtils.h"


#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <array>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <iomanip>
#include <cmath>


namespace World
{
	namespace ContentBrowserPanelDetail
	{
		std::filesystem::path MakeUniqueAssetPath(const std::filesystem::path& dir, const std::string& base, const std::string& extension);
	}

	static bool ReadEffect(const std::string& source, ParticleAsset& next)
	{
		try
		{
			ParticleAsset parsed;
			if (!ParticleAssetSerializer::DeserializeFromString(source, parsed)) return false;
			if (parsed.Emitters.empty())
			{
				const auto root = YAML::Load(source);
				if (!root["Emitters"] || !root["Emitters"].IsSequence()) return false;
			}
			for (const auto& emitter : parsed.Emitters)
				if (!std::isfinite(emitter.EmissionRate) || emitter.EmissionRate < 0 ||
					!std::isfinite(emitter.Lifetime) || emitter.Lifetime < 0) return false;
			next = std::move(parsed);
			return true;
		}
		catch (const std::exception&) { return false; }
	}

	static inline std::string VfxTr(std::string_view key, std::string_view fallback)
	{
		return Wui::Tr(std::string("panel.particle_editor.") + std::string(key), fallback);
	}

	static inline std::string VfxFmt(std::string_view key, std::string_view fallback,
		const std::vector<std::pair<std::string_view, std::string_view>>& args)
	{
		return Wui::TrFormat(std::string("panel.particle_editor.") + std::string(key), fallback, args);
	}

	// Flow translated controls in design units. The same rectangles drive both
	// layout reservation and input, even when a label needs another row.
	struct VfxToolRow
	{
		Wui::WuiContext& Context;
		const Wui::WuiTheme& Theme;
		float Left, Right, X, Y, Height;
		VfxToolRow(Wui::WuiContext& ctx, const Wui::WuiTheme& theme, const Wui::WuiRect& rect, float height = 24)
			: Context(ctx), Theme(theme), Left(rect.X + theme.PadSmall), Right(rect.X + rect.W - theme.PadSmall),
			  X(Left), Y(rect.Y + theme.PadSmall), Height(height) {}

		float Remaining() const { return std::max(0.f, Right - X); }
		float Bottom() const { return Y + Height + Theme.PadSmall; }
		float Width(const std::string& label) const
		{
			return std::ceil(Context.MeasureTextWidth(label, Theme.FontSizeTitle)) + 2 * Theme.Pad;
		}
		Wui::WuiRect Next(float desired)
		{
			const float width = std::min(desired, std::max(1.f, Right - Left));
			if (X > Left && Remaining() < width)
			{
				X = Left;
				Y += Height + Theme.PadSmall;
			}
			Wui::WuiRect area { X, Y, width, Height };
			X += width + Theme.PadSmall;
			return area;
		}
		Wui::WuiRect Button(const std::string& label) { return Next(Width(label)); }
	};

	struct VfxHeaderLayout
	{
		std::string Title, New, Save, Undo, Redo, Modules, Visual, Code;
		Wui::WuiRect Caption, NewButton, SaveButton, UndoButton, RedoButton, ModuleButton, VisualButton, CodeButton, Documents, Status;
		float Height = 0;
	};

	static VfxHeaderLayout VfxHeader(Wui::WuiContext& ctx, const Wui::WuiTheme& theme, const Wui::WuiRect& bar, bool feedback)
	{
		VfxHeaderLayout layout;
		layout.Title = VfxTr("title", "Particle Editor");
		layout.New = VfxTr("bar_new", "New");
		layout.Save = VfxTr("bar_save", "Save");
		layout.Undo = VfxTr("bar_undo", "Undo");
		layout.Redo = VfxTr("bar_redo", "Redo");
		layout.Modules = VfxTr("bar_scratch_menu", "Custom Modules");
		layout.Visual = VfxTr("mode_visual", "Viewport and Stack");
		layout.Code = VfxTr("mode_code", "Module Editor");
		VfxToolRow row(ctx, theme, bar);
		layout.Caption = row.Next(std::ceil(ctx.MeasureTextWidth(layout.Title, theme.FontSizeBody)) + theme.Pad);
		layout.NewButton = row.Button(layout.New);
		layout.SaveButton = row.Button(layout.Save + " *");
		layout.Documents = row.Next(200.0f);
		layout.UndoButton = row.Button(layout.Undo);
		layout.RedoButton = row.Button(layout.Redo);
		layout.ModuleButton = row.Next(std::ceil(ctx.MeasureTextWidth(layout.Modules, theme.FontSizeBody)) + 4 * theme.Pad);
		layout.VisualButton = row.Button(layout.Visual);
		layout.CodeButton = row.Button(layout.Code);
		if (feedback) layout.Status = row.Next(row.Remaining() >= 144 ? row.Remaining() : bar.W);
		layout.Height = row.Bottom() - bar.Y;
		return layout;
	}

	static std::string VfxSeconds(float value)
	{
		std::ostringstream text;
		text << std::fixed << std::setprecision(2) << value;
		return text.str();
	}

	static std::string InlineCurveOwner(const std::string& path, const ParticleAsset& asset,
		size_t emitter, size_t module, size_t param)
	{
		std::string owner = path + "/" + std::to_string(emitter);
		if (emitter >= asset.Emitters.size()) return owner;
		const auto& layer = asset.Emitters[emitter];
		owner += "/" + layer.Name;
		if (module >= layer.Modules.size()) return owner;
		const auto& mod = layer.Modules[module];
		owner += "/" + mod.Id;
		if (param < mod.Parameters.size()) owner += "/" + mod.Parameters[param].Name;
		return owner;
	}

	static std::string LocalizeParamName(const std::string& name)
	{
		static const std::unordered_map<std::string, const char*> s_ParamTranslations = {
			{ "ConeAngle", "圆锥半角" },
			{ "ConeRadius", "底面半径" },
			{ "InitialSpeed", "初始速度" },
			{ "SpeedVariance", "速度随机差" },
			{ "SphereRadius", "球体半径" },
			{ "OutwardSpeed", "外向辐射速度" },
			{ "BoxExtents", "盒体半尺寸" },
			{ "Speed", "基础速度" },
			{ "Gravity", "重力加速度" },
			{ "LinearDrag", "空气阻力" },
			{ "NoiseStrength", "扰动强度" },
			{ "NoiseFrequency", "扰动频率" },
			{ "AttractorCenter", "引力中心" },
			{ "AttractorStrength", "引力强度" },
			{ "MinDistance", "奇异点最小距离" },
			{ "VortexAxis", "旋涡轴向" },
			{ "VortexStrength", "旋涡角速度" },
			{ "SpeedDamping", "速度衰减" },
			{ "CustomGain", "增益系数" },
			{ "SpawnRate", "发射速率" },
			{ "MaxParticles", "最大粒子数" },
			{ "SpawnCount", "爆发粒子数" },
			{ "SpawnTime", "触发时刻" },
			{ "Lifetime", "生命周期" },
			{ "SizeStart", "初始尺寸" },
			{ "SizeEnd", "消散尺寸" },
			{ "ColorStart", "初始颜色" },
			{ "ColorEnd", "消散颜色" },
			{ "RotationSpeed", "旋转速度" },
			{ "InitialRotation", "初始角度" },
			{ "UpwardBuoyancy", "向上热浮力" },
			{ "ConeExpansion", "扩散系数" },
			{ "ExpansionSpeed", "扩散速度" },
			{ "MaxRadius", "最大半径" },
			{ "DissipationRate", "衰减率" },
			{ "TilesX", "序列帧列数" },
			{ "TilesY", "序列帧行数" },
			{ "FPS", "播放帧率" },
			{ "AnimationMode", "动画模式" },
			{ "BlendMode", "混合模式" },
			{ "FacingMode", "朝向模式" },
			{ "EmissiveBoost", "自发光增益" },
			{ "RingRadius", "圆环半径" },
			{ "BeamStart", "光束起点" },
			{ "BeamEnd", "光束终点" },
			{ "JitterStrength", "抖动幅度" },
			{ "JitterFreq", "抖动频率" },
			{ "StartScale", "初始缩放" },
			{ "EndScale", "最终缩放" },
			{ "OrbitSpeed", "公转速度" },
			{ "OrbitAxis", "公转轴向" },
			{ "OrbitCenter", "公转中心" },
			{ "JitterSpeed", "抖动速度" }
		};

		auto it = s_ParamTranslations.find(name);
		return (it != s_ParamTranslations.end()) ? it->second : name;
	}

	static std::string LocalizeParamTooltip(const std::string& name, const std::string& originalTooltip)
	{
		static const std::unordered_map<std::string, const char*> s_Tooltips = {
			{ "ConeAngle", "圆锥顶点发散半角 (ConeAngle)" },
			{ "ConeRadius", "圆锥底面圆盘初始发射半径 (ConeRadius)" },
			{ "InitialSpeed", "粒子沿法线发射的基础初速度 (InitialSpeed)" },
			{ "SpeedVariance", "发射速度随机浮动范围 (SpeedVariance)" },
			{ "SphereRadius", "球体空间生成半径 (SphereRadius)" },
			{ "OutwardSpeed", "自球心向外的径向初速度 (OutwardSpeed)" },
			{ "BoxExtents", "生成盒体长宽高半尺寸 [X, Y, Z] (BoxExtents)" },
			{ "Speed", "基础发射推进速度 (Speed)" },
			{ "Gravity", "三维重力加速度向量 [Gx, Gy, Gz] (Gravity)" },
			{ "LinearDrag", "空气阻尼阻力系数 (LinearDrag)" },
			{ "NoiseStrength", "3D 卷曲湍流扰动力场强度 (NoiseStrength)" },
			{ "NoiseFrequency", "空间采样频率波长尺度 (NoiseFrequency)" },
			{ "AttractorCenter", "引力吸引源几何中心三维坐标 (AttractorCenter)" },
			{ "AttractorStrength", "引力加速度强度 (AttractorStrength)" },
			{ "MinDistance", "奇异点最小保护距离 (MinDistance)" },
			{ "VortexAxis", "龙卷风旋涡旋转中心轴向 (VortexAxis)" },
			{ "VortexStrength", "旋涡切向角速度强度 (VortexStrength)" },
			{ "SpeedDamping", "速度衰减阻尼系数 (SpeedDamping)" },
			{ "SpawnRate", "每秒持续发射的粒子数量 (SpawnRate)" },
			{ "MaxParticles", "该发射器允许同时存活的最大粒子数量上限 (MaxParticles)" },
			{ "SpawnCount", "单次爆发瞬间释放的粒子数量 (SpawnCount)" },
			{ "SpawnTime", "触发爆发发射的时间点 (SpawnTime)" },
			{ "Lifetime", "粒子存活基础生命周期 (Lifetime)" },
			{ "SizeStart", "粒子生成时的初始渲染尺寸 (SizeStart)" },
			{ "SizeEnd", "粒子消亡时的最终渲染尺寸 (SizeEnd)" },
			{ "ColorStart", "粒子生成时的初始颜色与透明度 (ColorStart)" },
			{ "ColorEnd", "粒子生命周期结束时的消散颜色与透明度 (ColorEnd)" },
			{ "RotationSpeed", "粒子绕视线朝向的旋转角速度 (RotationSpeed)" },
			{ "InitialRotation", "粒子生成时的初始旋转角度 (InitialRotation)" },
			{ "UpwardBuoyancy", "热空气上升浮力加速度 (UpwardBuoyancy)" },
			{ "ConeExpansion", "火焰热流扩散角系数 (ConeExpansion)" },
			{ "ExpansionSpeed", "冲击波向外扩散膨胀速率 (ExpansionSpeed)" },
			{ "MaxRadius", "冲击波最终允许扩散的最大外环半径 (MaxRadius)" },
			{ "DissipationRate", "冲击波不透明度衰减速率 (DissipationRate)" },
			{ "TilesX", "贴图图集序列帧水平列数 (TilesX)" },
			{ "TilesY", "贴图图集序列帧垂直行数 (TilesY)" },
			{ "FPS", "序列帧动画播放速率 (FPS)" },
			{ "AnimationMode", "动画模式 (0: 循环播放, 1: 随生命周期单次播放)" },
			{ "BlendMode", "颜色混合模式 (0: AlphaBlend 混合, 1: Additive 叠加)" },
			{ "FacingMode", "广告牌朝向模式 (0: 始终面向摄像机, 1: 锁定水平朝向)" },
			{ "EmissiveBoost", "自发光 HDR 亮度强度乘数 (EmissiveBoost)" },
			{ "RingRadius", "圆环发射几何半径 (RingRadius)" }
		};

		auto it = s_Tooltips.find(name);
		if (it != s_Tooltips.end()) return it->second;
		return originalTooltip.empty() ? name : originalTooltip;
	}

	static std::string LocalizeModuleName(const std::string& id, const std::string& defaultName)
	{
		static const std::unordered_map<std::string, const char*> s_ModuleNames = {
			{ "mod.emitter.spawn_rate", "基础发射速率 (Spawn Rate)" },
			{ "mod.emitter.spawn_burst", "瞬时爆发粒子 (Spawn Burst)" },
			{ "mod.spawn.init_particle", "粒子属性初始化 (Initialize Particle)" },
			{ "mod.spawn.cone", "圆锥范围生成 (Cone Spawn)" },
			{ "mod.spawn.sphere", "球体范围生成 (Sphere Spawn)" },
			{ "mod.spawn.box", "盒体范围生成 (Box Spawn)" },
			{ "mod.spawn.point", "单点位置生成 (Point Spawn)" },
			{ "mod.spawn.ring", "圆环范围生成 (Ring Spawn)" },
			{ "mod.spawn.beam", "能量光束生成 (Beam Spawn)" },
			{ "mod.update.gravity", "重力加速力场 (Gravity Force)" },
			{ "mod.update.drag", "空气阻尼阻力 (Linear Drag)" },
			{ "mod.update.curl_noise", "3D 卷曲扰动 (Curl Noise)" },
			{ "mod.update.attractor", "点引力吸引源 (Point Attractor)" },
			{ "mod.update.vortex", "旋涡力场 (Vortex)" },
			{ "mod.update.vortex_tornado", "龙卷旋风力场 (Vortex Tornado)" },
			{ "mod.update.solve_velocity", "动力学解算推进 (Solve Velocity)" },
			{ "mod.update.scale_over_life", "随寿命缩放尺寸 (Scale Over Life)" },
			{ "mod.update.color_over_life", "随寿命颜色过渡 (Color Over Life)" },
			{ "mod.update.rotation_over_life", "随寿命旋转角速度 (Rotation Over Life)" },
			{ "mod.update.shockwave_expansion", "冲击波扩散衰减 (Shockwave Expansion)" },
			{ "mod.update.orbit", "公转环绕力场 (Orbit)" },
			{ "mod.update.jitter", "随机抖动位移 (Jitter)" },
			{ "mod.render.sprite", "精灵图渲染器 (Sprite Renderer)" },
			{ "mod.render.flipbook", "序列帧动画渲染 (SubUV Flipbook)" },
			// Also match by defaultName / English title:
			{ "Spawn Rate", "基础发射速率 (Spawn Rate)" },
			{ "Spawn Burst", "瞬时爆发粒子 (Spawn Burst)" },
			{ "Initialize Particle", "粒子属性初始化 (Initialize Particle)" },
			{ "Cone Spawn", "圆锥范围生成 (Cone Spawn)" },
			{ "Sphere Spawn", "球体范围生成 (Sphere Spawn)" },
			{ "Box Spawn", "盒体范围生成 (Box Spawn)" },
			{ "Point Spawn", "单点位置生成 (Point Spawn)" },
			{ "Ring Spawn", "圆环范围生成 (Ring Spawn)" },
			{ "Beam Spawn", "能量光束生成 (Beam Spawn)" },
			{ "Gravity Force", "重力加速力场 (Gravity Force)" },
			{ "Linear Drag", "空气阻尼阻力 (Linear Drag)" },
			{ "Curl Noise Turbulence", "3D 卷曲扰动 (Curl Noise)" },
			{ "Curl Noise", "3D 卷曲扰动 (Curl Noise)" },
			{ "Point Attractor", "点引力吸引源 (Point Attractor)" },
			{ "Vortex Tornado", "龙卷旋风力场 (Vortex Tornado)" },
			{ "Solve Velocity", "动力学解算推进 (Solve Velocity)" },
			{ "Scale Over Life", "随寿命缩放尺寸 (Scale Over Life)" },
			{ "Color Over Life", "随寿命颜色过渡 (Color Over Life)" },
			{ "Rotation Over Life", "随寿命旋转角速度 (Rotation Over Life)" },
			{ "Shockwave Expansion", "冲击波扩散衰减 (Shockwave Expansion)" },
			{ "Sprite Renderer", "精灵图渲染器 (Sprite Renderer)" },
			{ "SubUV Flipbook", "序列帧动画渲染 (SubUV Flipbook)" },
			{ "Swirl Wave", "旋涡波动 (Swirl Wave)" },
			{ "Vortex Swirl", "旋涡切向力 (Vortex Swirl)" },
			{ "Sine Wave", "正弦波动 (Sine Wave)" },
			{ "Lissajous Motion", "利萨茹运动 (Lissajous Motion)" },
			{ "Spawn Ring", "圆环生成 (Spawn Ring)" },
			{ "Curl Turbulence", "卷曲湍流 (Curl Turbulence)" }
		};

		auto it = s_ModuleNames.find(id);
		if (it != s_ModuleNames.end()) return it->second;
		it = s_ModuleNames.find(defaultName);
		if (it != s_ModuleNames.end()) return it->second;
		return defaultName;
	}

	std::string ParticleEditorPanel::s_PendingOpenPath;


void ParticleEditorPanel::RequestOpenAsset(const std::string& path)
	{
		s_PendingOpenPath = path;
	}


	// 2D [marker] Cohen-Sutherland 
	static bool ClipLineSegment2D(glm::vec2& p0, glm::vec2& p1, float minX, float maxX, float minY, float maxY)
	{
		auto computeOutCode = [minX, maxX, minY, maxY](const glm::vec2& p) -> int {
			int code = 0;
			if (p.x < minX) code |= 1;
			else if (p.x > maxX) code |= 2;
			if (p.y < minY) code |= 4;
			else if (p.y > maxY) code |= 8;
			return code;
		};


		int code0 = computeOutCode(p0);
		int code1 = computeOutCode(p1);
		bool accept = false;


		while (true)
		{
			if ((code0 | code1) == 0)
		{
				accept = true;
				break;
			}
			else if (code0 & code1)
		{
				break;
			}
			else
			{
				float x = 0.0f;
				float y = 0.0f;
				int outcodeOut = code0 ? code0 : code1;


				if (outcodeOut & 8)
				{
					x = p0.x + (p1.x - p0.x) * (maxY - p0.y) / (p1.y - p0.y);
					y = maxY;
				}
				else if (outcodeOut & 4)
				{
					x = p0.x + (p1.x - p0.x) * (minY - p0.y) / (p1.y - p0.y);
			y = minY;
				}
				else if (outcodeOut & 2)
				{
					y = p0.y + (p1.y - p0.y) * (maxX - p0.x) / (p1.x - p0.x);
					x = maxX;
				}
				else if (outcodeOut & 1)
				{
					y = p0.y + (p1.y - p0.y) * (minX - p0.x) / (p1.x - p0.x);
					x = minX;
				}


				if (outcodeOut == code0)
				{
					p0.x = x;
					p0.y = y;
					code0 = computeOutCode(p0);
				}
				else
				{
					p1.x = x;
					p1.y = y;
					code1 = computeOutCode(p1);
				}
			}
		}
		return accept;
	}


	ParticleEditorPanel::ParticleEditorPanel()
	{
		m_PreviewPath = "__vfx_editor_preview_" + std::to_string(static_cast<uint64_t>(UUID())) + ".wvfx";
		NewAsset();
		// The initial example is a clean scratchpad until the creator edits it.
		m_Documents.at(m_Key).Saved = m_Documents.at(m_Key).Current;
		m_Dirty = false;
		RefreshProjectCustomModules();
	}


	ParticleEditorPanel::~ParticleEditorPanel()
	{
		ReleasePreviewResources();
	}


void ParticleEditorPanel::PushUndoSnapshot()
	{
		m_UndoPushed = true;
		m_Changed = true;
		++m_AssetBindingRevision;
		m_UndoStack.push_back(m_Asset);
		m_UndoExtendedStack.push_back(m_EmitterExtended);
		if (m_UndoStack.size() > 50)
		{
			m_UndoStack.erase(m_UndoStack.begin());
			m_UndoExtendedStack.erase(m_UndoExtendedStack.begin());
		}
		m_RedoStack.clear();
		m_RedoExtendedStack.clear();
	}


void ParticleEditorPanel::Undo()
	{
		if (m_UndoStack.empty()) return;
		m_RedoStack.push_back(m_Asset);
		m_RedoExtendedStack.push_back(m_EmitterExtended);
		++m_AssetBindingRevision;
		m_Asset = std::move(m_UndoStack.back());
		m_UndoStack.pop_back();
		if (!m_UndoExtendedStack.empty())
		{
			m_EmitterExtended = std::move(m_UndoExtendedStack.back());
			m_UndoExtendedStack.pop_back();
		}
		m_UndoPushed = true;
		MarkChanged();
		m_TimelineDuration = m_Asset.Duration > 0 ? m_Asset.Duration : 5.0f;
		Capture();
		m_StatusFeedback = VfxTr("status_undo_ok", "已成功撤销操作");
		EnsurePerEmitterState();
		SyncSimulationFromAsset();
	}


void ParticleEditorPanel::Redo()
	{
		if (m_RedoStack.empty()) return;
		m_UndoStack.push_back(m_Asset);
		m_UndoExtendedStack.push_back(m_EmitterExtended);
		++m_AssetBindingRevision;
		m_Asset = std::move(m_RedoStack.back());
		m_RedoStack.pop_back();
		if (!m_RedoExtendedStack.empty())
		{
			m_EmitterExtended = std::move(m_RedoExtendedStack.back());
			m_RedoExtendedStack.pop_back();
		}
		m_UndoPushed = true;
		MarkChanged();
		m_TimelineDuration = m_Asset.Duration > 0 ? m_Asset.Duration : 5.0f;
		Capture();
		m_StatusFeedback = VfxTr("status_redo_ok", "已成功重做操作");
		EnsurePerEmitterState();
		SyncSimulationFromAsset();
	}


void ParticleEditorPanel::NewAsset()
	{
		Stash();
		m_Asset = ParticleAsset();
		m_Asset.Guid = static_cast<uint64_t>(UUID());
		m_Asset.Name = "NewVFXSystem";
		m_Asset.Seed = 1337;
		m_Asset.Looping = true;
		m_Asset.WarmupTime = 0.0f;
		m_TimelineDuration = 5.0f;


		ParticleEmitterLayer defaultEmitter;
		defaultEmitter.Name = "MainEmitter";
		defaultEmitter.MaxParticles = 500;
		defaultEmitter.Lifetime = 2.0f;
		defaultEmitter.EmissionRate = 50.0f;
		defaultEmitter.EmitterType = ParticleEmitterType::Cone;
		defaultEmitter.Speed = 5.0f;
		defaultEmitter.SpeedVariance = 1.0f;
		defaultEmitter.Gravity = glm::vec3(0.0f, -2.0f, 0.0f);
		defaultEmitter.SizeStart = 0.4f;
		defaultEmitter.SizeEnd = 0.05f;
		defaultEmitter.ColorStart = glm::vec4(1.0f, 0.6f, 0.2f, 1.0f);
		defaultEmitter.ColorEnd = glm::vec4(1.0f, 0.1f, 0.0f, 0.0f);
		defaultEmitter.Material.TexturePath = "engine/textures/particles/flame_soft.wtex";
		defaultEmitter.Material.MaterialPath = "engine/materials/particles/particle_additive.wmat";
		defaultEmitter.Material.BlendMode = ParticleBlendMode::Additive;
		defaultEmitter.Material.EmissiveBoost = 2.0f;


		m_Asset.Emitters.clear();
		defaultEmitter.EnsureDefaultModules();
		m_Asset.Emitters.push_back(defaultEmitter);


		const auto key = "@untitled-" + std::to_string(m_Asset.Guid) + ".wvfx";
		m_Documents[key].Current = ParticleAssetSerializer::SerializeToString(m_Asset);
		Activate(key, std::move(m_Asset));
		m_StatusFeedback = WorkbenchDraft::Text("New effect. Not saved yet.", "新建粒子特效，尚未保存。");
	}


	// =========================================================================
	

	void ParticleEditorPanel::AddEmitterFromTemplate(const std::string& templateType)
	{
		PushUndoSnapshot();
		ParticleEmitterLayer em;
		em.Enabled = true;

		if (templateType == "Fountain")
		{
			em.Name = "Fountain_" + std::to_string(m_Asset.Emitters.size() + 1);
			em.MaxParticles = 600;
			em.Lifetime = 2.5f;
			em.EmissionRate = 80.0f;
			em.EmitterType = ParticleEmitterType::Cone;
			em.Speed = 8.0f;
			em.SpeedVariance = 1.5f;
			em.Gravity = glm::vec3(0.0f, -9.8f, 0.0f);
			em.LinearDrag = 0.15f;
			em.SizeStart = 0.25f;
			em.SizeEnd = 0.05f;
			em.ColorStart = glm::vec4(0.3f, 0.8f, 1.0f, 1.0f);
			em.ColorEnd = glm::vec4(0.05f, 0.2f, 0.9f, 0.0f);
			em.Material.BlendMode = ParticleBlendMode::Additive;
			em.Material.EmissiveBoost = 2.5f;

			em.Modules = {
				VfxModuleLibrary::CreateSpawnRateModule(80.0f),
				VfxModuleLibrary::CreateInitParticleModule(2.5f, 0.25f, 0.05f),
				VfxModuleLibrary::CreateConeSpawnModule(),
				VfxModuleLibrary::CreateGravityModule(),
				VfxModuleLibrary::CreateLinearDragModule(),
				VfxModuleLibrary::CreateSolveVelocityModule(),
				VfxModuleLibrary::CreateSpriteRendererModule(true, false, 2.5f)
			};
			if (auto* g = em.FindModule("mod.update.gravity")) g->SetVec4("Gravity", glm::vec4(0.0f, -9.8f, 0.0f, 0.0f));
			if (auto* d = em.FindModule("mod.update.drag")) d->SetFloat("LinearDrag", 0.15f);
			if (auto* c = em.FindModule("mod.spawn.cone")) { c->SetFloat("ConeAngle", 25.0f); c->SetFloat("ConeRadius", 0.35f); c->SetFloat("InitialSpeed", 8.0f); }
		}
		else if (templateType == "Fire")
		{
			em.Name = "Fire_" + std::to_string(m_Asset.Emitters.size() + 1);
			em.MaxParticles = 450;
			em.Lifetime = 1.4f;
			em.EmissionRate = 65.0f;
			em.EmitterType = ParticleEmitterType::Cone;
			em.Speed = 3.5f;
			em.SpeedVariance = 0.8f;
			em.Gravity = glm::vec3(0.0f, 3.5f, 0.0f);
			em.LinearDrag = 0.35f;
			em.VortexStrength = 3.0f;
			em.SizeStart = 0.45f;
			em.SizeEnd = 0.1f;
			em.ColorStart = glm::vec4(1.0f, 0.8f, 0.2f, 1.0f);
			em.ColorEnd = glm::vec4(0.9f, 0.1f, 0.0f, 0.0f);
			em.Material.BlendMode = ParticleBlendMode::Additive;
			em.Material.EmissiveBoost = 3.0f;

			em.Modules = {
				VfxModuleLibrary::CreateSpawnRateModule(65.0f),
				VfxModuleLibrary::CreateInitParticleModule(1.4f, 0.45f, 0.1f),
				VfxModuleLibrary::CreateConeSpawnModule(),
				VfxModuleLibrary::CreateGravityModule(),
				VfxModuleLibrary::CreateLinearDragModule(),
				VfxModuleLibrary::CreateVortexModule(),
				VfxModuleLibrary::CreateCurlNoiseModule(),
				VfxModuleLibrary::CreateSolveVelocityModule(),
				VfxModuleLibrary::CreateSpriteRendererModule(true, false, 3.0f)
			};
			if (auto* g = em.FindModule("mod.update.gravity")) g->SetVec4("Gravity", glm::vec4(0.0f, 3.5f, 0.0f, 0.0f));
			if (auto* d = em.FindModule("mod.update.drag")) d->SetFloat("LinearDrag", 0.35f);
			if (auto* c = em.FindModule("mod.spawn.cone")) { c->SetFloat("ConeAngle", 18.0f); c->SetFloat("ConeRadius", 0.25f); c->SetFloat("InitialSpeed", 3.5f); }
			if (auto* v = em.FindModule("mod.update.vortex")) v->SetFloat("VortexStrength", 3.0f);
			if (auto* n = em.FindModule("mod.update.curl_noise")) { n->SetFloat("NoiseStrength", 4.0f); n->SetFloat("NoiseScale", 1.0f); }
		}
		else if (templateType == "Sparks")
		{
			em.Name = "Sparks_" + std::to_string(m_Asset.Emitters.size() + 1);
			em.MaxParticles = 350;
			em.Lifetime = 1.0f;
			em.EmissionRate = 40.0f;
			em.EmitterType = ParticleEmitterType::Point;
			em.FacingMode = ParticleRenderMode::StretchedVelocity;
			em.Speed = 10.0f;
			em.SpeedVariance = 2.5f;
			em.Gravity = glm::vec3(0.0f, -12.0f, 0.0f);
			em.LinearDrag = 0.2f;
			em.SizeStart = 0.12f;
			em.SizeEnd = 0.02f;
			em.ColorStart = glm::vec4(1.0f, 0.9f, 0.3f, 1.0f);
			em.ColorEnd = glm::vec4(1.0f, 0.2f, 0.0f, 0.0f);
			em.Material.BlendMode = ParticleBlendMode::Additive;
			em.Material.EmissiveBoost = 4.0f;

			em.Modules = {
				VfxModuleLibrary::CreateSpawnBurstModule(50, 0.0f),
				VfxModuleLibrary::CreateSpawnRateModule(40.0f),
				VfxModuleLibrary::CreateInitParticleModule(1.0f, 0.12f, 0.02f),
				VfxModuleLibrary::CreateSphereSpawnModule(),
				VfxModuleLibrary::CreateGravityModule(),
				VfxModuleLibrary::CreateLinearDragModule(),
				VfxModuleLibrary::CreateSolveVelocityModule(),
				VfxModuleLibrary::CreateSpriteRendererModule(true, false, 4.0f)
			};
			if (auto* g = em.FindModule("mod.update.gravity")) g->SetVec4("Gravity", glm::vec4(0.0f, -12.0f, 0.0f, 0.0f));
			if (auto* d = em.FindModule("mod.update.drag")) d->SetFloat("LinearDrag", 0.2f);
			if (auto* s = em.FindModule("mod.spawn.sphere")) { s->SetFloat("SphereRadius", 0.2f); s->SetFloat("OutwardSpeed", 10.0f); }
			if (auto* r = em.FindModule("mod.render.sprite")) r->SetFloat("FacingMode", static_cast<float>(ParticleRenderMode::StretchedVelocity));
		}
		else if (templateType == "Smoke")
		{
			em.Name = "Smoke_" + std::to_string(m_Asset.Emitters.size() + 1);
			em.MaxParticles = 250;
			em.Lifetime = 3.2f;
			em.EmissionRate = 25.0f;
			em.EmitterType = ParticleEmitterType::Cone;
			em.Speed = 1.8f;
			em.SpeedVariance = 0.5f;
			em.Gravity = glm::vec3(0.0f, 1.2f, 0.0f);
			em.LinearDrag = 0.75f;
			em.SizeStart = 0.35f;
			em.SizeEnd = 2.0f;
			em.ColorStart = glm::vec4(0.4f, 0.4f, 0.4f, 0.7f);
			em.ColorEnd = glm::vec4(0.15f, 0.15f, 0.15f, 0.0f);
			em.Material.BlendMode = ParticleBlendMode::AlphaBlend;

			em.Modules = {
				VfxModuleLibrary::CreateSpawnRateModule(25.0f),
				VfxModuleLibrary::CreateInitParticleModule(3.2f, 0.35f, 2.0f),
				VfxModuleLibrary::CreateConeSpawnModule(),
				VfxModuleLibrary::CreateGravityModule(),
				VfxModuleLibrary::CreateLinearDragModule(),
				VfxModuleLibrary::CreateCurlNoiseModule(),
				VfxModuleLibrary::CreateSolveVelocityModule(),
				VfxModuleLibrary::CreateSpriteRendererModule(false, false, 1.0f)
			};
			if (auto* g = em.FindModule("mod.update.gravity")) g->SetVec4("Gravity", glm::vec4(0.0f, 1.2f, 0.0f, 0.0f));
			if (auto* d = em.FindModule("mod.update.drag")) d->SetFloat("LinearDrag", 0.75f);
			if (auto* c = em.FindModule("mod.spawn.cone")) { c->SetFloat("ConeAngle", 28.0f); c->SetFloat("ConeRadius", 0.4f); c->SetFloat("InitialSpeed", 1.8f); }
			if (auto* n = em.FindModule("mod.update.curl_noise")) n->SetFloat("NoiseStrength", 3.2f);
			if (auto* r = em.FindModule("mod.render.sprite")) r->SetFloat("BlendMode", static_cast<float>(ParticleBlendMode::AlphaBlend));
		}
		else if (templateType == "Beam")
		{
			em.Name = "Beam_" + std::to_string(m_Asset.Emitters.size() + 1);
			em.MaxParticles = 400;
			em.Lifetime = 0.6f;
			em.EmissionRate = 120.0f;
			em.EmitterType = ParticleEmitterType::Point;
			em.FacingMode = ParticleRenderMode::StretchedVelocity;
			em.Speed = 18.0f;
			em.SpeedVariance = 1.0f;
			em.Gravity = glm::vec3(0.0f);
			em.SizeStart = 0.28f;
			em.SizeEnd = 0.06f;
			em.ColorStart = glm::vec4(0.3f, 0.9f, 1.0f, 1.0f);
			em.ColorEnd = glm::vec4(0.1f, 0.3f, 1.0f, 0.0f);
			em.Material.BlendMode = ParticleBlendMode::Additive;
			em.Material.EmissiveBoost = 4.0f;

			em.Modules = {
				VfxModuleLibrary::CreateSpawnRateModule(120.0f),
				VfxModuleLibrary::CreateInitParticleModule(0.6f, 0.28f, 0.06f),
				VfxModuleLibrary::CreatePointSpawnModule(),
				VfxModuleLibrary::CreateSolveVelocityModule(),
				VfxModuleLibrary::CreateSpriteRendererModule(true, false, 4.0f)
			};
			if (auto* p = em.FindModule("mod.spawn.point")) p->SetFloat("PointSpeed", 18.0f);
			if (auto* r = em.FindModule("mod.render.sprite")) r->SetFloat("FacingMode", static_cast<float>(ParticleRenderMode::StretchedVelocity));
		}
		else if (templateType == "Vortex")
		{
			em.Name = "Vortex_" + std::to_string(m_Asset.Emitters.size() + 1);
			em.MaxParticles = 400;
			em.Lifetime = 2.0f;
			em.EmissionRate = 70.0f;
			em.EmitterType = ParticleEmitterType::Sphere;
			em.Speed = 2.0f;
			em.Gravity = glm::vec3(0.0f);
			em.LinearDrag = 0.2f;
			em.SizeStart = 0.25f;
			em.SizeEnd = 0.05f;
			em.ColorStart = glm::vec4(0.6f, 0.2f, 1.0f, 1.0f);
			em.ColorEnd = glm::vec4(0.1f, 0.05f, 0.5f, 0.0f);
			em.Material.BlendMode = ParticleBlendMode::Additive;
			em.Material.EmissiveBoost = 2.5f;

			em.Modules = {
				VfxModuleLibrary::CreateSpawnRateModule(70.0f),
				VfxModuleLibrary::CreateInitParticleModule(2.0f, 0.25f, 0.05f),
				VfxModuleLibrary::CreateSphereSpawnModule(),
				VfxModuleLibrary::CreatePointAttractorModule(),
				VfxModuleLibrary::CreateVortexModule(),
				VfxModuleLibrary::CreateLinearDragModule(),
				VfxModuleLibrary::CreateSolveVelocityModule(),
				VfxModuleLibrary::CreateSpriteRendererModule(true, false, 2.5f)
			};
			if (auto* s = em.FindModule("mod.spawn.sphere")) { s->SetFloat("SphereRadius", 1.8f); s->SetFloat("OutwardSpeed", 1.0f); }
			if (auto* a = em.FindModule("mod.update.attractor")) { a->SetFloat("AttractorStrength", 10.0f); a->SetFloat("AttractorRadius", 2.5f); }
			if (auto* v = em.FindModule("mod.update.vortex")) v->SetFloat("VortexStrength", 5.5f);
		}
		else if (templateType == "BurstRing")
		{
			em.Name = "Shockwave_" + std::to_string(m_Asset.Emitters.size() + 1);
			em.MaxParticles = 60;
			em.Lifetime = 2.0f;
			em.EmissionRate = 0.0f;
			em.Bursts = { { 0.0f, 1u } };
			em.FacingMode = ParticleRenderMode::HorizontalQuad;
			em.SizeStart = 0.8f;
			em.SizeEnd = 2.5f;
			em.ColorStart = glm::vec4(1.0f, 0.85f, 0.3f, 1.0f);
			em.ColorEnd = glm::vec4(0.9f, 0.3f, 0.0f, 0.0f);
			em.Material.BlendMode = ParticleBlendMode::Additive;
			em.Material.EmissiveBoost = 3.0f;

			em.Modules = {
				VfxModuleLibrary::CreateSpawnBurstModule(1, 0.0f),
				VfxModuleLibrary::CreateInitParticleModule(2.0f, 0.8f, 2.5f),
				VfxModuleLibrary::CreatePointSpawnModule(),
				VfxModuleLibrary::CreateSolveVelocityModule(),
				VfxModuleLibrary::CreateSpriteRendererModule(true, true, 3.0f)
			};
		}
		else // Empty
		{
			em.Name = "Emitter_" + std::to_string(m_Asset.Emitters.size() + 1);
			em.MaxParticles = 300;
			em.Lifetime = 2.0f;
			em.EmissionRate = 50.0f;
			em.EmitterType = ParticleEmitterType::Point;
			em.Speed = 5.0f;
			em.SpeedVariance = 1.0f;
			em.Gravity = glm::vec3(0.0f, -2.0f, 0.0f);
			em.SizeStart = 0.3f;
			em.SizeEnd = 0.05f;
			em.ColorStart = glm::vec4(1.0f);
			em.ColorEnd = glm::vec4(1.0f, 1.0f, 1.0f, 0.0f);
			em.Material.BlendMode = ParticleBlendMode::Additive;

			em.Modules.clear();
		}

		m_Asset.Emitters.push_back(em);
		m_SelectedEmitterIndex = m_Asset.Emitters.size() - 1;
		MarkChanged();
		m_StatusFeedback = VfxTr("status_created_emitter", "已根据模板创建发射器: ") + em.Name;
		EnsurePerEmitterState();
		SyncSimulationFromAsset();
	}

	void ParticleEditorPanel::CloneSelectedEmitter()
	{
		if (m_SelectedEmitterIndex >= m_Asset.Emitters.size()) return;
		PushUndoSnapshot();


		ParticleEmitterLayer clone = m_Asset.Emitters[m_SelectedEmitterIndex];
		clone.Name += "_Copy";
		m_Asset.Emitters.push_back(clone);


		EnsurePerEmitterState();
		size_t newIdx = m_Asset.Emitters.size() - 1;
		m_EmitterSolo[newIdx] = false;
		m_EmitterMute[newIdx] = false;
		m_EmitterLocked[newIdx] = false;
		m_EmitterGradients[newIdx] = m_EmitterGradients[m_SelectedEmitterIndex];
		m_EmitterSizeCurves[newIdx] = m_EmitterSizeCurves[m_SelectedEmitterIndex];
		m_EmitterAlphaCurves[newIdx] = m_EmitterAlphaCurves[m_SelectedEmitterIndex];
		m_EmitterSpeedCurves[newIdx] = m_EmitterSpeedCurves[m_SelectedEmitterIndex];
		m_EmitterRotationCurves[newIdx] = m_EmitterRotationCurves[m_SelectedEmitterIndex];
		m_EmitterShockwaveCurves[newIdx] = m_EmitterShockwaveCurves[m_SelectedEmitterIndex];
		m_EmitterCurveType[newIdx] = m_EmitterCurveType[m_SelectedEmitterIndex];
		m_EmitterExtended[newIdx] = m_EmitterExtended[m_SelectedEmitterIndex];


		m_SelectedEmitterIndex = newIdx;
		MarkChanged();
		m_StatusFeedback = VfxTr("status_cloned_emitter", "已克隆发射器: ") + clone.Name;
		SyncSimulationFromAsset();
	}


	void ParticleEditorPanel::DeleteSelectedEmitter()
	{
		if (m_Asset.Emitters.size() <= 1)
		{
			m_StatusFeedback = VfxTr("status_cant_delete", "无法删除：特效系统必须保留至少一个发射器图层");
			return;
		}
		if (m_SelectedEmitterIndex >= m_Asset.Emitters.size()) return;
		PushUndoSnapshot();


		std::string delName = m_Asset.Emitters[m_SelectedEmitterIndex].Name;
		m_Asset.Emitters.erase(m_Asset.Emitters.begin() + m_SelectedEmitterIndex);


		if (m_SelectedEmitterIndex < m_EmitterSolo.size()) m_EmitterSolo.erase(m_EmitterSolo.begin() + m_SelectedEmitterIndex);
		if (m_SelectedEmitterIndex < m_EmitterMute.size()) m_EmitterMute.erase(m_EmitterMute.begin() + m_SelectedEmitterIndex);
		if (m_SelectedEmitterIndex < m_EmitterLocked.size()) m_EmitterLocked.erase(m_EmitterLocked.begin() + m_SelectedEmitterIndex);
		if (m_SelectedEmitterIndex < m_EmitterGradients.size()) m_EmitterGradients.erase(m_EmitterGradients.begin() + m_SelectedEmitterIndex);
		if (m_SelectedEmitterIndex < m_EmitterSizeCurves.size()) m_EmitterSizeCurves.erase(m_EmitterSizeCurves.begin() + m_SelectedEmitterIndex);
		if (m_SelectedEmitterIndex < m_EmitterAlphaCurves.size()) m_EmitterAlphaCurves.erase(m_EmitterAlphaCurves.begin() + m_SelectedEmitterIndex);
		if (m_SelectedEmitterIndex < m_EmitterSpeedCurves.size()) m_EmitterSpeedCurves.erase(m_EmitterSpeedCurves.begin() + m_SelectedEmitterIndex);
		if (m_SelectedEmitterIndex < m_EmitterRotationCurves.size()) m_EmitterRotationCurves.erase(m_EmitterRotationCurves.begin() + m_SelectedEmitterIndex);
		if (m_SelectedEmitterIndex < m_EmitterShockwaveCurves.size()) m_EmitterShockwaveCurves.erase(m_EmitterShockwaveCurves.begin() + m_SelectedEmitterIndex);
		if (m_SelectedEmitterIndex < m_EmitterCurveType.size()) m_EmitterCurveType.erase(m_EmitterCurveType.begin() + m_SelectedEmitterIndex);
		if (m_SelectedEmitterIndex < m_EmitterExtended.size()) m_EmitterExtended.erase(m_EmitterExtended.begin() + m_SelectedEmitterIndex);


		if (m_SelectedEmitterIndex >= m_Asset.Emitters.size())
			m_SelectedEmitterIndex = m_Asset.Emitters.size() - 1;


		MarkChanged();
		m_StatusFeedback = VfxTr("status_deleted_emitter", "已删除发射器: ") + delName;
		SyncSimulationFromAsset();
	}


	void ParticleEditorPanel::MoveEmitterUp()
	{
		if (m_SelectedEmitterIndex == 0 || m_SelectedEmitterIndex >= m_Asset.Emitters.size()) return;
		PushUndoSnapshot();


		size_t prev = m_SelectedEmitterIndex - 1;
		std::swap(m_Asset.Emitters[m_SelectedEmitterIndex], m_Asset.Emitters[prev]);
		std::swap(m_EmitterSolo[m_SelectedEmitterIndex], m_EmitterSolo[prev]);
		std::swap(m_EmitterMute[m_SelectedEmitterIndex], m_EmitterMute[prev]);
		std::swap(m_EmitterLocked[m_SelectedEmitterIndex], m_EmitterLocked[prev]);
		std::swap(m_EmitterGradients[m_SelectedEmitterIndex], m_EmitterGradients[prev]);
		std::swap(m_EmitterSizeCurves[m_SelectedEmitterIndex], m_EmitterSizeCurves[prev]);
		std::swap(m_EmitterAlphaCurves[m_SelectedEmitterIndex], m_EmitterAlphaCurves[prev]);
		std::swap(m_EmitterSpeedCurves[m_SelectedEmitterIndex], m_EmitterSpeedCurves[prev]);
		std::swap(m_EmitterRotationCurves[m_SelectedEmitterIndex], m_EmitterRotationCurves[prev]);
		std::swap(m_EmitterShockwaveCurves[m_SelectedEmitterIndex], m_EmitterShockwaveCurves[prev]);
		std::swap(m_EmitterCurveType[m_SelectedEmitterIndex], m_EmitterCurveType[prev]);
		std::swap(m_EmitterExtended[m_SelectedEmitterIndex], m_EmitterExtended[prev]);


		m_SelectedEmitterIndex = prev;
		MarkChanged();
		m_StatusFeedback = VfxTr("status_moved_up", "已上移发射器图层");
		SyncSimulationFromAsset();
	}


	void ParticleEditorPanel::MoveEmitterDown()
	{
		if (m_SelectedEmitterIndex + 1 >= m_Asset.Emitters.size()) return;
		PushUndoSnapshot();


		size_t next = m_SelectedEmitterIndex + 1;
		std::swap(m_Asset.Emitters[m_SelectedEmitterIndex], m_Asset.Emitters[next]);
		std::swap(m_EmitterSolo[m_SelectedEmitterIndex], m_EmitterSolo[next]);
		std::swap(m_EmitterMute[m_SelectedEmitterIndex], m_EmitterMute[next]);
		std::swap(m_EmitterLocked[m_SelectedEmitterIndex], m_EmitterLocked[next]);
		std::swap(m_EmitterGradients[m_SelectedEmitterIndex], m_EmitterGradients[next]);
		std::swap(m_EmitterSizeCurves[m_SelectedEmitterIndex], m_EmitterSizeCurves[next]);
		std::swap(m_EmitterAlphaCurves[m_SelectedEmitterIndex], m_EmitterAlphaCurves[next]);
		std::swap(m_EmitterSpeedCurves[m_SelectedEmitterIndex], m_EmitterSpeedCurves[next]);
		std::swap(m_EmitterRotationCurves[m_SelectedEmitterIndex], m_EmitterRotationCurves[next]);
		std::swap(m_EmitterShockwaveCurves[m_SelectedEmitterIndex], m_EmitterShockwaveCurves[next]);
		std::swap(m_EmitterCurveType[m_SelectedEmitterIndex], m_EmitterCurveType[next]);
		std::swap(m_EmitterExtended[m_SelectedEmitterIndex], m_EmitterExtended[next]);


		m_SelectedEmitterIndex = next;
		MarkChanged();
		m_StatusFeedback = VfxTr("status_moved_down", "已下移发射器图层");
		SyncSimulationFromAsset();
	}


	void ParticleEditorPanel::EnsurePerEmitterState()
	{
		const size_t count = m_Asset.Emitters.size();
		m_EmitterSolo.resize(count, false);
		m_EmitterMute.resize(count, false);
		m_EmitterLocked.resize(count, false);
		m_EmitterCurveType.resize(count, "Linear");
		m_EmitterExtended.resize(count);
		m_EmitterGradients.resize(count);
		m_EmitterSizeCurves.resize(count);
		m_EmitterAlphaCurves.resize(count);
		m_EmitterSpeedCurves.resize(count);
		m_EmitterRotationCurves.resize(count);
		m_EmitterShockwaveCurves.resize(count);

		if (m_SelectedEmitterIndex >= count && count > 0)
		{
			m_SelectedEmitterIndex = count - 1;
		}
	}


	bool ParticleEditorPanel::IsEmitterActive(size_t index) const
	{
		if (index >= m_Asset.Emitters.size()) return false;
		if (!m_Asset.Emitters[index].Enabled) return false;
		if (index < m_EmitterMute.size() && m_EmitterMute[index]) return false;


		bool hasAnySolo = false;
		for (bool s : m_EmitterSolo)
		{
			if (s) { hasAnySolo = true; break; }
		}
		if (hasAnySolo)
		{
			return (index < m_EmitterSolo.size() && m_EmitterSolo[index]);
		}
		return true;
	}


	bool ParticleEditorPanel::IsEmitterLocked(size_t index) const
	{
		if (index < m_EmitterLocked.size()) return m_EmitterLocked[index];
		return false;
	}


	void ParticleEditorPanel::EnsurePreviewResources()
	{
		const Rhi::Handle<Rhi::Device>& device = Renderer::GetDevice();
		if (!device) return;
		if (m_PreviewGpuDevice == device.get() && m_PreviewRenderer) return;

		ReleasePreviewResources();
		m_PreviewGpuDevice = device.get();
		m_PreviewRenderer = CreateRef<SceneRenderer>();
		m_PreviewRenderer->Init();

		m_PreviewScene = CreateRef<Scene>(Application::Get().GetContext());
		m_PreviewEntity = Entity::CreateEntity(m_PreviewScene.get(), "VfxPreviewEntity");
		m_PreviewEntity.AddComponent<TransformComponent>();
		auto& vfx = m_PreviewEntity.AddComponent<VfxComponent>();
		vfx.Effect.Path = StringPool::Get().InternPath(m_PreviewPath);
		vfx.PlaybackState = VfxPlaybackState::Playing;

		ParticleAsset previewAsset = m_Asset;
		previewAsset.Guid = 0;
		for (size_t i = 0; i < previewAsset.Emitters.size(); ++i) previewAsset.Emitters[i].Enabled = IsEmitterActive(i);
		m_PreviewAssets.RegisterAssetFromMemory(m_PreviewPath, previewAsset);
	}

	void ParticleEditorPanel::ReleasePreviewResources()
	{
		ParticleAssetPreviewScope scope(m_PreviewParticles, m_PreviewAssets);
		if (m_PreviewRenderer)
		{
			m_PreviewRenderer->Shutdown();
			m_PreviewRenderer.reset();
		}
		m_PreviewScene.reset();
		m_PreviewEntity = {};
		m_PreviewGpuDevice = nullptr;
		m_CurrentRenderedTexture = {};
	}
	void ParticleEditorPanel::SyncSimulationFromAsset()
	{
		m_PreviewParticles.ClearAll();
		ParticleAsset previewAsset = m_Asset;
		previewAsset.Duration = m_TimelineDuration;
		for (size_t i = 0; i < previewAsset.Emitters.size(); ++i)
		{
			previewAsset.Emitters[i].Enabled = IsEmitterActive(i);
		}
		previewAsset.Guid = 0; // Keep one stable entry across document switches.
		m_PreviewAssets.RegisterAssetFromMemory(m_PreviewPath, previewAsset);
		EnsurePerEmitterState();
		m_LivePools.clear();
		m_SimTime = 0.0f;

		if (m_PreviewEntity.IsValid() && m_PreviewEntity.HasComponent<VfxComponent>())
		{
			auto& vfx = m_PreviewEntity.GetComponent<VfxComponent>();
			vfx.PlaybackState = VfxPlaybackState::Playing;
			vfx.Effect.Path = StringPool::Get().InternPath(m_PreviewPath);
		}


		for (size_t i = 0; i < m_Asset.Emitters.size(); ++i)
		{
			const auto& em = m_Asset.Emitters[i];
			auto pool = std::make_unique<ParticlePool>(std::max<size_t>(100, em.MaxParticles));
			pool->SetSeed(m_Asset.Seed + static_cast<uint32_t>(i * 101));
			ParticleSystem::ConfigurePoolFromEmitter(pool.get(), em, m_Asset);


			if (i < m_EmitterExtended.size())
			{
				const auto& ext = m_EmitterExtended[i];
				if (ext.CurlNoiseStrength > 0.0f || ext.ModuleCurlNoiseEnabled)
				{
					pool->SetCurlNoise(ext.CurlNoiseStrength, ext.CurlNoiseFrequency, ext.CurlNoiseOctaves);
				}
				pool->SetRibbonEnabled(ext.RibbonEnabled);
			}


			pool->ClearBursts();
			for (const auto& b : em.Bursts)
			{
				pool->AddBurst(b.Time, b.Count);
			}


			pool->ClearSubEmitters();
			for (const auto& s : em.SubEmitters)
			{
				pool->AddSubEmitter(s);
			}


			m_LivePools.push_back(std::move(pool));
		}
	}


	void ParticleEditorPanel::StepSimulation(float dt)
	{
		EnsurePreviewResources();

		if (m_LivePools.size() != m_Asset.Emitters.size())
		{
			SyncSimulationFromAsset();
		}

		m_SimTime += dt * m_PlaybackSpeed;
		const float maxDuration = std::max(0.5f, m_TimelineDuration);
		if (m_SimTime >= maxDuration)
		{
			if (m_Asset.Looping)
			{
				m_SimTime = std::fmod(m_SimTime, maxDuration);
				for (auto& pool : m_LivePools)
				{
					pool->SetSimElapsedTime(m_SimTime);
				}
				if (m_PreviewEntity.IsValid())
				{
					uint32_t entId = static_cast<uint32_t>(m_PreviewEntity);
					for (size_t i = 0; i < m_Asset.Emitters.size(); ++i)
					{
						uint32_t poolId = (entId << 8) | static_cast<uint32_t>(i);
						if (auto* p = m_PreviewParticles.GetPool(poolId))
							p->SetSimElapsedTime(m_SimTime);
					}
				}
			}
			else
			{
				m_SimTime = maxDuration;
				m_IsPlaying = false;
			}
		}

		if (m_PreviewScene)
		{
			EditorCamera dummyCam;
			ParticleAssetPreviewScope scope(m_PreviewParticles, m_PreviewAssets);
			m_PreviewScene->OnUpdateEditor(Timestep(dt * m_PlaybackSpeed), dummyCam);
		}

		for (size_t i = 0; i < m_Asset.Emitters.size() && i < m_LivePools.size(); ++i)
		{
			if (!IsEmitterActive(i)) continue;

			const auto& em = m_Asset.Emitters[i];
			auto& pool = m_LivePools[i];

			ParticleEmitterConfig comp;
			comp.EmissionRate = em.EmissionRate;
			comp.Lifetime = em.Lifetime;
			comp.Speed = em.Speed;
			comp.SpeedVariance = em.SpeedVariance;
			comp.Gravity = em.Gravity;
			comp.SizeStart = em.SizeStart;
			comp.SizeEnd = em.SizeEnd;
			comp.ColorStart = PackColor(em.ColorStart);
			comp.ColorEnd = PackColor(em.ColorEnd);
			comp.MaxParticles = em.MaxParticles;
			comp.EmitterType = em.EmitterType;
			comp.RenderMode = em.FacingMode;
			comp.BlendMode = em.Material.BlendMode;
			comp.LockToXYPlane = em.LockToXY;
			comp.Looping = m_Asset.Looping;
			comp.IsPlaying = m_IsPlaying;
			comp.EmitterDuration = em.EmitterDuration;
			comp.Duration = m_TimelineDuration;

			if (em.EmitterDuration > 0.0f && m_SimTime > em.EmitterDuration)
			{
				comp.EmissionRate = 0.0f;
			}

			pool->SetMaterialSettings(em.Material);


			if (i < m_EmitterExtended.size())
			{
				const auto& ext = m_EmitterExtended[i];
				if (ext.ModuleAttractorEnabled && ext.PointAttractorStrength != 0.0f)
				{
					for (auto& p : pool->GetParticlesMut())
					{
						if (!p.Active) continue;
						glm::vec3 toAttractor = ext.PointAttractorCenter - p.Position;
						float dist = glm::length(toAttractor);
						if (dist > 0.05f && dist < ext.PointAttractorRadius)
						{
							float factor = 1.0f - dist / ext.PointAttractorRadius;
							glm::vec3 pull = glm::normalize(toAttractor) * (ext.PointAttractorStrength * factor);
							p.Velocity += pull * dt;
						}
					}
				}
			}


			pool->Update(dt * m_PlaybackSpeed, comp, glm::vec3(0.0f));
		}
	}


	void ParticleEditorPanel::ScrubToTime(float targetTime)
	{
		targetTime = std::clamp(targetTime, 0.0f, m_TimelineDuration);
		m_SimTime = targetTime;
		for (auto& pool : m_LivePools)
		{
			pool->SetSimElapsedTime(m_SimTime);
		}
		if (m_PreviewEntity.IsValid())
		{
			uint32_t entId = static_cast<uint32_t>(m_PreviewEntity);
			for (size_t i = 0; i < m_Asset.Emitters.size(); ++i)
			{
				uint32_t poolId = (entId << 8) | static_cast<uint32_t>(i);
				if (auto* p = m_PreviewParticles.GetPool(poolId))
					p->SetSimElapsedTime(m_SimTime);
			}
		}
		UpdateLiveSimulationSettings();
	}


	void ParticleEditorPanel::Capture(bool dragging)
	{
		auto it = m_Documents.find(m_Key);
		if (it == m_Documents.end()) return;
		auto& doc = it->second;
		if (m_Changed)
		{
			auto source = ParticleAssetSerializer::SerializeToString(m_Asset);
			if (source != doc.Current)
			{
				// Continuous numeric edits do not call PushUndoSnapshot. Retain the pre-drag
				// value once for the entire gesture, just like structural operations.
				if (!doc.Dragging && !m_UndoPushed)
				{
					ParticleAsset before;
					if (ReadEffect(doc.Current, before))
					{
						m_UndoStack.push_back(std::move(before));
						m_UndoExtendedStack.push_back(m_EmitterExtended);
						if (m_UndoStack.size() > 50)
						{
							m_UndoStack.erase(m_UndoStack.begin());
							m_UndoExtendedStack.erase(m_UndoExtendedStack.begin());
						}
						m_RedoStack.clear();
						m_RedoExtendedStack.clear();
					}
				}
				doc.Record(std::move(source), dragging, false);
				++m_AssetBindingRevision;
			}
			m_Dirty = doc.Dirty();
			m_UndoPushed = m_Changed = false;
		}
		if (!dragging) doc.Dragging = false;
	}

	void ParticleEditorPanel::Stash()
	{
		Capture();
		const auto it = m_Documents.find(m_Key);
		if (it == m_Documents.end()) return;
		auto& doc = it->second;
		if (!doc.Exists && !doc.Dirty() && m_UndoStack.empty() && m_RedoStack.empty())
		{
			m_Documents.erase(it);
			return;
		}
		doc.InactiveAsset = std::make_unique<ParticleAsset>(std::move(m_Asset));
		doc.UndoAssets = std::move(m_UndoStack);
		doc.RedoAssets = std::move(m_RedoStack);
		doc.UndoExtended = std::move(m_UndoExtendedStack);
		doc.RedoExtended = std::move(m_RedoExtendedStack);
		doc.Extended = std::move(m_EmitterExtended);
		doc.Solo = std::move(m_EmitterSolo);
		doc.Mute = std::move(m_EmitterMute);
		doc.Locked = std::move(m_EmitterLocked);
		doc.Selected = m_SelectedEmitterIndex;
		doc.Playing = m_IsPlaying;
		doc.Time = m_SimTime;
	}

	void ParticleEditorPanel::Activate(const std::string& key, ParticleAsset next)
	{
		auto& doc = m_Documents.at(key);
		++m_AssetBindingRevision;
		m_Key = key;
		m_LoadedPath = doc.Exists ? key : std::string{};
		m_Asset = doc.InactiveAsset ? std::move(*doc.InactiveAsset) : std::move(next);
		doc.InactiveAsset.reset();
		m_Dirty = doc.Dirty();
		m_Changed = m_UndoPushed = false;
		m_UndoStack = std::move(doc.UndoAssets);
		m_RedoStack = std::move(doc.RedoAssets);
		m_UndoExtendedStack = std::move(doc.UndoExtended);
		m_RedoExtendedStack = std::move(doc.RedoExtended);
		m_EmitterExtended = std::move(doc.Extended);
		m_EmitterSolo = std::move(doc.Solo);
		m_EmitterMute = std::move(doc.Mute);
		m_EmitterLocked = std::move(doc.Locked);
		m_EmitterCurveType.clear();
		m_EmitterGradients.clear();
		m_EmitterSizeCurves.clear();
		m_EmitterAlphaCurves.clear();
		m_EmitterSpeedCurves.clear();
		m_EmitterRotationCurves.clear();
		m_EmitterShockwaveCurves.clear();
		m_SelectedEmitterIndex = doc.Selected;
		m_TimelineDuration = m_Asset.Duration > 0 ? m_Asset.Duration : 5.0f;
		m_IsPlaying = doc.Playing;
		m_IsDraggingGizmo = m_IsScrubbing = m_IsDraggingKeyframe = m_IsDraggingInlineKf = false;
		m_IsDraggingInlineInHandle = m_IsDraggingInlineOutHandle = m_IsDraggingInHandle = m_IsDraggingOutHandle = false;
		m_RenamingEmitterIndex = -1;
		m_ContextMenuOpen = m_AddModuleMenuOpen = m_NewEmitterMenuOpen = false;
		m_CodeBuffer = doc.Current;
		m_ViewMode = ParticleEditorViewMode::Visual;
		EnsurePerEmitterState();
		SyncSimulationFromAsset();
		if (doc.Time > 0) ScrubToTime(doc.Time);
		m_StatusFeedback = VfxTr("status_loaded_ok", "Loaded effect: ") + key;
	}

	void ParticleEditorPanel::LoadAsset(const std::string& path)
	{
		const auto key = m_Documents.count(path) ? path : WorkbenchDraft::Normalize(path, ".wvfx");
		if (!key.empty() && key == m_Key) return;
		const auto it = m_Documents.find(key);
		ParticleAsset next;
		std::string source;
		if (key.empty() || (it == m_Documents.end() && !AssetDraftIO::Read(WorkbenchDraft::Physical(key), source))
			|| !ReadEffect(it == m_Documents.end() ? source : it->second.Current, next))
		{
			m_StatusFeedback = VfxTr("status_load_failed", "Could not load effect: ") + path;
			return;
		}
		Stash();
		if (it == m_Documents.end()) m_Documents[key].Open(std::move(source), ParticleAssetSerializer::SerializeToString(next));
		Activate(key, std::move(next));
	}

	bool ParticleEditorPanel::SaveDocument(std::string key, std::string& error, std::string selected)
	{
		auto it = m_Documents.find(key);
		if (it == m_Documents.end()) return false;
		auto& doc = it->second;
		ParticleAsset parsed;
		if (!ReadEffect(doc.Current, parsed))
		{
			error = VfxTr("status_save_failed", "Could not save effect: ") + key;
			return false;
		}
		std::string target = key;
		if (!doc.Exists)
		{
			const auto root = Paths::AssetRoot();
			if (root.empty()) { error = WorkbenchDraft::Text("No project.", "未打开项目。"); return false; }
			auto suggestion = ContentBrowserPanelDetail::MakeUniqueAssetPath(root, "new_particle", ".wvfx");
			if (selected.empty()) selected = FileDialogs::SaveFile("World VFX (*.wvfx)\0*.wvfx\0\0", suggestion.u8string(), "wvfx");
			if (selected.empty()) { error = WorkbenchDraft::Text("Save canceled.", "已取消保存。"); return false; }
			auto file = std::filesystem::u8path(selected);
			std::string rel;
			if (file.extension() != ".wvfx" || !WorkbenchDraft::Within(file, root, rel))
			{
				error = WorkbenchDraft::Text("Choose a .wvfx file inside project assets.", "请选择项目资产目录内的 .wvfx 文件。");
				return false;
			}
			const auto stem = file.stem().u8string();
			if (std::all_of(stem.begin(), stem.end(), [](unsigned char c) { return c < 128; }))
				file = ContentBrowserPanelDetail::MakeUniqueAssetPath(file.parent_path(), stem, ".wvfx");
			else
			{
				// Keep UTF-8 names representable even when Windows uses a legacy narrow codepage.
				std::error_code ec;
				for (int i = 1; std::filesystem::exists(file, ec); ++i)
					file = file.parent_path() / std::filesystem::u8path(stem + " (" + std::to_string(i) + ").wvfx");
			}
			target = WorkbenchDraft::Normalize(file.generic_u8string(), ".wvfx");
			if (target.empty() || m_Documents.count(target))
			{
				error = WorkbenchDraft::Text("Name already in use.", "文件名已被占用。");
				return false;
			}
		}
		if (!doc.Commit(target, error)) return false;
		if (key == m_Key)
		{
			m_LoadedPath = m_Key = target;
			m_Dirty = false;
		}
		if (target != key)
		{
			auto node = m_Documents.extract(it);
			node.key() = target;
			m_Documents.insert(std::move(node));
		}
		m_CatalogRefresh = true;
		m_StatusFeedback = VfxTr("status_saved_ok", "Saved effect: ") + target;
		return true;
	}

	void ParticleEditorPanel::SaveAsset()
	{
		if (m_ReadOnly) return;
		Capture();
		if (m_LoadedPath.empty())
		{
			m_SaveKey = m_Key;
			m_SaveFolder = "vfx";
			m_SaveName = "new_particle";
			m_SaveError.clear();
			return;
		}
		std::string error;
		if (!SaveDocument(m_Key, error)) m_StatusFeedback = error;
	}

	void ParticleEditorPanel::DrawSaveDialog(Wui::WuiContext& ctx, PanelHost& host)
	{
		if (m_SaveKey.empty()) return;
		const auto id = Wui::HashId("vfx.save.dialog");
		if (ctx.Modal() && ctx.Modal() != id) return;
		if (m_ReadOnly || m_Documents.find(m_SaveKey) == m_Documents.end())
		{
			if (ctx.Modal() == id) ctx.ClearModal();
			m_SaveKey.clear();
			host.SetPanelModalOwner({});
			return;
		}
		if (!ctx.Modal())
		{
			ctx.SetModal(id);
			host.SetPanelModalOwner(ctx.PanelId());
		}
		const auto& theme = host.Theme();
		Wui::ModalFrameDesc desc;
		desc.Id = id;
		desc.Title = WorkbenchDraft::Text("Save new particle effect", "保存新粒子特效");
		desc.Size = { std::min(504.0f, std::max(240.0f, ctx.ViewportSize().x - 32.0f)), 240.0f };
		Wui::WuiRect frame;
		bool escape = false;
		if (!Wui::BeginModalFrame(ctx, desc, &frame, &escape, theme)) return;
		const float x = frame.X + 16.0f, w = frame.W - 32.0f;
		const float h = theme.ControlHeight;
		const float first = frame.Y + 44.0f;
		const auto browse = WorkbenchDraft::Text("Browse", "浏览");
		const float browseWidth = std::ceil(ctx.MeasureTextWidth(browse, theme.FontSizeTitle)) + 2 * theme.Pad;
		Wui::LiteralLabel(ctx, { x, first, w, h }, WorkbenchDraft::Text("Folder in assets", "资产目录内的文件夹"), theme.Text, theme.FontSizeSmall);
		Wui::TextField(ctx, Wui::HashId("vfx.save.directory"), { x, first + h, w - browseWidth - theme.Pad, h }, m_SaveFolder, theme);
		if (Wui::Button(ctx, Wui::HashId("vfx.save.browse"), { x + w - browseWidth, first + h, browseWidth, h }, browse, theme))
		{
			const auto folder = FileDialogs::SelectFolder(WorkbenchDraft::Text("Choose an asset folder", "选择资产目录"));
			if (!folder.empty())
			{
				std::string rel;
				if (WorkbenchDraft::Within(std::filesystem::u8path(folder) / "x.wvfx", Paths::AssetRoot(), rel))
				{
					m_SaveFolder = std::filesystem::u8path(rel).parent_path().generic_u8string();
					m_SaveError.clear();
				}
				else m_SaveError = WorkbenchDraft::Text("Choose a folder inside assets.", "请选择资产目录内的文件夹。");
			}
		}
		Wui::LiteralLabel(ctx, { x, first + 2*h + theme.PadSmall, w, h },
			WorkbenchDraft::Text("File name (.wvfx)", "文件名（.wvfx）"), theme.Text, theme.FontSizeSmall);
		Wui::TextField(ctx, Wui::HashId("vfx.save.name"), { x, first + 3*h + theme.PadSmall, w, h }, m_SaveName, theme);
		Wui::LiteralLabel(ctx, { x, first + 4*h + theme.Pad, w, h },
			m_SaveError.empty() ? WorkbenchDraft::Text("Existing names receive a suffix.", "重名时自动添加编号。") : m_SaveError,
			m_SaveError.empty() ? theme.TextMuted : theme.Danger, theme.FontSizeSmall);
		const auto result = Wui::ModalFooter(ctx, frame, WorkbenchDraft::Text("Save", "保存"), WorkbenchDraft::Text("Cancel", "取消"),
			Wui::HashId("vfx.save.confirm"), Wui::HashId("vfx.save.cancel"), !m_SaveName.empty(), theme);
		Wui::EndModalFrame(ctx);
		bool close = escape || result == Wui::ModalResult::Cancel;
		if (result == Wui::ModalResult::Confirm)
		{
			const auto dir = std::filesystem::u8path(m_SaveFolder);
			auto name = std::filesystem::u8path(m_SaveName);
			if (name.extension() == ".wvfx") name.replace_extension();
			const auto stem = name.u8string();
			if (dir.has_root_path() || name.has_parent_path() || stem.empty() || stem.back() == '.' || stem.back() == ' '
				|| stem.find_first_of("\\/:*?\"<>|") != std::string::npos)
				m_SaveError = WorkbenchDraft::Text("Invalid file name or folder.", "文件名或目录不合法。");
			else
			{
				name += ".wvfx";
				close = SaveDocument(m_SaveKey, m_SaveError, (Paths::AssetRoot() / dir / name).generic_u8string());
			}
		}
		if (close)
		{
			ctx.ClearModal();
			host.SetPanelModalOwner({});
			m_SaveKey.clear();
		}
	}

	void ParticleEditorPanel::CollectDrafts(PanelHost&, std::vector<EditorDraft>& out)
	{
		if (m_Changed) Capture();
		WorkbenchDraft::Collect(m_Documents, out,
			[this](const auto& key, std::string& error) { return SaveDocument(key, error); },
			[this](const auto& key) {
				m_Documents.erase(key);
				if (key != m_Key) return;
				m_Key.clear();
				m_LoadedPath.clear();
				NewAsset();
				m_Documents.at(m_Key).Saved = m_Documents.at(m_Key).Current;
				m_Dirty = false;
				if (key.front() != '@') LoadAsset(key);
			});
	}

	bool ParticleEditorPanel::RestoreDraft(PanelHost&, const std::string& key, const std::string& bytes, std::string& error)
	{
		EffectDocument doc;
		ParticleAsset next;
		if (key.empty() || !doc.Restore(bytes, error) || !ReadEffect(doc.Current, next)) return false;
		if (doc.Exists ? WorkbenchDraft::Normalize(key, ".wvfx") != key
			: key != "@untitled-" + std::to_string(next.Guid) + ".wvfx") return false;
		auto it = m_Documents.find(key);
		if (it != m_Documents.end() && it->second.Dirty()) return false;
		if (key != m_Key) Stash();
		m_Documents[key] = std::move(doc);
		Activate(key, std::move(next));
		return true;
	}

	void ParticleEditorPanel::ApplyCodeToAsset()
	{
		ParticleAsset parsed;
		if (ReadEffect(m_CodeBuffer, parsed))
		{
			PushUndoSnapshot();
			m_Asset = std::move(parsed);
			MarkChanged();
			m_StatusFeedback = VfxTr("status_yaml_compiled", "[成功] YAML 配置已编译并应用至视口");
			EnsurePerEmitterState();
			SyncSimulationFromAsset();
		}
		else
		{
			m_StatusFeedback = VfxTr("status_yaml_err", "[错误] YAML 语法解析失败，请检查格式");
		}
	}


	void ParticleEditorPanel::SyncCodeFromAsset()
	{
		m_CodeBuffer = ParticleAssetSerializer::SerializeToString(m_Asset);
		m_StatusFeedback = VfxTr("status_yaml_synced", "已从视口同步最新 YAML 清单");
	}


	bool ParticleEditorPanel::OnShortcut(uint32_t keyCode, bool ctrl, bool shift, bool alt)
	{
		if (m_ReadOnly || !m_SaveKey.empty() || Wui::WuiTextFocus::Get().BlocksShortcuts()) return false;
		if (ctrl && !shift && (keyCode == KeyCodes::Z || keyCode == 90))
		{
			if (CanUndo()) { Undo(); return true; }
		}
		if (ctrl && ((shift && (keyCode == KeyCodes::Z || keyCode == 90)) || keyCode == KeyCodes::Y || keyCode == 89))
		{
			if (CanRedo()) { Redo(); return true; }
		}
		if (ctrl && !shift && (keyCode == KeyCodes::S || keyCode == 83))
		{
			SaveAsset();
			return true;
		}
		if (ctrl && keyCode == KeyCodes::Enter && m_ViewMode == ParticleEditorViewMode::DataManifest)
		{
			ApplyCodeToAsset();
			return true;
		}
		if (!ctrl && !shift && !alt && (keyCode == KeyCodes::F || keyCode == 70))
		{
			FocusSelectedEmitter();
			return true;
		}
		return false;
	}


	void ParticleEditorPanel::OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		const Wui::WuiTheme& theme = host.Theme();
		Wui::PanelBackground(ctx, rect, theme.PanelBg);


		m_ReadOnly = host.IsReadOnlyMode();
		if (m_CatalogRefresh)
		{
			host.RefreshAssetCatalog(m_LoadedPath);
			m_CatalogRefresh = false;
		}
		if ((ctx.PanelId().empty() || ctx.PanelId() == Id()) && !s_PendingOpenPath.empty())
		{
			std::string p = s_PendingOpenPath;
			s_PendingOpenPath.clear();
			LoadAsset(p);
		}


		if (m_ViewRevision != m_AssetBindingRevision)
		{
			m_ViewRevision = m_AssetBindingRevision;
			if (m_SelectedEmitterIndex >= m_Asset.Emitters.size()) m_SelectedEmitterIndex = 0;
			SyncSimulationFromAsset();
		}
		if (m_IsPlaying)
		{
			StepSimulation(0.0166f);
		}


		m_CameraFocus = glm::mix(m_CameraFocus, m_TargetCameraFocus, 0.10f);


		const float padX = theme.Pad;
		const float contentW = rect.W - 2 * padX;
		if (contentW <= 48 || rect.H <= 2 * padX) return;
		float curY = rect.Y + padX;
		m_PanelTitle = VfxTr("title", "Particle Editor");
		Wui::WuiRect topBarRect {rect.X + padX, curY, contentW, 0};
		topBarRect.H = VfxHeader(ctx, theme, topBarRect, !m_StatusFeedback.empty()).Height;
		RenderTopBar(ctx, topBarRect, theme, host);
		ctx.SetEditBinding(Wui::HashId(m_Key.c_str()), 0);
		curY += topBarRect.H + theme.Pad;
		float availH = std::max(0.f, rect.Y + rect.H - curY - theme.Pad);


		// =========================================================================
		// =========================================================================
		if (m_ViewMode == ParticleEditorViewMode::SlangShader)
		{
			const Wui::WuiRect workRect { rect.X + padX, curY, contentW, availH };
			RenderSlangShaderView(ctx, workRect, theme, host);
		}
		else if (m_ViewMode == ParticleEditorViewMode::DataManifest)
		{
			const Wui::WuiRect workRect { rect.X + padX, curY, contentW, availH };
			RenderDataView(ctx, workRect, theme, host);
		}
		else if (m_ViewMode == ParticleEditorViewMode::CustomModule)
		{
			const Wui::WuiRect workRect { rect.X + padX, curY, contentW, availH };
			RenderCustomModuleWorkspace(ctx, workRect, theme, host);
		}
		else
		{
			// =========================================================================
			// =========================================================================
			EnsurePerEmitterState();
			const float splitter = theme.PadSmall;
			constexpr float minOutliner = 200, minInspector = 260, minCenter = 360;
			const bool compact = contentW < minOutliner + minInspector + minCenter + 2 * splitter;
			int section = 1;
			if (compact)
			{
				auto& active = ctx.Persist<int>(Wui::HashId("vfx.workspace.section"), 1);
				const std::vector<std::string> sections {VfxTr("pane.emitters", "Emitters"), VfxTr("pane.view", "Viewport"),
					VfxTr("pane.properties", "Properties")};
				Wui::Segmented(ctx, Wui::HashId("vfx.workspace.tabs"), {rect.X + padX, curY, contentW, theme.ControlHeight},
					sections, active, theme);
				section = active;
				curY += theme.ControlHeight + splitter;
				availH = std::max(0.f, availH - theme.ControlHeight - splitter);
			}
			const float sideBudget = contentW - minCenter - 2 * splitter;
			const float leftW = compact ? 0 : std::clamp(m_OutlinerWidth, minOutliner, std::min(450.f, sideBudget - minInspector));
			const float rightW = compact ? 0 : std::clamp(m_InspectorWidth, minInspector, std::min(520.f, sideBudget - leftW));
			const float leftX = rect.X + padX;
			const float centerX = compact ? leftX : leftX + leftW + splitter;
			const float centerW = compact ? contentW : contentW - leftW - rightW - 2 * splitter;
			const float rightX = centerX + centerW + splitter;
			if (!compact || section == 0)
			{
				const Wui::WuiRect outliner {leftX, curY, compact ? contentW : leftW, availH};
				Wui::ClipScope clip(ctx, outliner);
				RenderOutliner(ctx, outliner, theme);
			}
			if (!compact || section == 1)
			{
				const float maxTimeline = std::max(0.f, availH - 120 - splitter);
				const float timelineH = std::clamp(m_TimelineHeight, std::min(116.f, maxTimeline), std::min(160.f, maxTimeline));
				const float vpHeight = std::max(0.f, availH - timelineH - splitter);
				const Wui::WuiRect vpRect {centerX, curY, centerW, vpHeight};
				if (vpHeight > 0)
				{
					Wui::ClipScope clip(ctx, vpRect);
					RenderViewport(ctx, vpRect, theme, host);
				}
				if (timelineH > 0)
				{
					const Wui::WuiRect timeline {centerX, curY + vpHeight + splitter, centerW, timelineH};
					Wui::ClipScope clip(ctx, timeline);
					RenderTimeline(ctx, timeline, theme, host);
				}
				if (maxTimeline > 116)
					Wui::Splitter(ctx, Wui::HashId("vfx.split.timeline"), {centerX, curY + vpHeight, centerW, splitter}, false,
						m_TimelineHeight, 116, std::min(160.f, maxTimeline), theme, true);
			}
			if (!compact || section == 2)
			{
				const Wui::WuiRect inspector {compact ? leftX : rightX, curY, compact ? contentW : rightW, availH};
				Wui::ClipScope clip(ctx, inspector);
				RenderInspector(ctx, inspector, theme, host);
			}
			if (!compact)
			{
				Wui::Splitter(ctx, Wui::HashId("vfx.split.outliner"), {leftX + leftW, curY, splitter, availH}, true,
					m_OutlinerWidth, minOutliner, std::min(450.f, sideBudget - minInspector), theme);
				Wui::Splitter(ctx, Wui::HashId("vfx.split.inspector"), {rightX - splitter, curY, splitter, availH}, true,
					m_InspectorWidth, minInspector, std::min(520.f, sideBudget - leftW), theme, true);
			}
		}


		RenderContextMenu(ctx, theme);
		RenderCustomModuleMenu(ctx, theme);
		Capture(ctx.Input().MouseDown[0]);
		m_ViewRevision = m_AssetBindingRevision;
		DrawSaveDialog(ctx, host);
	}


	void ParticleEditorPanel::RenderTopBar(Wui::WuiContext& ctx, const Wui::WuiRect& barRect, const Wui::WuiTheme& theme, PanelHost& host)
	{
		(void)host;
		Wui::BarSurface(ctx, barRect, theme.PanelHeader, theme.Border);

		const auto layout = VfxHeader(ctx, theme, barRect, !m_StatusFeedback.empty());
		Wui::LiteralLabel(ctx, layout.Caption, layout.Title, theme.Accent, theme.FontSizeBody);
		if (Wui::ButtonEx(ctx, Wui::HashId("vfx.bar.new"), layout.NewButton, layout.New, theme, !m_ReadOnly, false,
			VfxTr("bar_new_tip", "Create a new effect (.wvfx).")))
		{
			NewAsset();
		}
		if (Wui::ButtonEx(ctx, Wui::HashId("vfx.bar.save"), layout.SaveButton, layout.Save + (m_Dirty ? " *" : ""), theme, !m_ReadOnly, false,
			VfxTr("bar_save_tip", "Save the effect (.wvfx) (Ctrl+S).")))
			SaveAsset();

		std::vector<std::string> names, keys;
		int selected = 0;
		for (const auto& [key, doc] : m_Documents)
		{
			if (m_Key == key) selected = static_cast<int>(keys.size());
			keys.push_back(key);
			const auto label = doc.Exists ? key : WorkbenchDraft::Text("Untitled ", "未命名 ") + key.substr(10, 6);
			names.push_back(label + (doc.Dirty() ? " *" : ""));
		}
		if (Wui::Combo(ctx, Wui::HashId("vfx.bar.documents"), layout.Documents,
			WorkbenchDraft::Text("Open effects", "已打开的特效"), names, selected, theme)
			&& selected >= 0 && static_cast<size_t>(selected) < keys.size())
			LoadAsset(keys[selected]);

		const bool canUndo = CanDocumentHistory(false), canRedo = CanDocumentHistory(true);
		if (Wui::ButtonEx(ctx, Wui::HashId("vfx.bar.undo"), layout.UndoButton, layout.Undo, theme, canUndo, false,
			canUndo ? VfxTr("bar_undo_tip", "Undo (Ctrl+Z)") : VfxTr("bar_undo_empty", "Nothing to undo.")))
			Undo();
		if (Wui::ButtonEx(ctx, Wui::HashId("vfx.bar.redo"), layout.RedoButton, layout.Redo, theme, canRedo, false,
			canRedo ? VfxTr("bar_redo_tip", "Redo (Ctrl+Y)") : VfxTr("bar_redo_empty", "Nothing to redo.")))
			Redo();

		const auto& modMenuBtn = layout.ModuleButton;
		Wui::Tooltip(ctx, modMenuBtn, VfxTr("bar_scratch_tip", "Open the project's custom Slang modules."));
		if (Wui::DropdownButton(ctx, Wui::HashId("vfx.bar.mod_menu"), modMenuBtn, layout.Modules, theme, m_CustomModuleMenuOpen, theme.FontSizeBody))
		{
			m_CustomModuleMenuOpen = !m_CustomModuleMenuOpen;
			PanelTargets::PopupOpen(ctx, Wui::HashId("vfx.bar.mod_menu"), m_CustomModuleMenuOpen);
			if (m_CustomModuleMenuOpen)
			{
				m_CustomModuleMenuPos = {modMenuBtn.X, modMenuBtn.Y + modMenuBtn.H + theme.PadSmall};
				RefreshProjectCustomModules();
			}
		}
		if (Wui::ButtonEx(ctx, Wui::HashId("vfx.mode.visual"), layout.VisualButton, layout.Visual, theme, true,
			m_ViewMode == ParticleEditorViewMode::Visual, VfxTr("mode_visual_tip", "Show the 3D viewport and module stack.")))
			m_ViewMode = ParticleEditorViewMode::Visual;
		if (Wui::ButtonEx(ctx, Wui::HashId("vfx.mode.scratch"), layout.CodeButton, layout.Code, theme, true,
			m_ViewMode == ParticleEditorViewMode::CustomModule, VfxTr("mode_code_tip", "Edit Slang compute shader modules.")))
		{
			m_ViewMode = ParticleEditorViewMode::CustomModule;
			RefreshProjectCustomModules();
			if (m_EditingCustomModule.SlangSource.empty())
			{
				if (!m_ProjectCustomModules.empty())
					OpenExistingCustomModule(0);
				else
					LoadCustomModuleTemplate(0);
			}
		}
		Wui::LiteralLabel(ctx, layout.Status, m_StatusFeedback, theme.TextMuted, theme.FontSizeSmall);


	}

	void ParticleEditorPanel::RenderOutliner(Wui::WuiContext& ctx, const Wui::WuiRect& outlinerRect, const Wui::WuiTheme& theme)
	{
		EnsurePerEmitterState();
		Wui::BarSurface(ctx, outlinerRect, theme.PanelBg, theme.Border);


		const Wui::WuiRect headRect { outlinerRect.X, outlinerRect.Y, outlinerRect.W, 28.0f };
		Wui::BarSurface(ctx, headRect, theme.PanelHeader, theme.Border);
		Wui::Label(ctx, { headRect.X + 8.0f, headRect.Y + 7.0f }, VfxTr("outliner_title", "Emitters"), theme.Accent, 11.5f);
		std::string cntStr = "(" + std::to_string(m_Asset.Emitters.size()) + ")";
		Wui::Label(ctx, { headRect.X + outlinerRect.W - 38.0f, headRect.Y + 7.0f }, cntStr, theme.TextMuted, 10.5f);


		const Wui::WuiRect searchRect { outlinerRect.X + 6.0f, outlinerRect.Y + 32.0f, outlinerRect.W - 12.0f, 22.0f };
		const auto oldFilter = m_FilterText;
		Wui::SearchField(ctx, Wui::HashId("vfx.outliner.search"), searchRect, m_FilterText, VfxTr("search_hint", "Search emitters..."), theme);
		auto& scroll = ctx.Persist<float>(Wui::HashId("vfx.out.offset"), 0.0f);
		if (oldFilter != m_FilterText) scroll = 0.0f;


		VfxToolRow tools(ctx, theme, {outlinerRect.X, outlinerRect.Y + 54, outlinerRect.W, 0});
		const auto action = [&](const char* id, const std::string& label, bool enabled, const std::string& tooltip) {
			return Wui::ButtonEx(ctx, Wui::HashId(id), tools.Button(label), label, theme, enabled, false, tooltip);
		};
		if (action("vfx.out.new", VfxTr("btn_new_emitter", "+ New"), true, VfxTr("btn_new_tip", "Add an emitter from a template.")))
		{
			m_NewEmitterMenuOpen = !m_NewEmitterMenuOpen;
			if (m_NewEmitterMenuOpen) scroll = 0.0f;
		}
		const bool selected = m_SelectedEmitterIndex < m_Asset.Emitters.size();
		if (action("vfx.out.clone", VfxTr("btn_clone_emitter", "Clone"), selected, VfxTr("btn_clone_tip", "Clone the selected emitter.")))
			CloneSelectedEmitter();
		const bool canDelete = selected && m_Asset.Emitters.size() > 1;
		if (action("vfx.out.del", VfxTr("btn_delete_emitter", "Delete"), canDelete,
			canDelete ? VfxTr("btn_delete_tip", "Delete the selected emitter.") : VfxTr("status_cant_delete", "Keep at least one emitter.")))
			DeleteSelectedEmitter();
		if (action("vfx.out.up", VfxTr("btn_up", "Up"), selected && m_SelectedEmitterIndex > 0, VfxTr("btn_up_tip", "Move up.")))
			MoveEmitterUp();
		if (action("vfx.out.down", VfxTr("btn_down", "Down"), selected && m_SelectedEmitterIndex + 1 < m_Asset.Emitters.size(),
			VfxTr("btn_down_tip", "Move down.")))
			MoveEmitterDown();

		// Keep the template picker and system row reachable even if the toolbar wraps.
		const float gap = theme.PadSmall, h = theme.ControlHeight;
		const float rowHeight = std::max(theme.RowHeight, h);
		const float rowStep = std::max(rowHeight, h + gap), summaryStep = 20.0f;
		const float menuHeight = m_NewEmitterMenuOpen ? 4 * (h + gap) + gap : 0.0f;
		const float firstRow = rowHeight + (m_NewEmitterMenuOpen ? menuHeight + gap : 0.0f);
		const auto lowerAscii = [](std::string s) {
			std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return s;
		};
		const auto filter = lowerAscii(m_FilterText);
		std::vector<size_t> matches;
		const size_t selectedIndex = m_SelectedEmitterIndex;
		size_t selectedRow = selectedIndex;
		if (!filter.empty())
		{
			selectedRow = static_cast<size_t>(-1);
			for (size_t i = 0; i < m_Asset.Emitters.size(); ++i)
			{
				if (lowerAscii(m_Asset.Emitters[i].Name).find(filter) == std::string::npos
					&& m_RenamingEmitterIndex != static_cast<int>(i)) continue;
				if (i == selectedIndex) selectedRow = matches.size();
				matches.push_back(i);
			}
		}
		const size_t count = filter.empty() ? m_Asset.Emitters.size() : matches.size();
		const bool summary = selectedRow < count && selectedIndex < m_EmitterExtended.size();
		const float contentH = firstRow + rowStep * static_cast<float>(count) + (summary ? summaryStep : 0.0f);
		const float listH = std::max(0.0f, outlinerRect.Y + outlinerRect.H - tools.Bottom() - gap);
		const float rail = contentH > listH ? 12.0f : 0.0f;
		const Wui::WuiRect listRect { outlinerRect.X + gap, tools.Bottom(),
			std::max(0.0f, outlinerRect.W - 2 * gap - rail), listH };
		auto& lastSelected = ctx.Persist<size_t>(Wui::HashId("vfx.out.last_selected"), selectedIndex);
		if (!m_NewEmitterMenuOpen && selectedRow < count && selectedIndex != lastSelected)
		{
			const float top = firstRow + rowStep * static_cast<float>(selectedRow);
			scroll = std::clamp(scroll, std::min(top, top + rowStep + (summary ? summaryStep : 0.0f) - listH), top);
		}
		lastSelected = selectedIndex;
		if (rail > 0)
			Wui::ScrollBar(ctx, Wui::HashId("vfx.out.bar"), {listRect.X + listRect.W, listRect.Y, rail, listH},
				contentH, listH, scroll, theme, false);
		Wui::BeginScrollArea(ctx, listRect, contentH, scroll, theme, Wui::HashId("vfx.out.scroll"));
		float listY = listRect.Y - scroll;
		if (m_NewEmitterMenuOpen)
		{
			const struct TemplateEntry {
				const char* Id;
				std::string Label;
				const char* Type;
				std::string Tooltip;
			} tEntries[] = {
				{ "vfx.t.fount", VfxTr("tpl_fountain", "Fountain"), "Fountain", VfxTr("tpl_fountain_tip", "A cone of water falling under gravity.") },
				{ "vfx.t.fire", VfxTr("tpl_flame", "Flame"), "Fire", VfxTr("tpl_flame_tip", "Rising flames with vortices and turbulence.") },
				{ "vfx.t.spark", VfxTr("tpl_sparks", "Sparks"), "Sparks", VfxTr("tpl_sparks_tip", "A burst of bouncing sparks.") },
				{ "vfx.t.smoke", VfxTr("tpl_smoke", "Smoke"), "Smoke", VfxTr("tpl_smoke_tip", "Expanding smoke with drag and fading opacity.") },
				{ "vfx.t.beam", VfxTr("tpl_beam", "Beam"), "Beam", VfxTr("tpl_beam_tip", "A continuous beam stretched along its velocity.") },
				{ "vfx.t.vortex", VfxTr("tpl_vortex", "Vortex"), "Vortex", VfxTr("tpl_vortex_tip", "A swirling particle attractor.") },
				{ "vfx.t.burst", VfxTr("tpl_burst", "Shock Ring"), "BurstRing", VfxTr("tpl_burst_tip", "An expanding ring on the ground.") },
				{ "vfx.t.empty", VfxTr("tpl_empty", "Empty"), "Empty", VfxTr("tpl_empty_tip", "A blank emitter.") }
			};
			const Wui::WuiRect menuRect {listRect.X, listY, listRect.W, menuHeight};
			Wui::BarSurface(ctx, menuRect, theme.PanelHeader, theme.BorderStrong);
			const float colW = (menuRect.W - 3 * gap) * 0.5f;
			for (size_t t = 0; t < std::size(tEntries); ++t)
			{
				const auto& entry = tEntries[t];
				const Wui::WuiRect button {menuRect.X + gap + (t % 2) * (colW + gap), menuRect.Y + gap + (t / 2) * (h + gap), colW, h};
				if (Wui::ButtonEx(ctx, Wui::HashId(entry.Id), button, entry.Label, theme, true, false, entry.Tooltip))
				{
					AddEmitterFromTemplate(entry.Type);
					m_NewEmitterMenuOpen = false;
				}
			}
			listY += menuRect.H + gap;
		}


		const bool isSysSelected = (m_SelectedEmitterIndex >= m_Asset.Emitters.size());
		const Wui::WuiRect sysRow { listRect.X, listY, listRect.W, h };
		if (isSysSelected)
		{
			Wui::BarSurface(ctx, sysRow, theme.Selection, theme.Accent);
		}
		else if (ctx.IsHovered(sysRow))
		{
			Wui::BarSurface(ctx, sysRow, theme.HoverBg, theme.Border);
		}
		else
		{
			Wui::BarSurface(ctx, sysRow, theme.PanelHeader, theme.Border);
		}

		if (PanelTargets::Action(ctx, "vfx.out.system", sysRow, m_Asset.Name, theme,
			true, PanelTargets::Id(m_LoadedPath), "tree-item").Activated)
		{
			m_SelectedEmitterIndex = static_cast<size_t>(-1);
		}

		const auto duration = VfxSeconds(m_TimelineDuration) + "s";
		const float durationW = std::min(sysRow.W * 0.5f, std::ceil(ctx.MeasureTextWidth(duration, theme.FontSizeCaption)));
		Wui::LiteralLabel(ctx, {sysRow.X + theme.Pad, sysRow.Y, sysRow.W - durationW - 3 * theme.Pad, sysRow.H},
			m_Asset.Name, isSysSelected ? theme.Text : theme.TextMuted, theme.FontSizeSmall);
		Wui::LiteralLabel(ctx, {sysRow.X + sysRow.W - durationW - theme.Pad, sysRow.Y, durationW, sysRow.H},
			duration, theme.TextMuted, theme.FontSizeCaption);
		for (size_t row = 0; row < count; ++row)
		{
			const size_t i = filter.empty() ? row : matches[row];
			const bool isSelected = row == selectedRow;
			const bool isRenaming = (m_RenamingEmitterIndex == static_cast<int>(i));
			const float rowY = listY + rowHeight + rowStep * static_cast<float>(row)
				+ (summary && row > selectedRow ? summaryStep : 0.0f);
			// A focused text field must still consume input and commit/cancel when clipped.
			if (!isRenaming && (rowY >= listRect.Y + listH ||
				rowY + rowStep + (isSelected && summary ? summaryStep : 0.0f) <= listRect.Y)) continue;
			auto& em = m_Asset.Emitters[i];
			const Wui::WuiRect rowRect { listRect.X, rowY, listRect.W, rowHeight };


			if (isSelected)
			{
				Wui::BarSurface(ctx, rowRect, theme.Selection, theme.Accent);
			}
			else if (ctx.IsHovered(rowRect))
			{
				Wui::BarSurface(ctx, rowRect, theme.HoverBg, theme.Border);
			}


			Wui::WuiColor iconCol = theme.Warning;
			std::string iconStr = "S";
			if (i < m_EmitterExtended.size())
			{
				if (m_EmitterExtended[i].RibbonEnabled) { iconCol = theme.Info; iconStr = "~"; }
				else if (m_EmitterExtended[i].MeshEnabled) { iconCol = theme.Accent; iconStr = "M"; }
				else if (m_EmitterExtended[i].LightEnabled) { iconCol = theme.Warning; iconStr = "L"; }
			}
			constexpr float buttonSize = 20.0f;
			const float opsW = 3 * buttonSize + 2 * gap;
			const float iconW = rowRect.W >= opsW + 80.0f ? 16.0f : 0.0f;
			Wui::LiteralLabel(ctx, {rowRect.X + gap, rowY, iconW, rowRect.H}, iconStr, iconCol, theme.FontSizeSmall);
			const float buttonY = rowY + (rowRect.H - buttonSize) * 0.5f;
			const Wui::WuiRect chkRect { rowRect.X + gap + iconW, buttonY, buttonSize, buttonSize };
			bool en = em.Enabled;
			if (Wui::Checkbox(ctx, Wui::HashId(("vfx.out.chk." + std::to_string(i)).c_str()), chkRect, "", en, theme))
			{
				PushUndoSnapshot();
				m_Asset.Emitters[i].Enabled = en;
				SyncSimulationFromAsset();
			}


			const float nameX = chkRect.X + chkRect.W;
			const float bx = rowRect.X + rowRect.W - gap - opsW;
			const Wui::WuiRect nameRect { nameX, rowY, std::max(0.0f, bx - gap - nameX), rowRect.H };


			if (isRenaming)
			{
				auto& rBufferStr = ctx.Persist<std::string>(Wui::HashId("vfx.out.rename.draft"), {});
				const Wui::WuiRect rInputRect { nameRect.X, nameRect.Y + (rowRect.H - h) * 0.5f, nameRect.W, h };
				const auto renameId = Wui::HashId("vfx.out.rename.field");
				bool cancelled = false;
				const bool submitted = Wui::TextField(ctx, renameId, rInputRect, rBufferStr, theme, &cancelled);
				if (cancelled)
					m_RenamingEmitterIndex = -1;
				else if (submitted || ctx.Focus() != renameId)
				{
					if (rBufferStr.empty()) rBufferStr = "Emitter";
					PushUndoSnapshot();
					em.Name = rBufferStr;
					m_RenamingEmitterIndex = -1;
					MarkChanged();
				}
			}
			else
			{
				const auto name = PanelTargets::Action(ctx, "vfx.out.name." + std::to_string(i),
					nameRect, em.Name, theme, true, PanelTargets::Id(m_LoadedPath + "/" + em.Name), "tree-item");
				if (name.Activated)
				{
					if (name.DoubleClicked)
					{
						m_RenamingEmitterIndex = static_cast<int>(i);
						ctx.SetFocus(Wui::HashId("vfx.out.rename.field"));
						ctx.Persist<std::string>(Wui::HashId("vfx.out.rename.draft"), {}) = em.Name;
						ctx.SetTextInputActive(true, true);
					}
					else
					{
						if (m_SelectedEmitterIndex != i)
						{
							m_SelectedEmitterIndex = i;
							float focusY = std::clamp(em.Speed * 0.25f + em.Gravity.y * 0.1f, 0.5f, 2.5f);
							m_TargetCameraFocus = glm::vec3(0.0f, focusY, 0.0f);
						}
					}
				}


				Wui::LiteralLabel(ctx, nameRect, em.Name, isSelected ? theme.Text : theme.TextMuted, theme.FontSizeSmall);
				Wui::Tooltip(ctx, nameRect, VfxTr("tip_rename_emitter", "Double-click to rename: ") + em.Name);
			}


			const Wui::WuiRect sRect { bx, buttonY, buttonSize, buttonSize };
			const bool isSolo = (m_EmitterSolo.size() > i && m_EmitterSolo[i]);
			if (Wui::ButtonEx(ctx, Wui::HashId(("vfx.out.solo." + std::to_string(i)).c_str()), sRect, "S", theme,
				true, isSolo, VfxTr("solo_tip", "Solo: preview only soloed emitters.")))
			{
				m_EmitterSolo[i] = !m_EmitterSolo[i]; UpdateLiveSimulationSettings();
			}
			if (isSolo)
			{
				Wui::LineSegment(ctx, { sRect.X, sRect.Y + sRect.H }, { sRect.X + sRect.W, sRect.Y + sRect.H }, theme.Warning, 2.0f);
			}
			const Wui::WuiRect mRect { bx + buttonSize + gap, buttonY, buttonSize, buttonSize };
			const bool isMute = (m_EmitterMute.size() > i && m_EmitterMute[i]);
			if (Wui::ButtonEx(ctx, Wui::HashId(("vfx.out.mute." + std::to_string(i)).c_str()), mRect, "M", theme,
				true, isMute, VfxTr("mute_tip", "Mute: hide this emitter in the preview.")))
			{
				m_EmitterMute[i] = !m_EmitterMute[i]; UpdateLiveSimulationSettings();
			}
			if (isMute)
			{
				Wui::LineSegment(ctx, { mRect.X, mRect.Y + mRect.H }, { mRect.X + mRect.W, mRect.Y + mRect.H }, theme.Danger, 2.0f);
			}
			const Wui::WuiRect lRect { bx + 2 * (buttonSize + gap), buttonY, buttonSize, buttonSize };
			const bool isLock = (m_EmitterLocked.size() > i && m_EmitterLocked[i]);
			if (Wui::ButtonEx(ctx, Wui::HashId(("vfx.out.lock." + std::to_string(i)).c_str()), lRect, "L", theme,
				true, isLock, VfxTr("lock_tip", "Lock or unlock this emitter's properties.")))
			{
				m_EmitterLocked[i] = !m_EmitterLocked[i];
			}
			if (isLock)
			{
				Wui::LineSegment(ctx, { lRect.X, lRect.Y + lRect.H }, { lRect.X + lRect.W, lRect.Y + lRect.H }, theme.Accent, 2.0f);
			}


			const auto binding = PanelTargets::Id(m_LoadedPath + "/" + em.Name);
			auto context = PanelTargets::Press(ctx, "vfx.out.context." + std::to_string(i), rowRect, binding);
			const auto nameId = PanelTargets::Id("vfx.out.name." + std::to_string(i));
			if (!isRenaming)
			{
				const auto nameContext = PanelTargets::ContextPress(ctx, nameId, nameRect, binding);
				if (nameContext.Pressed) context = nameContext;
			}
			const bool keyboard = ctx.Focus() == nameId && !isRenaming && !ctx.HasOpenPopup()
				&& !ctx.Modal() && !Wui::WuiTextFocus::Get().Active();
			const bool menuKey = keyboard && (ctx.WasKeyPressed(KeyCodes::Menu)
				|| (ctx.Input().Shift && ctx.WasKeyPressed(KeyCodes::F10)));
			if (context.Pressed || menuKey)
			{
				m_SelectedEmitterIndex = i;
				m_ContextMenuOpen = true;
				m_ContextMenuPos = menuKey ? glm::vec2(rowRect.X, rowRect.Y + rowRect.H) : context.PressPosition;
				m_ContextMenuTargetEmitter = i;
				ctx.Persist<std::string>(Wui::HashId("vfx.out.context.owner"), {}) = m_LoadedPath + "/" + em.Name;
				ctx.OpenPopup(Wui::HashId("vfx.out.context"));
				ctx.SetFocus(Wui::HashId("vfx.ctx.rename"));
			}
			else if (keyboard && ctx.WasKeyPressed(KeyCodes::F2))
			{
				m_RenamingEmitterIndex = static_cast<int>(i);
				ctx.Persist<std::string>(Wui::HashId("vfx.out.rename.draft"), {}) = em.Name;
				ctx.SetFocus(Wui::HashId("vfx.out.rename.field"));
				ctx.SetTextInputActive(true, true);
			}


			if (isSelected && summary)
			{
				const Wui::WuiRect modRow { listRect.X + theme.Pad, rowY + rowStep, listRect.W - 2 * theme.Pad, summaryStep };
				std::string shape;
				switch (em.EmitterType)
				{
					case ParticleEmitterType::Cone: shape = VfxTr("shape.cone", "Cone"); break;
					case ParticleEmitterType::Sphere: shape = VfxTr("shape.sphere", "Sphere"); break;
					case ParticleEmitterType::Box: shape = VfxTr("shape.box", "Box"); break;
					case ParticleEmitterType::Line: shape = VfxTr("shape.line", "Line"); break;
					case ParticleEmitterType::Circle: shape = VfxTr("shape.circle", "Circle"); break;
					default: shape = VfxTr("shape.point", "Point"); break;
				}
				std::ostringstream rate;
				rate << em.EmissionRate;
				Wui::LiteralLabel(ctx, modRow, VfxFmt("spawn_summary", "Spawn {rate} p/s | {shape} | Forces",
					{{"rate", rate.str()}, {"shape", shape}}), theme.TextMuted, theme.FontSizeCaption);
			}
		}
		Wui::EndScrollArea(ctx);
	}


	void ParticleEditorPanel::RenderContextMenu(Wui::WuiContext& ctx, const Wui::WuiTheme& theme)
	{
		if (!m_ContextMenuOpen) return;
		const auto popup = Wui::HashId("vfx.out.context");
		const size_t index = m_ContextMenuTargetEmitter;
		if (!ctx.IsPopupOpen(popup) || index >= m_Asset.Emitters.size()
			|| ctx.Persist<std::string>(Wui::HashId("vfx.out.context.owner"), {}) != m_LoadedPath + "/" + m_Asset.Emitters[index].Name)
		{
			ctx.ClosePopup(popup);
			m_ContextMenuOpen = false;
			return;
		}

		Wui::WuiRect panel;
		if (!Wui::BeginContextMenu(ctx, popup, m_ContextMenuPos, 192.0f, 6, &panel, theme)) return;
		const auto command = [&](const char* id, const std::string& label, const char* icon,
			bool enabled = true, bool danger = false, const char* shortcut = "") {
			return Wui::MenuCommand(ctx, Wui::HashId(id), Wui::ContextMenuNextItem(ctx, 24.0f),
				label, theme, icon, shortcut, enabled, danger);
		};
		auto renameLabel = VfxTr("ctx_rename", "Rename (F2)");
		const auto suffix = renameLabel.rfind(" (F2)");
		if (suffix != std::string::npos && suffix + 5 == renameLabel.size()) renameLabel.resize(suffix);
		const bool rename = command("vfx.ctx.rename", renameLabel, "rename", true, false, "F2");
		const bool clone = command("vfx.ctx.clone", VfxTr("ctx_clone", "Clone emitter"), "copy");
		Wui::AutoPopupSeparator(ctx, theme, 8.0f);
		const bool solo = command("vfx.ctx.solo", VfxTr("ctx_solo", "Solo"),
			index < m_EmitterSolo.size() && m_EmitterSolo[index] ? "checked" : "unchecked", index < m_EmitterSolo.size());
		const bool mute = command("vfx.ctx.mute", VfxTr("ctx_mute", "Mute"),
			index < m_EmitterMute.size() && m_EmitterMute[index] ? "checked" : "unchecked", index < m_EmitterMute.size());
		Wui::AutoPopupSeparator(ctx, theme, 8.0f);
		const bool up = command("vfx.ctx.up", VfxTr("ctx_move_up", "Move layer up"), "edit", index > 0);
		const bool canDelete = m_Asset.Emitters.size() > 1;
		const auto deleteRow = Wui::ContextMenuNextItem(ctx, 24.0f);
		const bool erase = Wui::MenuCommand(ctx, Wui::HashId("vfx.ctx.del"), deleteRow,
			VfxTr("ctx_delete", "Delete emitter"), theme, "remove", {}, canDelete, true);
		if (!canDelete && ctx.IsHovered(deleteRow))
			ctx.SetTooltip(VfxTr("status_cant_delete", "Keep at least one emitter layer."));
		const bool chosen = rename || clone || solo || mute || up || erase;
		if (chosen) ctx.ClosePopup(popup);
		Wui::EndContextMenu(ctx, popup, panel, theme);
		m_ContextMenuOpen = ctx.IsPopupOpen(popup);
		if (!m_ContextMenuOpen)
			ctx.SetFocus(PanelTargets::Id("vfx.out.name." + std::to_string(index)));
		if (!chosen) return;
		m_SelectedEmitterIndex = index;
		if (rename)
		{
			m_RenamingEmitterIndex = static_cast<int>(index);
			ctx.Persist<std::string>(Wui::HashId("vfx.out.rename.draft"), {}) = m_Asset.Emitters[index].Name;
			ctx.SetFocus(Wui::HashId("vfx.out.rename.field"));
			ctx.SetTextInputActive(true, true);
		}
		else if (clone) CloneSelectedEmitter();
		else if (solo || mute)
		{
			if (solo) m_EmitterSolo[index] = !m_EmitterSolo[index];
			else m_EmitterMute[index] = !m_EmitterMute[index];
			UpdateLiveSimulationSettings();
		}
		else if (up) MoveEmitterUp();
		else if (erase) DeleteSelectedEmitter();
	}

	void ParticleEditorPanel::RenderCustomModuleMenu(Wui::WuiContext& ctx, const Wui::WuiTheme& theme)
	{
		if (!m_CustomModuleMenuOpen) return;

		const float menuW = 270.0f;
		const float itemH = 24.0f;
		const float menuH = 68.0f + itemH * (std::max<size_t>(1, m_ProjectCustomModules.size()) + 1);
		const Wui::WuiRect menuRect { m_CustomModuleMenuPos.x, m_CustomModuleMenuPos.y, menuW, menuH };
		const Wui::WuiRect triggerBtnRect { m_CustomModuleMenuPos.x, m_CustomModuleMenuPos.y - 30.0f, 160.0f, 28.0f };
		PanelTargets::Menu menu(ctx, Wui::HashId("vfx.bar.mod_menu"), m_CustomModuleMenuOpen, menuRect, triggerBtnRect);
		if (!m_CustomModuleMenuOpen) return;
		Wui::BarSurface(ctx, menuRect, theme.PanelHeader, theme.BorderStrong);

		float my = menuRect.Y + 6.0f;

		const Wui::WuiRect newModItem { menuRect.X + 4.0f, my, menuRect.W - 8.0f, 22.0f };
		if (Wui::Button(ctx, Wui::HashId("vfx.bar.mod.new"), newModItem, VfxTr("menu_new_scratch", "+ 新建代码模块草稿"), theme))
		{
			m_CustomModuleMenuOpen = false;
			OpenCustomModuleEditor("(Custom Slang)");
			m_ViewMode = ParticleEditorViewMode::CustomModule;
		}
		my += 26.0f;

		const Wui::WuiRect manageItem { menuRect.X + 4.0f, my, menuRect.W - 8.0f, 22.0f };
		if (Wui::Button(ctx, Wui::HashId("vfx.bar.mod.manage"), manageItem, VfxTr("menu_manage_modules", "管理工程全部代码模块..."), theme))
		{
			m_CustomModuleMenuOpen = false;
			m_ViewMode = ParticleEditorViewMode::CustomModule;
		}
		my += 28.0f;

		std::string modLabel = VfxFmt("menu_global_modules", "--- 工程全局自定义模块 ({count}) ---", {{"count", std::to_string(m_ProjectCustomModules.size())}});
		Wui::Label(ctx, { menuRect.X + 8.0f, my + 3.0f }, modLabel, theme.Accent, 9.5f);
		my += 20.0f;

		if (m_ProjectCustomModules.empty())
		{
			Wui::Label(ctx, { menuRect.X + 12.0f, my + 3.0f }, VfxTr("menu_no_modules", "(暂无自定义模块，点击上方新建)"), theme.TextMuted, 9.5f);
		}
		else
		{
			for (size_t i = 0; i < m_ProjectCustomModules.size(); ++i)
			{
				const auto& mod = m_ProjectCustomModules[i];
				const Wui::WuiRect modItem { menuRect.X + 4.0f, my, menuRect.W - 8.0f, 22.0f };
				std::string btnText = "[★] " + mod.Name;
				if (Wui::Button(ctx, Wui::HashId(("vfx.bar.mod_sel_" + std::to_string(i)).c_str()), modItem, btnText.c_str(), theme))
				{
					m_CustomModuleMenuOpen = false;
					OpenExistingCustomModule(i);
					m_ViewMode = ParticleEditorViewMode::CustomModule;
				}
				my += 24.0f;
			}
		}
	}


	// =========================================================================
	// =========================================================================


	void ParticleEditorPanel::RenderOrientationGimbal(Wui::WuiContext& ctx, const Wui::WuiRect& vpRect, const glm::mat4& viewMat, const Wui::WuiTheme& theme)
	{
		(void)theme;
		const glm::vec2 gimbalCenter { vpRect.X + vpRect.W - 45.0f, vpRect.Y + 52.0f };
		const float gimbalRadius = 24.0f;


		const Wui::WuiRect discRect { gimbalCenter.x - gimbalRadius - 6.0f, gimbalCenter.y - gimbalRadius - 6.0f, (gimbalRadius + 6.0f) * 2.0f, (gimbalRadius + 6.0f) * 2.0f };
		Wui::BarSurface(ctx, discRect, theme.CardBg, theme.Border);


		const glm::mat3 viewRot = glm::mat3(viewMat);


		struct AxisDef {
			const char* Name;
			glm::vec3 WorldDir;
			Wui::WuiColor Color;
			float SnapYaw;
			float SnapPitch;
			glm::vec3 CamVec;
			glm::vec2 ScreenEnd;
		} axes[] = {
			{ "X", glm::vec3(1.0f, 0.0f, 0.0f), theme.AxisX, 1.5708f, 0.0f, glm::vec3(0.0f), glm::vec2(0.0f) },
			{ "Y", glm::vec3(0.0f, 1.0f, 0.0f), theme.AxisY, 0.0f, 1.45f, glm::vec3(0.0f), glm::vec2(0.0f) },
			{ "Z", glm::vec3(0.0f, 0.0f, 1.0f), theme.AxisZ, 0.0f, 0.0f, glm::vec3(0.0f), glm::vec2(0.0f) }
		};


		for (int a = 0; a < 3; ++a)
		{
			axes[a].CamVec = viewRot * axes[a].WorldDir;
			axes[a].ScreenEnd = gimbalCenter + glm::vec2(axes[a].CamVec.x, -axes[a].CamVec.y) * gimbalRadius;
		}


		int order[3] = { 0, 1, 2 };
		std::sort(order, order + 3, [&](int a, int b) { return axes[a].CamVec.z < axes[b].CamVec.z; });


		for (int idx = 0; idx < 3; ++idx)
		{
			int a = order[idx];
			const auto& ax = axes[a];


			Wui::LineSegment(ctx, gimbalCenter, ax.ScreenEnd, ax.Color, 2.0f);


			const Wui::WuiRect handleRect { ax.ScreenEnd.x - 7.0f, ax.ScreenEnd.y - 7.0f, 14.0f, 14.0f };
			const bool isHover = ctx.IsHovered(handleRect);
			Wui::BarSurface(ctx, handleRect, isHover ? theme.TextBright : ax.Color, ax.Color);
			Wui::Label(ctx, { handleRect.X + 3.0f, handleRect.Y + 1.0f }, ax.Name, theme.CardBg, 9.0f);
			Wui::Tooltip(ctx, handleRect, VfxFmt("vp_axis_tip", "Align to the +{axis} axis.", {{"axis", ax.Name}}));


			if (PanelTargets::Action(ctx, "vfx.gimbal." + std::to_string(a),
				Wui::IntersectRect(vpRect, handleRect), ax.Name, theme).Activated)
			{
				m_OrbitYaw = ax.SnapYaw;
				m_OrbitPitch = ax.SnapPitch;
				m_IsOrbiting = false;
				m_IsPanning = false;
			}
		}


		const Wui::WuiRect centerRect { gimbalCenter.x - 4.0f, gimbalCenter.y - 4.0f, 8.0f, 8.0f };
		if (PanelTargets::Action(ctx, "vfx.gimbal.center", centerRect, VfxTr("vp_reset", "Reset View"), theme).Activated)
		{
			m_OrbitYaw = 0.785f;
			m_OrbitPitch = 0.45f;
			m_IsOrbiting = false;
			m_IsPanning = false;
		}
	}


	// =========================================================================
	// =========================================================================

	void ParticleEditorPanel::ResetCamera()
	{
		m_OrbitYaw = 0.785f;
		m_OrbitPitch = 0.45f;
		m_CameraDistance = 6.0f;
		m_CameraFocus = glm::vec3(0.0f, 1.0f, 0.0f);
		m_TargetCameraFocus = glm::vec3(0.0f, 1.0f, 0.0f);
		m_IsOrbiting = false;
		m_IsPanning = false;
		m_IsDraggingGizmo = false;
		m_ActiveGizmoHandle = -1;
		m_StatusFeedback = VfxTr("status_camera_reset", "Viewport camera reset.");
	}

	void ParticleEditorPanel::FocusSelectedEmitter()
	{
		if (m_SelectedEmitterIndex >= m_Asset.Emitters.size())
			return;

		const auto& em = m_Asset.Emitters[m_SelectedEmitterIndex];
		glm::vec3 focusPoint(0.0f, 1.0f, 0.0f);
		float targetDist = 6.0f;

		if (m_SelectedEmitterIndex < m_LivePools.size() && m_LivePools[m_SelectedEmitterIndex]->ActiveCount() > 0)
		{
			glm::vec3 minP(1e9f);
			glm::vec3 maxP(-1e9f);
			for (const auto& p : m_LivePools[m_SelectedEmitterIndex]->GetParticles())
			{
				if (!p.Active) continue;
				minP = glm::min(minP, p.Position);
				maxP = glm::max(maxP, p.Position);
			}
			focusPoint = (minP + maxP) * 0.5f;
			const float extent = glm::length(maxP - minP);
			targetDist = std::clamp(extent * 1.5f, 2.5f, 40.0f);
		}
		else
		{
			EnsurePerEmitterState();
			const auto& ext = m_EmitterExtended[m_SelectedEmitterIndex];
			if (em.EmitterType == ParticleEmitterType::Cone)
			{
				focusPoint = glm::vec3(0.0f, ext.ConeHeight * 0.5f, 0.0f);
				targetDist = std::clamp(ext.ConeHeight * 2.2f, 3.0f, 20.0f);
			}
			else if (em.EmitterType == ParticleEmitterType::Sphere || em.EmitterType == ParticleEmitterType::Circle)
			{
				focusPoint = glm::vec3(0.0f, 0.0f, 0.0f);
				targetDist = std::clamp(ext.SphereRadius * 3.0f, 3.0f, 25.0f);
			}
			else if (em.EmitterType == ParticleEmitterType::Box)
			{
				focusPoint = glm::vec3(0.0f, 0.0f, 0.0f);
				targetDist = std::clamp(glm::length(ext.BoxExtents) * 2.2f, 3.0f, 25.0f);
			}
			else
			{
				const float focusY = std::clamp(em.Speed * 0.25f + em.Gravity.y * 0.1f, 0.5f, 2.5f);
				focusPoint = glm::vec3(0.0f, focusY, 0.0f);
				targetDist = 6.0f;
			}
		}

		m_TargetCameraFocus = focusPoint;
		m_CameraDistance = targetDist;
		m_StatusFeedback = VfxFmt("status_focused", "Focused on emitter: {name}", {{"name", em.Name}});
	}

	// =========================================================================
	// =========================================================================

	void ParticleEditorPanel::RenderViewport(Wui::WuiContext& ctx, const Wui::WuiRect& vpRect, const Wui::WuiTheme& theme, PanelHost& host)
	{
		(void)host;
		Wui::BarSurface(ctx, vpRect, theme.WindowBg, theme.Border);

		const std::array<std::string, 9> viewLabels {{
			"3D", VfxTr("vp_top", "Top"), VfxTr("vp_front", "Front"), VfxTr("vp_side", "Side"),
			m_DisplayMode == ParticleViewportDisplayMode::Unlit ? VfxTr("vp_unlit", "Unlit") : VfxTr("vp_lit", "Lit"),
			VfxTr("vp_heatmap_off", "Heatmap"), VfxTr("vp_bounds_off", "Bounds"),
			VfxTr("vp_focus", "Focus (F)"), VfxTr("vp_reset", "Reset View")
		}};
		const float pad = theme.Pad, gap = theme.PadSmall;
		const glm::vec2 gimbalCenter { vpRect.X + vpRect.W - 45.0f, vpRect.Y + 52.0f };
		const float gimbalRadius = 24.0f;
		const Wui::WuiRect gimbalRect { gimbalCenter.x - gimbalRadius - 8.0f, gimbalCenter.y - gimbalRadius - 8.0f, (gimbalRadius + 8.0f) * 2.0f, (gimbalRadius + 8.0f) * 2.0f };
		float idealWidth = gap;
		for (const auto& text : viewLabels)
			idealWidth += std::ceil(ctx.MeasureTextWidth(text, theme.FontSizeTitle)) + 2 * pad + gap;
		const float islandW = std::max(1.f, std::min(idealWidth, gimbalRect.X - vpRect.X - 2 * pad));
		Wui::WuiRect vIsland {gimbalRect.X - pad - islandW, vpRect.Y + gap, islandW, 0};
		VfxToolRow viewTools(ctx, theme, vIsland);
		std::array<Wui::WuiRect, 9> viewButtons;
		for (size_t i = 0; i < viewButtons.size(); ++i) viewButtons[i] = viewTools.Button(viewLabels[i]);
		vIsland.H = viewTools.Bottom() - vIsland.Y;
		const float hintBarW = std::min(600.f, vpRect.W - 2 * pad);
		const Wui::WuiRect hintBarRect {vpRect.X + pad, vpRect.Y + vpRect.H - 24, hintBarW, 20};
		const bool hudBeside = vIsland.X - vpRect.X >= 280 + 2 * pad;
		const float hudY = hudBeside ? vpRect.Y + gap : viewTools.Bottom() + gap;
		const float hudW = hudBeside ? vIsland.X - vpRect.X - 2 * pad : gimbalRect.X - vpRect.X - 2 * pad;
		const Wui::WuiRect hudRect {vpRect.X + pad, hudY, std::min(352.f, std::max(0.f, hudW)),
			std::clamp(hintBarRect.Y - hudY - gap, 0.f, 72.f)};

		const bool isVpHovered = ctx.IsHovered(vpRect);
		const glm::vec2 mousePos = ctx.Input().MousePos;
		const bool isMouseOverViewportUI = isVpHovered && (vIsland.Contains(mousePos) || gimbalRect.Contains(mousePos) || hudRect.Contains(mousePos) || hintBarRect.Contains(mousePos));

		glm::vec3 camRight(1.0f, 0.0f, 0.0f);
		glm::vec3 camUp(0.0f, 1.0f, 0.0f);
		glm::vec3 camForward(0.0f, 0.0f, -1.0f);
		ViewChrome::OrbitBasis(m_OrbitYaw, m_OrbitPitch, &camRight, &camUp, &camForward);

		const glm::vec3 eye = m_CameraFocus - camForward * m_CameraDistance;
		const glm::mat4 view = glm::lookAt(eye, m_CameraFocus, glm::vec3(0.0f, 1.0f, 0.0f));
		const float aspect = std::max(0.1f, vpRect.W / std::max(1.0f, vpRect.H));
		const glm::mat4 proj = glm::perspective(glm::radians(45.0f), aspect, 0.1f, 1000.0f);
		const glm::mat4 vpMat = proj * view;

		auto projectPoint = [&](const glm::vec3& p, glm::vec2& outScreen) -> bool {
			const glm::vec4 clip = vpMat * glm::vec4(p, 1.0f);
			if (clip.w <= 0.05f) return false;
			const float invW = 1.0f / clip.w;
			const float ndcX = clip.x * invW;
			const float ndcY = clip.y * invW;
			outScreen.x = vpRect.X + (ndcX * 0.5f + 0.5f) * vpRect.W;
			outScreen.y = vpRect.Y + (-ndcY * 0.5f + 0.5f) * vpRect.H;
			return true;
		};

		auto drawProjectedSegment = [&](const glm::vec3& worldA, const glm::vec3& worldB, const Wui::WuiColor& col, float thickness) {
			constexpr float kMinW = 0.05f;
			glm::vec4 a = vpMat * glm::vec4(worldA, 1.0f);
			glm::vec4 b = vpMat * glm::vec4(worldB, 1.0f);

			if (a.w < kMinW && b.w < kMinW)
				return;

			if (a.w < kMinW)
			{
				const float t = (kMinW - a.w) / (b.w - a.w);
				a = glm::mix(a, b, t);
			}
			else if (b.w < kMinW)
			{
				const float t = (kMinW - b.w) / (a.w - b.w);
				b = glm::mix(b, a, t);
			}

			const glm::vec3 ndcA = glm::vec3(a) / a.w;
			const glm::vec3 ndcB = glm::vec3(b) / b.w;

			glm::vec2 s0 {
				vpRect.X + (ndcA.x * 0.5f + 0.5f) * vpRect.W,
				vpRect.Y + (-ndcA.y * 0.5f + 0.5f) * vpRect.H
			};
			glm::vec2 s1 {
				vpRect.X + (ndcB.x * 0.5f + 0.5f) * vpRect.W,
				vpRect.Y + (-ndcB.y * 0.5f + 0.5f) * vpRect.H
			};

			if (std::isnan(s0.x) || std::isnan(s0.y) || std::isnan(s1.x) || std::isnan(s1.y))
				return;

			if (ClipLineSegment2D(s0, s1, vpRect.X, vpRect.X + vpRect.W, vpRect.Y, vpRect.Y + vpRect.H))
			{
				Wui::LineSegment(ctx, s0, s1, col, thickness);
			}
		};

		auto drawProjectedCircle = [&](const glm::vec3& center, float radius, const glm::vec3& normal, const Wui::WuiColor& col, float thickness, int segs) {
			glm::vec3 u(1.0f, 0.0f, 0.0f);
			if (std::abs(normal.y) > 0.9f) u = glm::vec3(1.0f, 0.0f, 0.0f);
			else u = glm::normalize(glm::cross(normal, glm::vec3(0.0f, 1.0f, 0.0f)));
			const glm::vec3 v = glm::normalize(glm::cross(normal, u));
			for (int s = 0; s < segs; ++s)
			{
				const float a0 = static_cast<float>(s) * 6.2831853f / static_cast<float>(segs);
				const float a1 = static_cast<float>(s + 1) * 6.2831853f / static_cast<float>(segs);
				const glm::vec3 p0 = center + radius * (std::cos(a0) * u + std::sin(a0) * v);
				const glm::vec3 p1 = center + radius * (std::cos(a1) * u + std::sin(a1) * v);
				drawProjectedSegment(p0, p1, col, thickness);
			}
		};

		struct GizmoHandleItem
		{
			int Id;
			glm::vec3 WorldPos;
			glm::vec3 DragDir;
			float InitialVal;
			Wui::WuiColor Color;
			std::string Tooltip;
			const char* Label;
			float MinVal;
			float MaxVal;
			bool IsAngle;
		};
		std::vector<GizmoHandleItem> handles;

		if (m_SelectedEmitterIndex < m_Asset.Emitters.size())
		{
			const auto& curEm = m_Asset.Emitters[m_SelectedEmitterIndex];
			EnsurePerEmitterState();
			auto& ext = m_EmitterExtended[m_SelectedEmitterIndex];

			const VfxModule* activeSpawnMod = nullptr;
			for (const auto& mod : curEm.Modules)
			{
				if (mod.Enabled && (mod.Id == "mod.spawn.cone" || mod.Id == "mod.spawn.sphere" || mod.Id == "mod.spawn.box" || mod.Id == "mod.spawn.point"))
				{
					activeSpawnMod = &mod;
					break;
				}
			}

			if (activeSpawnMod)
			{
				if (activeSpawnMod->Id == "mod.spawn.cone")
				{
					float cRadius = activeSpawnMod->GetFloat("ConeRadius", 0.5f);
					float cAngle = activeSpawnMod->GetFloat("ConeAngle", 30.0f);
					const float rBase = std::max(0.01f, cRadius);
					const float h = 1.5f;
					const float halfAngleRad = glm::radians(std::clamp(cAngle * 0.5f, 0.0f, 85.0f));
					const float rTop = rBase + h * std::tan(halfAngleRad);

					char buf[64];
					std::snprintf(buf, sizeof(buf), ": %.2fm", rBase);
					handles.push_back({
						static_cast<int>(ParticleGizmoHandleId::ConeBaseRadius),
						glm::vec3(rBase, 0.0f, 0.0f),
						glm::vec3(1.0f, 0.0f, 0.0f),
						rBase,
						theme.Warning,
						buf,
						"R",
						0.01f, 20.0f, false
					});

					std::snprintf(buf, sizeof(buf), "Cone angle: %.1f deg (drag to adjust)", cAngle);
					handles.push_back({
						static_cast<int>(ParticleGizmoHandleId::ConeTopAngle),
						glm::vec3(rTop, h, 0.0f),
						glm::vec3(1.0f, 0.0f, 0.0f),
						cAngle,
						theme.Info,
						buf,
						"A",
						0.0f, 120.0f, true
					});
				}
				else if (activeSpawnMod->Id == "mod.spawn.sphere")
				{
					float spR = std::max(0.05f, activeSpawnMod->GetFloat("SphereRadius", 1.0f));
					char buf[64];
					std::snprintf(buf, sizeof(buf), ": %.2fm", spR);
					handles.push_back({
						static_cast<int>(ParticleGizmoHandleId::SphereRadiusX),
						glm::vec3(spR, 0.0f, 0.0f),
						glm::vec3(1.0f, 0.0f, 0.0f),
						spR,
						theme.Info,
						buf,
						"R",
						0.05f, 30.0f, false
					});
				}
				else if (activeSpawnMod->Id == "mod.spawn.box")
				{
					glm::vec3 e(1.0f);
					const auto* pB = activeSpawnMod->FindParam("BoxExtents");
					if (pB) e = glm::max(glm::vec3(pB->VecVal), glm::vec3(0.05f));
					handles.push_back({
						static_cast<int>(ParticleGizmoHandleId::BoxExtentPosX),
						glm::vec3(e.x, 0.0f, 0.0f),
						glm::vec3(1.0f, 0.0f, 0.0f),
						e.x,
						theme.AxisX,
						"Bounding box width X (drag to adjust)",
						"X",
						0.05f, 30.0f, false
					});
				}
			}
		}

		const auto document = PanelTargets::Id(m_LoadedPath);
		const auto orbit = PanelTargets::Drag(ctx, "vfx.viewport", vpRect, "Particle preview", document);
		const auto right = PanelTargets::Drag(ctx, "vfx.viewport", vpRect, {}, document, 1);
		const auto middle = PanelTargets::Drag(ctx, "vfx.viewport", vpRect, {}, document, 2);
		PanelTargets::Input gizmo;
		int capturedHandle = -1;
		for (const auto& h : handles)
		{
			glm::vec2 point;
			if (!projectPoint(h.WorldPos, point)) continue;
			const auto drag = PanelTargets::Drag(ctx, "vfx.gizmo." + std::to_string(h.Id),
				PanelTargets::Around(point, 12.0f, vpRect), h.Tooltip, PanelTargets::Id(m_LoadedPath + "/"
					+ std::to_string(m_SelectedEmitterIndex) + "/" + m_Asset.Emitters[m_SelectedEmitterIndex].Name));
			if (drag.Pressed || PanelTargets::Tracking(drag))
			{
				gizmo = drag;
				capturedHandle = h.Id;
			}
		}
		// Keep padding, readouts and the compass above the camera and handles.
		for (int button = 0; button < 3; ++button)
		{
			PanelTargets::Press(ctx, "vfx.overlay.tools", vIsland, document, button);
			PanelTargets::Press(ctx, "vfx.overlay.gimbal", gimbalRect, document, button);
			PanelTargets::Press(ctx, "vfx.overlay.hud", hudRect, document, button);
			PanelTargets::Press(ctx, "vfx.overlay.hint", hintBarRect, document, button);
		}
		int hoveredHandleId = -1;
		float closestDistSq = 144.0f;
		if (!m_IsOrbiting && !m_IsPanning && isVpHovered && !isMouseOverViewportUI)
		{
			for (const auto& h : handles)
			{
				glm::vec2 sp;
				if (projectPoint(h.WorldPos, sp))
				{
					const float dSq = glm::dot(mousePos - sp, mousePos - sp);
					if (dSq < closestDistSq)
					{
						closestDistSq = dSq;
						hoveredHandleId = h.Id;
					}
				}
			}
		}
		m_HoveredGizmoHandle = hoveredHandleId;

		if (gizmo.Pressed)
		{
			m_IsDraggingGizmo = true;
			m_ActiveGizmoHandle = capturedHandle;
			m_GizmoDragStartPos = gizmo.PressPosition;
			PushUndoSnapshot();
			for (const auto& h : handles)
			{
				if (h.Id == m_ActiveGizmoHandle)
				{
					m_GizmoDragInitialParam = h.InitialVal;
					break;
				}
			}
		}

		if (m_IsDraggingGizmo)
		{
			if (PanelTargets::Tracking(gizmo) && m_ActiveGizmoHandle == capturedHandle)
			{
				const GizmoHandleItem* activeItem = nullptr;
				for (const auto& h : handles)
				{
					if (h.Id == m_ActiveGizmoHandle)
					{
						activeItem = &h;
						break;
					}
				}

				if (activeItem && m_SelectedEmitterIndex < m_Asset.Emitters.size())
				{
					auto& curEm = m_Asset.Emitters[m_SelectedEmitterIndex];
					VfxModule* activeSpawnMod = nullptr;
					for (auto& mod : curEm.Modules)
					{
						if (mod.Enabled && (mod.Id == "mod.spawn.cone" || mod.Id == "mod.spawn.sphere" || mod.Id == "mod.spawn.box"))
						{
							activeSpawnMod = &mod;
							break;
						}
					}

					glm::vec2 s0, s1;
					projectPoint(activeItem->WorldPos, s0);
					projectPoint(activeItem->WorldPos + activeItem->DragDir, s1);
					const glm::vec2 dir = s1 - s0;
					const float len = glm::length(dir);
					float proj = 0.0f;
					if (len > 1e-4f)
					{
						proj = glm::dot(PanelTargets::Position(gizmo, ctx) - m_GizmoDragStartPos, dir / len);
					}
					else
					{
						const glm::vec2 d = PanelTargets::Position(gizmo, ctx) - m_GizmoDragStartPos;
						proj = d.x - d.y;
					}

					if (activeSpawnMod)
					{
						if (activeItem->IsAngle)
						{
							const float deltaAngle = proj * 0.35f;
							float newAng = std::clamp(m_GizmoDragInitialParam + deltaAngle, activeItem->MinVal, activeItem->MaxVal);
							activeSpawnMod->SetFloat("ConeAngle", newAng);
						}
						else
						{
							const float deltaDist = proj * (m_CameraDistance * 0.0025f);
							const float newVal = std::clamp(m_GizmoDragInitialParam + deltaDist, activeItem->MinVal, activeItem->MaxVal);
							switch (static_cast<ParticleGizmoHandleId>(activeItem->Id))
							{
							case ParticleGizmoHandleId::ConeBaseRadius:
								activeSpawnMod->SetFloat("ConeRadius", newVal);
								break;
							case ParticleGizmoHandleId::SphereRadiusX:
							case ParticleGizmoHandleId::SphereRadiusY:
							case ParticleGizmoHandleId::SphereRadiusZ:
								activeSpawnMod->SetFloat("SphereRadius", newVal);
								break;
							case ParticleGizmoHandleId::BoxExtentPosX:
								if (auto* pB = activeSpawnMod->FindParam("BoxExtents"))
									pB->VecVal.x = newVal;
								break;
							default:
								break;
							}
						}
						MarkChanged();
						SyncSimulationFromAsset();
					}
				}
			}
			if (!gizmo.Held)
			{
				m_IsDraggingGizmo = false;
				m_ActiveGizmoHandle = -1;
			}
		}

		if (isVpHovered && !isMouseOverViewportUI && ctx.Input().Wheel != 0.0f)
		{
			const float zoomStep = std::max(0.08f, m_CameraDistance * 0.12f);
			m_CameraDistance = std::clamp(m_CameraDistance - ctx.Input().Wheel * zoomStep, 0.5f, 60.0f);
		}

		const auto& camera = middle.Pressed || PanelTargets::Tracking(middle) ? middle
			: right.Pressed || PanelTargets::Tracking(right) ? right : orbit;
		if (!m_IsDraggingGizmo && camera.Pressed)
		{
			m_IsPanning = middle.Pressed || (right.Pressed && ctx.Input().Shift);
			m_IsOrbiting = !m_IsPanning && (right.Pressed || (orbit.Pressed && ctx.Input().Alt));
			m_LastMousePos = camera.PressPosition;
		}
		if ((m_IsOrbiting || m_IsPanning) && PanelTargets::Tracking(camera))
		{
			const auto position = PanelTargets::Position(camera, ctx);
			const glm::vec2 delta = position - m_LastMousePos;
			m_LastMousePos = position;
			if (m_IsOrbiting)
				ViewChrome::ApplyOrbitDrag(m_OrbitYaw, m_OrbitPitch, delta);
			else
			{
				const glm::vec3 panDelta = (-camRight * delta.x + camUp * delta.y) * (m_CameraDistance * 0.0015f);
				m_CameraFocus += panDelta;
				m_TargetCameraFocus = m_CameraFocus;
			}
		}
		if (!camera.Held) m_IsOrbiting = m_IsPanning = false;

		if (isVpHovered && !ctx.IsTextInputActive() && !ctx.Input().WantKeyboard && ctx.WasKeyPressed(KeyCodes::F))
		{
			FocusSelectedEmitter();
		}

		if (m_IsOrbiting || m_IsPanning || m_IsDraggingGizmo || m_HoveredGizmoHandle != -1)
		{
			ctx.SetCursor(Wui::WuiCursor::Hand);
		}
		else if (isVpHovered)
		{
			ctx.SetCursor(Wui::WuiCursor::Arrow);
		}

		// =========================================================================
		struct ParticleDrawItem
		{
			glm::vec3 Position;
			glm::vec4 Color;
			glm::vec2 Size;
			float CamDistSq;
			ParticleBlendMode BlendMode;
			ParticleRenderMode FacingMode;
		};

		std::vector<ParticleDrawItem> drawItems;
		size_t totalActiveParticles = 0;
		size_t activeEmitterCount = 0;
		glm::vec3 minAABB(1e9f);
		glm::vec3 maxAABB(-1e9f);

		for (size_t l = 0; l < m_LivePools.size(); ++l)
		{
			if (!IsEmitterActive(l)) continue;
			activeEmitterCount++;
			const auto& pool = m_LivePools[l];
			totalActiveParticles += pool->ActiveCount();
			const auto& em = m_Asset.Emitters[l];

			for (const auto& p : pool->GetParticles())
			{
				if (!p.Active) continue;
				minAABB = glm::min(minAABB, p.Position);
				maxAABB = glm::max(maxAABB, p.Position);

				const float distSq = glm::dot(eye - p.Position, eye - p.Position);
				drawItems.push_back({ p.Position, p.Color, p.Size, distSq, em.Material.BlendMode, em.FacingMode });
			}
		}

		EnsurePreviewResources();
		if (m_PreviewRenderer && m_PreviewScene)
		{
			const uint32_t targetW = std::max(1u, static_cast<uint32_t>(vpRect.W));
			const uint32_t targetH = std::max(1u, static_cast<uint32_t>(vpRect.H));
			m_PreviewRenderer->OnResize(targetW, targetH);

			SceneRendererOptions options;
			options.ShowGrid = true;
			Camera previewCam(proj);
			ParticleAssetPreviewScope scope(m_PreviewParticles, m_PreviewAssets);
			m_PreviewRenderer->BeginScene(m_PreviewScene.get(), options);
			m_PreviewRenderer->SubmitScene(previewCam, glm::inverse(view));
			m_PreviewRenderer->EndScene();

			const Rhi::Handle<Rhi::Texture>& color = m_PreviewRenderer->GetColorTexture();
			if (!m_PendingPreviewCapture.empty() && color)
			{
				Renderer::CaptureTexture(m_PendingPreviewCapture, color,
					static_cast<uint32_t>(vpRect.W), static_cast<uint32_t>(vpRect.H));
				WLD_CORE_INFO("[ai] vfx preview capture written: {0}", m_PendingPreviewCapture);
				m_PendingPreviewCapture.clear();
			}
			if (color)
			{
				Wui::WuiTextureRegistry& registry = Wui::WuiTextureRegistry::Get();
				if (m_UiTextureGeneration != registry.Generation())
				{
					m_UiTextureGeneration = registry.Generation();
					m_PreviewTextureId = 0;
				}
				if (m_PreviewTextureId == 0)
				{
					m_PreviewTextureId = registry.Register(color);
					m_CurrentRenderedTexture = color;
				}
				else if (m_CurrentRenderedTexture != color)
				{
					registry.Update(m_PreviewTextureId, color);
					m_CurrentRenderedTexture = color;
				}
			}

			if (m_PreviewTextureId != 0)
			{
				Wui::Image(ctx, vpRect, m_PreviewTextureId, ViewChrome::kPreviewImageUv, theme);
			}
		}

		if (m_HeatmapMode)
		{
			for (const auto& item : drawItems)
			{
				glm::vec2 pScreen;
				if (projectPoint(item.Position, pScreen))
				{
					const glm::vec4 clip = vpMat * glm::vec4(item.Position, 1.0f);
					const float pSize = std::clamp(item.Size.x * 320.0f / clip.w, 3.0f, 32.0f);
					const Wui::WuiRect pRect { pScreen.x - pSize * 0.5f, pScreen.y - pSize * 0.5f, pSize, pSize };
					Wui::BarSurface(ctx, pRect, { 1.0f, 0.15f, 0.15f, 0.22f }, { 1.0f, 0.15f, 0.15f, 0.22f });
				}
			}
		}

		if (m_BoundsMode && totalActiveParticles > 0)
		{
			const Wui::WuiColor boundsCol { 0.2f, 0.9f, 0.85f, 0.8f };
			drawProjectedSegment(glm::vec3(minAABB.x, minAABB.y, minAABB.z), glm::vec3(maxAABB.x, minAABB.y, minAABB.z), boundsCol, 1.2f);
			drawProjectedSegment(glm::vec3(maxAABB.x, minAABB.y, minAABB.z), glm::vec3(maxAABB.x, minAABB.y, maxAABB.z), boundsCol, 1.2f);
			drawProjectedSegment(glm::vec3(maxAABB.x, minAABB.y, maxAABB.z), glm::vec3(minAABB.x, minAABB.y, maxAABB.z), boundsCol, 1.2f);
			drawProjectedSegment(glm::vec3(minAABB.x, minAABB.y, maxAABB.z), glm::vec3(minAABB.x, minAABB.y, minAABB.z), boundsCol, 1.2f);

			drawProjectedSegment(glm::vec3(minAABB.x, maxAABB.y, minAABB.z), glm::vec3(maxAABB.x, maxAABB.y, minAABB.z), boundsCol, 1.2f);
			drawProjectedSegment(glm::vec3(maxAABB.x, maxAABB.y, minAABB.z), glm::vec3(maxAABB.x, maxAABB.y, maxAABB.z), boundsCol, 1.2f);
			drawProjectedSegment(glm::vec3(maxAABB.x, maxAABB.y, maxAABB.z), glm::vec3(minAABB.x, maxAABB.y, maxAABB.z), boundsCol, 1.2f);
			drawProjectedSegment(glm::vec3(minAABB.x, maxAABB.y, maxAABB.z), glm::vec3(minAABB.x, maxAABB.y, minAABB.z), boundsCol, 1.2f);

			drawProjectedSegment(glm::vec3(minAABB.x, minAABB.y, minAABB.z), glm::vec3(minAABB.x, maxAABB.y, minAABB.z), boundsCol, 1.2f);
			drawProjectedSegment(glm::vec3(maxAABB.x, minAABB.y, minAABB.z), glm::vec3(maxAABB.x, maxAABB.y, minAABB.z), boundsCol, 1.2f);
			drawProjectedSegment(glm::vec3(maxAABB.x, minAABB.y, maxAABB.z), glm::vec3(maxAABB.x, maxAABB.y, maxAABB.z), boundsCol, 1.2f);
			drawProjectedSegment(glm::vec3(minAABB.x, minAABB.y, maxAABB.z), glm::vec3(minAABB.x, maxAABB.y, maxAABB.z), boundsCol, 1.2f);
		}

		// =========================================================================
		// =========================================================================
		const Wui::WuiColor gizmoWireCol { 0.95f, 0.85f, 0.20f, 0.85f };
		if (m_SelectedEmitterIndex < m_Asset.Emitters.size())
		{
			const auto& curEm = m_Asset.Emitters[m_SelectedEmitterIndex];
			EnsurePerEmitterState();
			const auto& ext = m_EmitterExtended[m_SelectedEmitterIndex];

			const VfxModule* activeSpawnMod = nullptr;
			for (const auto& mod : curEm.Modules)
			{
				if (mod.Enabled && (mod.Id == "mod.spawn.cone" || mod.Id == "mod.spawn.sphere" || mod.Id == "mod.spawn.box" || mod.Id == "mod.spawn.point"))
				{
					activeSpawnMod = &mod;
					break;
				}
			}

			if (activeSpawnMod)
			{
				if (activeSpawnMod->Id == "mod.spawn.cone")
				{
					const float rBase = std::max(0.01f, activeSpawnMod->GetFloat("ConeRadius", 0.5f));
					const float cAngle = activeSpawnMod->GetFloat("ConeAngle", 30.0f);
					const float h = 1.5f;
					const float halfAngleRad = glm::radians(std::clamp(cAngle * 0.5f, 0.0f, 85.0f));
					const float rTop = rBase + h * std::tan(halfAngleRad);

					drawProjectedCircle(glm::vec3(0.0f, 0.0f, 0.0f), rBase, glm::vec3(0.0f, 1.0f, 0.0f), gizmoWireCol, 1.5f, 24);
					drawProjectedCircle(glm::vec3(0.0f, h, 0.0f), rTop, glm::vec3(0.0f, 1.0f, 0.0f), gizmoWireCol, 1.5f, 24);

					drawProjectedSegment(glm::vec3(rBase, 0.0f, 0.0f), glm::vec3(rTop, h, 0.0f), gizmoWireCol, 1.2f);
					drawProjectedSegment(glm::vec3(-rBase, 0.0f, 0.0f), glm::vec3(-rTop, h, 0.0f), gizmoWireCol, 1.2f);
					drawProjectedSegment(glm::vec3(0.0f, 0.0f, rBase), glm::vec3(0.0f, h, rTop), gizmoWireCol, 1.2f);
					drawProjectedSegment(glm::vec3(0.0f, 0.0f, -rBase), glm::vec3(0.0f, h, -rTop), gizmoWireCol, 1.2f);
				}
				else if (activeSpawnMod->Id == "mod.spawn.sphere")
				{
					const float spR = std::max(0.05f, activeSpawnMod->GetFloat("SphereRadius", 1.0f));
					drawProjectedCircle(glm::vec3(0.0f), spR, glm::vec3(0.0f, 1.0f, 0.0f), gizmoWireCol, 1.4f, 24);
					drawProjectedCircle(glm::vec3(0.0f), spR, glm::vec3(0.0f, 0.0f, 1.0f), gizmoWireCol, 1.4f, 24);
					drawProjectedCircle(glm::vec3(0.0f), spR, glm::vec3(1.0f, 0.0f, 0.0f), gizmoWireCol, 1.4f, 24);
				}
				else if (activeSpawnMod->Id == "mod.spawn.box")
				{
					glm::vec3 e(1.0f);
					const auto* pB = activeSpawnMod->FindParam("BoxExtents");
					if (pB) e = glm::max(glm::vec3(pB->VecVal), glm::vec3(0.05f));

					drawProjectedSegment(glm::vec3(-e.x, -e.y, -e.z), glm::vec3(e.x, -e.y, -e.z), gizmoWireCol, 1.3f);
					drawProjectedSegment(glm::vec3(e.x, -e.y, -e.z), glm::vec3(e.x, e.y, -e.z), gizmoWireCol, 1.3f);
					drawProjectedSegment(glm::vec3(e.x, e.y, -e.z), glm::vec3(-e.x, e.y, -e.z), gizmoWireCol, 1.3f);
					drawProjectedSegment(glm::vec3(-e.x, e.y, -e.z), glm::vec3(-e.x, -e.y, -e.z), gizmoWireCol, 1.3f);

					drawProjectedSegment(glm::vec3(-e.x, -e.y, e.z), glm::vec3(e.x, -e.y, e.z), gizmoWireCol, 1.3f);
					drawProjectedSegment(glm::vec3(e.x, -e.y, e.z), glm::vec3(e.x, e.y, e.z), gizmoWireCol, 1.3f);
					drawProjectedSegment(glm::vec3(e.x, e.y, e.z), glm::vec3(-e.x, e.y, e.z), gizmoWireCol, 1.3f);
					drawProjectedSegment(glm::vec3(-e.x, e.y, e.z), glm::vec3(-e.x, -e.y, e.z), gizmoWireCol, 1.3f);

					drawProjectedSegment(glm::vec3(-e.x, -e.y, -e.z), glm::vec3(-e.x, -e.y, e.z), gizmoWireCol, 1.3f);
					drawProjectedSegment(glm::vec3(e.x, -e.y, -e.z), glm::vec3(e.x, -e.y, e.z), gizmoWireCol, 1.3f);
					drawProjectedSegment(glm::vec3(e.x, e.y, -e.z), glm::vec3(e.x, e.y, e.z), gizmoWireCol, 1.3f);
					drawProjectedSegment(glm::vec3(-e.x, e.y, -e.z), glm::vec3(-e.x, e.y, e.z), gizmoWireCol, 1.3f);
				}
				else if (activeSpawnMod->Id == "mod.spawn.point")
				{
					const float pSize = 0.25f;
					drawProjectedSegment(glm::vec3(-pSize, 0.0f, 0.0f), glm::vec3(pSize, 0.0f, 0.0f), gizmoWireCol, 1.5f);
					drawProjectedSegment(glm::vec3(0.0f, -pSize, 0.0f), glm::vec3(0.0f, pSize, 0.0f), gizmoWireCol, 1.5f);
					drawProjectedSegment(glm::vec3(0.0f, 0.0f, -pSize), glm::vec3(0.0f, 0.0f, pSize), gizmoWireCol, 1.5f);
				}
			}

			for (const auto& h : handles)
			{
				glm::vec2 sp;
				if (projectPoint(h.WorldPos, sp))
				{
					if (sp.x >= vpRect.X && sp.x <= vpRect.X + vpRect.W && sp.y >= vpRect.Y && sp.y <= vpRect.Y + vpRect.H)
					{
						const bool isHover = (m_HoveredGizmoHandle == h.Id);
						const bool isActive = (m_ActiveGizmoHandle == h.Id);
						const float hSize = (isActive || isHover) ? 14.0f : 10.0f;
						const Wui::WuiRect hRect { sp.x - hSize * 0.5f, sp.y - hSize * 0.5f, hSize, hSize };

						const Wui::WuiColor fillCol = (isActive || isHover)
							? theme.TextBright
							: h.Color;
						const Wui::WuiColor borderCol = (isActive || isHover)
							? h.Color
							: theme.Border;

						Wui::BarSurface(ctx, hRect, fillCol, borderCol);

						if (isHover || isActive)
						{
							Wui::Tooltip(ctx, hRect, h.Tooltip);
						}
					}
				}
			}
		}

		// =========================================================================
		// =========================================================================
		RenderOrientationGimbal(ctx, vpRect, view, theme);

		Wui::BarSurface(ctx, vIsland, theme.CardBg, theme.Border);

		const auto viewButton = [&](size_t index, const char* id, const std::string& tip, bool selected = false) {
			return Wui::ButtonEx(ctx, Wui::HashId(id), viewButtons[index], viewLabels[index], theme, true, selected, tip);
		};
		if (viewButton(0, "vfx.view.3d", VfxTr("vp_orbit_tip", "Free orbit in 3D."))) { m_OrbitYaw = 0.785f; m_OrbitPitch = 0.45f; }
		if (viewButton(1, "vfx.view.top", VfxTr("vp_top_tip", "Top view (XZ)"))) { m_OrbitYaw = 0; m_OrbitPitch = 1.45f; }
		if (viewButton(2, "vfx.view.front", VfxTr("vp_front_tip", "Front view (XY)"))) { m_OrbitYaw = 0; m_OrbitPitch = 0; }
		if (viewButton(3, "vfx.view.side", VfxTr("vp_side_tip", "Side view (ZY)"))) { m_OrbitYaw = 1.5708f; m_OrbitPitch = 0; }
		if (viewButton(4, "vfx.view.mode", VfxTr("vp_lit_tip", "Toggle lit and unlit display.")))
			m_DisplayMode = m_DisplayMode == ParticleViewportDisplayMode::Unlit ? ParticleViewportDisplayMode::Lit : ParticleViewportDisplayMode::Unlit;
		if (viewButton(5, "vfx.view.heatmap", VfxTr("vp_heatmap_tip", "Toggle the overdraw heatmap."), m_HeatmapMode))
			m_HeatmapMode = !m_HeatmapMode;
		if (viewButton(6, "vfx.view.bounds", VfxTr("vp_bounds_tip", "Toggle axis-aligned bounding boxes."), m_BoundsMode))
			m_BoundsMode = !m_BoundsMode;
		if (viewButton(7, "vfx.view.focus", VfxTr("vp_focus_tip", "Focus the selected emitter (F).")))
			FocusSelectedEmitter();
		if (viewButton(8, "vfx.view.rstcam", VfxTr("vp_reset_tip", "Reset the viewport camera.")))
			ResetCamera();

		const size_t estDrawCalls = std::max<size_t>(1, activeEmitterCount);
		std::string overdrawAlert;
		Wui::WuiColor overdrawCol;
		if (totalActiveParticles < 400)
		{
			overdrawAlert = VfxTr("overdraw_low", "Low");
			overdrawCol = theme.Success;
		}
		else if (totalActiveParticles < 1200)
		{
			overdrawAlert = VfxTr("overdraw_moderate", "Moderate");
			overdrawCol = theme.Warning;
		}
		else
		{
			overdrawAlert = VfxTr("overdraw_critical", "Critical");
			overdrawCol = theme.Danger;
		}

		if (hudRect.H >= 24 && hudRect.W > 2 * pad)
		{
			Wui::BarSurface(ctx, hudRect, theme.CardBg, theme.Border);
			float hudRowY = hudRect.Y + gap;
			const auto hudLine = [&](const std::string& line, const Wui::WuiColor& color) {
				if (hudRowY + 16 > hudRect.Y + hudRect.H) return;
				Wui::LiteralLabel(ctx, {hudRect.X + pad, hudRowY, hudRect.W - 2 * pad, 16}, line, color, theme.FontSizeCaption);
				hudRowY += 16;
			};
			if (hudRect.H >= 72) hudLine(VfxTr("hud_title", "3D Particle Viewport"), theme.Accent);
			hudLine(VfxFmt("hud_particles", "Particles: {active} | Emitters: {layers}/{total} | Batches: {dc}",
				{{"active", std::to_string(totalActiveParticles)}, {"layers", std::to_string(activeEmitterCount)},
				 {"total", std::to_string(m_Asset.Emitters.size())}, {"dc", std::to_string(estDrawCalls)}}), theme.Text);
			hudLine(VfxFmt("hud_sim_time", "Simulation: {time}s | Heatmap: {heatmap}",
				{{"time", VfxSeconds(m_SimTime)}, {"heatmap", m_HeatmapMode ? VfxTr("vp_on", "On") : VfxTr("vp_off", "Off")}}), theme.TextMuted);
			hudLine(VfxFmt("hud_overdraw", "Overdraw: {overdraw}", {{"overdraw", overdrawAlert}}), overdrawCol);
		}
		if (hintBarRect.Y >= std::max(viewTools.Bottom(), gimbalRect.Y + gimbalRect.H))
		{
			Wui::BarSurface(ctx, hintBarRect, theme.CardBg, theme.Border);
			Wui::LiteralLabel(ctx, {hintBarRect.X + pad, hintBarRect.Y, hintBarRect.W - 2 * pad, hintBarRect.H},
				VfxTr("vp_guide", "Right-drag to orbit | Middle-drag to pan | Wheel to zoom | Drag handles | F to focus"),
				theme.TextMuted, theme.FontSizeCaption);
		}
	}


	void ParticleEditorPanel::RenderInteractiveCurveWorkbench(Wui::WuiContext& ctx, const Wui::WuiRect& canvasRect, const Wui::WuiTheme& theme)
	{
		Wui::BarSurface(ctx, canvasRect, theme.ContentBg, theme.Border);

		if (m_SelectedEmitterIndex >= m_Asset.Emitters.size()) return;
		auto& em = m_Asset.Emitters[m_SelectedEmitterIndex];

		// -------------------------------------------------------------
		// -------------------------------------------------------------
		const float treeW = std::min(164.f, canvasRect.W * 0.28f);
		const Wui::WuiRect treeRect { canvasRect.X, canvasRect.Y, treeW, canvasRect.H };
		Wui::BarSurface(ctx, treeRect, theme.PanelBg, theme.Border);

		const Wui::WuiRect treeHeader { treeRect.X, treeRect.Y, treeRect.W, 26.0f };
		Wui::BarSurface(ctx, treeHeader, theme.PanelHeader, theme.Border);
		Wui::LiteralLabel(ctx, {treeHeader.X + theme.Pad, treeHeader.Y, treeHeader.W - 2 * theme.Pad, treeHeader.H},
			VfxTr("curve.channels", "Channels"), theme.Accent, theme.FontSizeSmall);

		struct ChannelDef {
			CurveTarget Target;
			const char* Id;
			std::string Label;
			const char* ModId;
			Wui::WuiColor Color;
		} channels[] = {
			{ CurveTarget::Size,      "vfx.c.ch.size",  VfxTr("curve.scale", "Scale"),    "mod.update.scale_over_life",     theme.Info },
			{ CurveTarget::Alpha,     "vfx.c.ch.alpha", VfxTr("curve.alpha", "Alpha"),  "mod.update.color_over_life",     theme.Warning },
			{ CurveTarget::Rotation,  "vfx.c.ch.rot",   VfxTr("curve.rotation", "Rotation"), "mod.update.rotation_over_life",  theme.Success },
			{ CurveTarget::Shockwave, "vfx.c.ch.shock", VfxTr("curve.shockwave", "Shockwave"),  "mod.update.shockwave_expansion", theme.Accent },
			{ CurveTarget::Speed,     "vfx.c.ch.speed", VfxTr("curve.speed", "Speed"),    "mod.update.solve_velocity",      theme.AxisX }
		};

		float cy = treeRect.Y + 30.0f;
		for (const auto& ch : channels)
		{
			const bool isCur = (m_ActiveCurveTarget == ch.Target);
			const bool hasMod = (em.FindModule(ch.ModId) != nullptr);

			const Wui::WuiRect chRow { treeRect.X + 4.0f, cy, treeRect.W - 8.0f, 24.0f };
			if (isCur)
			{
				Wui::BarSurface(ctx, chRow, theme.Selection, theme.Accent);
			}
			else if (ctx.IsHovered(chRow))
			{
				Wui::BarSurface(ctx, chRow, theme.HoverBg, theme.Border);
			}

			Wui::PanelBackground(ctx, {chRow.X + 4, chRow.Y + 8, 8, 8}, ch.Color, 4);
			Wui::LiteralLabel(ctx, {chRow.X + 16, chRow.Y, chRow.W - 20, chRow.H}, ch.Label,
				isCur || hasMod ? theme.Text : theme.TextMuted, theme.FontSizeSmall);

			if (PanelTargets::Action(ctx, std::string("vfx.channel.") + ch.Id, chRow, ch.Label, theme, true,
				PanelTargets::Id(m_LoadedPath + "/" + std::to_string(m_SelectedEmitterIndex)), "list-item").Activated)
			{
				m_ActiveCurveTarget = ch.Target;
				m_SelectedKeyframeIndex = 0;
			}
			cy += 26.0f;
		}

		// -------------------------------------------------------------
		// -------------------------------------------------------------
		const float graphX = treeRect.X + treeW + 4.0f;
		const float graphW = canvasRect.W - treeW - 8.0f;
		if (graphW <= 48) return;
		VfxToolRow workbench(ctx, theme, {graphX, canvasRect.Y, graphW, canvasRect.H}, 20);

		CubicBezierCurve* activeCurve = nullptr;
		Wui::WuiColor activeChannelCol = theme.Accent;
		std::string activeName = VfxTr("curve.scale", "Scale");
		if (m_ActiveCurveTarget == CurveTarget::Size) { activeCurve = &m_EmitterSizeCurves[m_SelectedEmitterIndex]; activeChannelCol = theme.Info; activeName = VfxTr("curve.scale", "Scale"); }
		else if (m_ActiveCurveTarget == CurveTarget::Alpha) { activeCurve = &m_EmitterAlphaCurves[m_SelectedEmitterIndex]; activeChannelCol = theme.Warning; activeName = VfxTr("curve.alpha", "Alpha"); }
		else if (m_ActiveCurveTarget == CurveTarget::Rotation) { activeCurve = &m_EmitterRotationCurves[m_SelectedEmitterIndex]; activeChannelCol = theme.Success; activeName = VfxTr("curve.rotation", "Rotation"); }
		else if (m_ActiveCurveTarget == CurveTarget::Shockwave) { activeCurve = &m_EmitterShockwaveCurves[m_SelectedEmitterIndex]; activeChannelCol = theme.Accent; activeName = VfxTr("curve.shockwave", "Shockwave"); }
		else { activeCurve = &m_EmitterSpeedCurves[m_SelectedEmitterIndex]; activeChannelCol = theme.AxisX; activeName = VfxTr("curve.speed", "Speed"); }

		const auto heading = VfxFmt("curve.presets", "{name} presets", {{"name", activeName}});
		Wui::LiteralLabel(ctx, workbench.Next(std::ceil(ctx.MeasureTextWidth(heading, theme.FontSizeSmall)) + theme.Pad),
			heading, activeChannelCol, theme.FontSizeSmall);
		const struct PresetBarEntry {
			const char* Id;
			std::string Label;
			const char* Type;
		} cPresets[] = {
			{ "vfx.p.lin", VfxTr("curve.linear", "Linear"), "Linear" },
			{ "vfx.p.ein", VfxTr("curve.fade_in", "Fade In"), "EaseIn" },
			{ "vfx.p.eout", VfxTr("curve.fade_out", "Fade Out"), "EaseOut" },
			{ "vfx.p.inout", VfxTr("curve.smooth", "Smooth"), "EaseInOut" },
			{ "vfx.p.bell", VfxTr("curve.bell", "Bell"), "Bell" },
			{ "vfx.p.bounce", VfxTr("curve.bounce", "Bounce"), "Bounce" }
		};
		for (const auto& cp : cPresets)
		{
			if (Wui::ButtonEx(ctx, Wui::HashId(cp.Id), workbench.Button(cp.Label), cp.Label, theme, true, false, cp.Label))
			{
				PushUndoSnapshot();
				if (std::string(cp.Type) == "Linear") *activeCurve = CubicBezierCurve::Linear();
				else if (std::string(cp.Type) == "EaseIn") *activeCurve = CubicBezierCurve::EaseIn();
				else if (std::string(cp.Type) == "EaseOut") *activeCurve = CubicBezierCurve::EaseOut();
				else if (std::string(cp.Type) == "EaseInOut") *activeCurve = CubicBezierCurve::EaseInOut();
				else if (std::string(cp.Type) == "Bounce") *activeCurve = CubicBezierCurve::Bounce();
				else if (std::string(cp.Type) == "Bell")
				{
					activeCurve->Clear();
					activeCurve->AddKeyframe(Keyframe(0.0f, 0.0f));
					activeCurve->AddKeyframe(Keyframe(0.5f, 1.0f));
					activeCurve->AddKeyframe(Keyframe(1.0f, 0.0f));
					activeCurve->AutoSmoothTangents();
				}
				activeCurve->PrecomputeLut(256);
				MarkChanged();
				SyncSimulationFromAsset();
			}
		}

		const auto smooth = VfxTr("curve.auto_smooth", "Auto Smooth");
		if (Wui::ButtonEx(ctx, Wui::HashId("vfx.c.smooth"), workbench.Button(smooth), smooth, theme, true, false,
			VfxTr("curve.smooth_tip", "Smooth the curve tangents.")))
		{
			PushUndoSnapshot();
			activeCurve->AutoSmoothTangents();
			activeCurve->PrecomputeLut(256);
			MarkChanged();
			SyncSimulationFromAsset();
		}

		const float plotTop = workbench.Bottom();
		const float plotH = canvasRect.Y + canvasRect.H - plotTop - theme.PadSmall;
		if (plotH <= 20) return;
		const Wui::WuiRect plotRect { graphX + 35.0f, plotTop + 4.0f, graphW - 45.0f, plotH - 18.0f };
		Wui::BarSurface(ctx, plotRect, theme.WindowBg, theme.Border);

		const Wui::WuiColor gridLineCol { theme.Border.R, theme.Border.G, theme.Border.B, 0.45f };

		for (int step = 0; step <= 4; ++step)
		{
			float frac = static_cast<float>(step) * 0.25f;
			float gx = plotRect.X + frac * plotRect.W;
			Wui::LineSegment(ctx, { gx, plotRect.Y }, { gx, plotRect.Y + plotRect.H }, gridLineCol, 1.0f);
			std::string tLabel = std::to_string(frac).substr(0, 4) + "s";
			Wui::Label(ctx, { gx - 8.0f, plotRect.Y + plotRect.H + 2.0f }, tLabel, theme.TextMuted, 9.0f);

			float gy = plotRect.Y + (1.0f - frac) * plotRect.H;
			Wui::LineSegment(ctx, { plotRect.X, gy }, { plotRect.X + plotRect.W, gy }, gridLineCol, 1.0f);
			std::string vLabel = std::to_string(frac).substr(0, 4);
			Wui::Label(ctx, { graphX + 4.0f, gy - 5.0f }, vLabel, theme.TextMuted, 9.0f);
		}

		auto timeToScreenX = [&](float t) -> float {
			return plotRect.X + std::clamp(t, 0.0f, 1.0f) * plotRect.W;
		};
		auto valToScreenY = [&](float v) -> float {
			return plotRect.Y + (1.0f - std::clamp(v, 0.0f, 1.0f)) * plotRect.H;
		};
		auto screenXToTime = [&](float sx) -> float {
			return std::clamp((sx - plotRect.X) / plotRect.W, 0.0f, 1.0f);
		};
		auto screenYToVal = [&](float sy) -> float {
			return std::clamp(1.0f - (sy - plotRect.Y) / plotRect.H, 0.0f, 1.0f);
		};

		const int samples = 40;
		glm::vec2 prevPt { timeToScreenX(0.0f), valToScreenY(activeCurve->Evaluate(0.0f)) };
		for (int s = 1; s <= samples; ++s)
		{
			float t = static_cast<float>(s) / static_cast<float>(samples);
			float v = activeCurve->Evaluate(t);
			glm::vec2 curPt { timeToScreenX(t), valToScreenY(v) };
			Wui::LineSegment(ctx, prevPt, curPt, activeChannelCol, 2.0f);
			prevPt = curPt;
		}

		const glm::vec2 mousePos = ctx.Input().MousePos;

		const bool hasSelectedKf = (m_SelectedKeyframeIndex >= 0 && m_SelectedKeyframeIndex < static_cast<int>(activeCurve->KeyframeCount()));
		glm::vec2 selectedKfScreenPt { 0.0f };
		glm::vec2 inHandleScreenPos { 0.0f };
		glm::vec2 outHandleScreenPos { 0.0f };

		if (hasSelectedKf)
		{
			const auto& selKf = activeCurve->GetKeyframe(m_SelectedKeyframeIndex);
			selectedKfScreenPt = glm::vec2(timeToScreenX(selKf.Time), valToScreenY(selKf.Value));
			const float handleArmPixels = 36.0f;
			float inAngle = std::atan(selKf.InTangent);
			float outAngle = std::atan(selKf.OutTangent);

			inHandleScreenPos = selectedKfScreenPt + glm::vec2(-std::cos(inAngle), std::sin(inAngle)) * handleArmPixels;
			outHandleScreenPos = selectedKfScreenPt + glm::vec2(std::cos(outAngle), -std::sin(outAngle)) * handleArmPixels;

			Wui::LineSegment(ctx, selectedKfScreenPt, inHandleScreenPos, theme.Info, 1.5f);
			Wui::LineSegment(ctx, selectedKfScreenPt, outHandleScreenPos, theme.Warning, 1.5f);

			const Wui::WuiRect inHRect { inHandleScreenPos.x - 4.0f, inHandleScreenPos.y - 4.0f, 8.0f, 8.0f };
			m_HoveredInHandle = ctx.IsHovered(inHRect);
			Wui::BarSurface(ctx, inHRect, m_HoveredInHandle ? theme.TextBright : theme.Info, theme.Border);
			Wui::Tooltip(ctx, inHRect, "In-tangent slope handle (drag to adjust)");

			const Wui::WuiRect outHRect { outHandleScreenPos.x - 4.0f, outHandleScreenPos.y - 4.0f, 8.0f, 8.0f };
			m_HoveredOutHandle = ctx.IsHovered(outHRect);
			Wui::BarSurface(ctx, outHRect, m_HoveredOutHandle ? theme.TextBright : theme.Warning, theme.Border);
			Wui::Tooltip(ctx, outHRect, "Out-tangent slope handle (drag to adjust)");
		}

		m_HoveredKeyframeIndex = -1;
		for (size_t k = 0; k < activeCurve->KeyframeCount(); ++k)
		{
			const auto& kf = activeCurve->GetKeyframe(k);
			glm::vec2 kp { timeToScreenX(kf.Time), valToScreenY(kf.Value) };
			const bool isSel = (static_cast<int>(k) == m_SelectedKeyframeIndex);
			const bool isHover = (glm::distance(mousePos, kp) <= 8.0f);

			if (isHover) m_HoveredKeyframeIndex = static_cast<int>(k);

			const float dSize = isSel ? 9.0f : (isHover ? 8.0f : 6.0f);
			const Wui::WuiRect dRect { kp.x - dSize * 0.5f, kp.y - dSize * 0.5f, dSize, dSize };
			const Wui::WuiColor kfCol = isSel ? theme.Accent : (isHover ? theme.Warning : activeChannelCol);
			Wui::BarSurface(ctx, dRect, kfCol, theme.Border);

			if (isHover)
			{
				std::string tip = "Keyframe #" + std::to_string(k + 1) + ": t=" + std::to_string(kf.Time).substr(0, 4) + "s, val=" + std::to_string(kf.Value).substr(0, 4);
				Wui::Tooltip(ctx, dRect, tip);
			}
		}

		const std::string curveKey = "vfx.workbench." + std::to_string(static_cast<int>(m_ActiveCurveTarget));
		const auto input = PanelTargets::Curve(ctx, curveKey,
			m_LoadedPath + "/" + std::to_string(m_SelectedEmitterIndex) + "/" + em.Name + "/" + curveKey, plotRect, activeCurve->KeyframeCount(),
			[&](size_t i)
			{
				const auto& kf = activeCurve->GetKeyframe(i);
				return glm::vec2 { timeToScreenX(kf.Time), valToScreenY(kf.Value) };
			}, hasSelectedKf ? m_SelectedKeyframeIndex : -1, inHandleScreenPos, outHandleScreenPos, 8.0f, 4.0f);
		if (input.Plot.Activated && input.Plot.Released)
		{
			PushUndoSnapshot();
			float newTime = screenXToTime(input.Plot.ReleasePosition.x);
			float newVal = screenYToVal(input.Plot.ReleasePosition.y);
			size_t newIdx = activeCurve->AddKeyframe(Keyframe(newTime, newVal));
			activeCurve->AutoSmoothTangents();
			activeCurve->PrecomputeLut(256);
			m_SelectedKeyframeIndex = static_cast<int>(newIdx);
			MarkChanged();
			SyncSimulationFromAsset();
		}
		if (input.Point.Pressed)
		{
			m_SelectedKeyframeIndex = input.Key;
		}
		const auto pointer = input.Position;
		const bool moving = input.Moving && input.Key == m_SelectedKeyframeIndex;
		if (moving && input.BeginMove) PushUndoSnapshot();
		if (moving && input.In)
		{
			glm::vec2 delta = pointer - selectedKfScreenPt;
			if (std::abs(delta.x) > 1e-4f)
			{
				float slope = -delta.y / (-delta.x);
				activeCurve->GetKeyframeMut(m_SelectedKeyframeIndex).InTangent = slope;
				activeCurve->PrecomputeLut(256);
				MarkChanged();
				SyncSimulationFromAsset();
			}
		}
		else if (moving && input.Out)
		{
			glm::vec2 delta = pointer - selectedKfScreenPt;
			if (std::abs(delta.x) > 1e-4f)
			{
				float slope = -delta.y / delta.x;
				activeCurve->GetKeyframeMut(m_SelectedKeyframeIndex).OutTangent = slope;
				activeCurve->PrecomputeLut(256);
				MarkChanged();
				SyncSimulationFromAsset();
			}
		}
		else if (moving)
		{
			float newTime = screenXToTime(pointer.x);
			float newVal = screenYToVal(pointer.y);
			auto& kf = activeCurve->GetKeyframeMut(m_SelectedKeyframeIndex);
			kf.Time = newTime;
			kf.Value = newVal;
			activeCurve->PrecomputeLut(256);
			MarkChanged();
			SyncSimulationFromAsset();
		}

		if (input.Context.Pressed && input.ContextKey >= 0)
		{
			if (activeCurve->KeyframeCount() > 2)
			{
				PushUndoSnapshot();
				activeCurve->RemoveKeyframe(static_cast<size_t>(input.ContextKey));
				activeCurve->AutoSmoothTangents();
				activeCurve->PrecomputeLut(256);
				m_SelectedKeyframeIndex = std::max(0, input.ContextKey - 1);
				MarkChanged();
				SyncSimulationFromAsset();
			}
		}
	}

void ParticleEditorPanel::RenderTimeline(Wui::WuiContext& ctx, const Wui::WuiRect& timelineRect, const Wui::WuiTheme& theme, PanelHost& host)
	{
		(void)host;
		Wui::BarSurface(ctx, timelineRect, theme.CardBg, theme.Border);


		VfxToolRow row(ctx, theme, timelineRect, 20);
		const auto transport = [&](const char* id, const std::string& text, const std::string& tip) {
			return Wui::ButtonEx(ctx, Wui::HashId(id), row.Button(text), text, theme, true, false, tip);
		};
		if (transport("vfx.vp.restart", VfxTr("tl_reset", "0s"), VfxTr("tl_reset_tip", "Reset the timeline to zero.")))
			SyncSimulationFromAsset();
		if (transport("vfx.vp.back", VfxTr("tl_step_back", "-1f"), VfxTr("tl_step_back_tip", "Step back one frame.")))
			ScrubToTime(std::max(0.f, m_SimTime - 0.0166f));
		const auto play = m_IsPlaying ? VfxTr("tl_pause", "Pause") : VfxTr("tl_play", "Play");
		if (transport("vfx.vp.play", play, play)) m_IsPlaying = !m_IsPlaying;
		if (transport("vfx.vp.step", VfxTr("tl_step_forward", "+1f"), VfxTr("tl_step_forward_tip", "Step forward one frame.")))
		{
			m_IsPlaying = false;
			StepSimulation(0.0166f);
		}
		const auto timeStr = VfxSeconds(m_SimTime) + "s / " + VfxSeconds(m_TimelineDuration) + "s";
		Wui::LiteralLabel(ctx, row.Next(128), timeStr, theme.Text, theme.FontSizeCaption);
		const auto duration = VfxTr("tl_duration", "Duration (s)");
		const auto durationGroup = row.Next(std::ceil(ctx.MeasureTextWidth(duration, theme.FontSizeCaption)) + 76);
		const float fieldW = std::min(72.f, durationGroup.W * 0.6f);
		const Wui::WuiRect durBox {durationGroup.X + durationGroup.W - fieldW, durationGroup.Y, fieldW, durationGroup.H};
		Wui::LiteralLabel(ctx, {durationGroup.X, durationGroup.Y, durationGroup.W - fieldW - theme.PadSmall, durationGroup.H},
			duration, theme.TextMuted, theme.FontSizeCaption);
		Wui::Tooltip(ctx, durBox, VfxTr("tl_duration_tip", "Drag or click to set the effect duration (0.1-3600 seconds)."));
		if (Wui::DragFloat(ctx, Wui::HashId("vfx.tl.duration"), durBox, m_TimelineDuration, 0.2f, 0.1f, 3600.0f, theme))
		{
			m_Asset.Duration = m_TimelineDuration;
			MarkChanged();
		}
		if (transport("vfx.tl.loop", m_Asset.Looping ? VfxTr("tl_loop", "Loop") : VfxTr("tl_oneshot", "Once"),
			VfxTr("tl_loop_tip", "Toggle looping or one-shot playback.")))
		{
			PushUndoSnapshot();
			m_Asset.Looping = !m_Asset.Looping;
			MarkChanged();
			SyncSimulationFromAsset();
		}

		const float speeds[] = { 0.1f, 0.25f, 0.5f, 1.0f, 2.0f, 4.0f };
		const char* speedLabels[] = { "0.1x", "0.25x", "0.5x", "1x", "2x", "4x" };
		for (size_t s = 0; s < std::size(speeds); ++s)
		{
			const bool current = std::abs(m_PlaybackSpeed - speeds[s]) < 0.05f;
			if (Wui::ButtonEx(ctx, Wui::HashId(("vfx.sp." + std::to_string(s)).c_str()), row.Button(speedLabels[s]),
				speedLabels[s], theme, true, current))
				m_PlaybackSpeed = speeds[s];
		}
		if (row.Remaining() > 96)
			Wui::LiteralLabel(ctx, {row.X, row.Y, row.Remaining(), row.Height},
				VfxTr("tl_curve_embedded", "Curves are in Properties."), theme.TextMuted, theme.FontSizeCaption);

		const float trackTopY = row.Bottom();
		const float trackAreaH = timelineRect.Y + timelineRect.H - trackTopY - theme.PadSmall;
		if (trackAreaH < 32 || timelineRect.W <= 96) return;
		const Wui::WuiRect trackAreaRect {timelineRect.X + theme.Pad, trackTopY, timelineRect.W - 2 * theme.Pad, trackAreaH};
		Wui::BarSurface(ctx, trackAreaRect, theme.ContentBg, theme.Border);


		const Wui::WuiRect rulerRect { trackAreaRect.X + 70.0f, trackAreaRect.Y + 2.0f, trackAreaRect.W - 74.0f, 14.0f };
		const float tickW = rulerRect.W / 3;
		const auto tick = [&](int i, float time) {
			const auto text = VfxSeconds(time) + "s";
			const float w = std::min(tickW, std::ceil(ctx.MeasureTextWidth(text, theme.FontSizeCaption)));
			const float x = rulerRect.X + (rulerRect.W - w) * i * 0.5f;
			Wui::LiteralLabel(ctx, {x, rulerRect.Y, w, rulerRect.H}, text, theme.TextMuted, theme.FontSizeCaption);
		};
		tick(0, 0);
		tick(1, m_TimelineDuration * 0.5f);
		tick(2, m_TimelineDuration);


		const float normTime = std::clamp(m_SimTime / m_TimelineDuration, 0.0f, 1.0f);


		float laneY = trackAreaRect.Y + 18.0f;
		const float laneH = 14.0f;
		const Wui::WuiRect masterLane { trackAreaRect.X + 4.0f, laneY, trackAreaRect.W - 8.0f, laneH };
		Wui::LiteralLabel(ctx, {masterLane.X, masterLane.Y, 64, laneH}, VfxTr("tl_master", "Master"), theme.Accent, theme.FontSizeCaption);
		const Wui::WuiRect masterBar { masterLane.X + 66.0f, masterLane.Y + 1.0f, masterLane.W - 68.0f, laneH - 2.0f };
		Wui::BarSurface(ctx, masterBar, theme.ContentBg, theme.Border);
		if (normTime > 0.0f)
		{
			Wui::BarSurface(ctx, { masterBar.X, masterBar.Y, masterBar.W * normTime, masterBar.H },
				Wui::WuiColor { theme.Accent.R, theme.Accent.G, theme.Accent.B, 0.35f }, theme.Accent);
		}

		if (trackAreaH >= 48 && m_SelectedEmitterIndex < m_Asset.Emitters.size())
		{
			const auto& selEm = m_Asset.Emitters[m_SelectedEmitterIndex];
			float emLaneY = laneY + laneH + 2.0f;
			const float emLaneH = 14.0f;
			const Wui::WuiRect emLane { trackAreaRect.X + 4.0f, emLaneY, trackAreaRect.W - 8.0f, emLaneH };
			Wui::LiteralLabel(ctx, {emLane.X, emLane.Y, 64, emLaneH}, selEm.Name, theme.TextMuted, theme.FontSizeCaption);
			const Wui::WuiRect emBar { emLane.X + 66.0f, emLane.Y + 1.0f, emLane.W - 68.0f, emLaneH - 2.0f };
			Wui::BarSurface(ctx, emBar, theme.ContentBg, theme.Border);

			float spawnDur = (selEm.EmitterDuration > 0.0f) ? std::min(selEm.EmitterDuration, m_TimelineDuration) : m_TimelineDuration;
			float spawnRatio = std::clamp(spawnDur / m_TimelineDuration, 0.0f, 1.0f);
			if (spawnRatio > 0.0f)
			{
				const Wui::WuiRect spawnBarRect { emBar.X, emBar.Y, emBar.W * spawnRatio, emBar.H };
				Wui::BarSurface(ctx, spawnBarRect, theme.Selection, theme.Accent);
				Wui::Tooltip(ctx, spawnBarRect, VfxFmt("tl_spawn_tip", "Emission: 0 to {end} s", {{"end", VfxSeconds(spawnDur)}}));
			}

			float tailEnd = std::min(m_TimelineDuration, spawnDur + selEm.Lifetime);
			float tailStartRatio = spawnRatio;
			float tailEndRatio = std::clamp(tailEnd / m_TimelineDuration, 0.0f, 1.0f);
			float tailW = emBar.W * (tailEndRatio - tailStartRatio);
			if (tailW > 1.0f)
			{
				const Wui::WuiRect tailBarRect { emBar.X + emBar.W * tailStartRatio, emBar.Y, tailW, emBar.H };
				Wui::BarSurface(ctx, tailBarRect, theme.CardBg, theme.Border);
				Wui::Tooltip(ctx, tailBarRect, VfxFmt("tl_life_tip", "Lifetime: {start} to {end} s", {{"start", VfxSeconds(spawnDur)}, {"end", VfxSeconds(tailEnd)}}));
			}
		}


		const float needleX = rulerRect.X + rulerRect.W * normTime;
		Wui::LineSegment(ctx, { needleX, trackAreaRect.Y }, { needleX, trackAreaRect.Y + trackAreaRect.H },
			theme.Warning, 2.0f);


		const auto scrub = PanelTargets::Drag(ctx, "vfx.timeline.scrub", trackAreaRect, VfxTr("tl_time", "Simulation time"),
			PanelTargets::Id(m_LoadedPath));
		m_IsScrubbing = scrub.Held;
		if (PanelTargets::Tracking(scrub))
		{
			const float scrubFrac = std::clamp((PanelTargets::Position(scrub, ctx).x - rulerRect.X)
				/ std::max(1.0f, rulerRect.W), 0.0f, 1.0f);
			m_SimTime = scrubFrac * m_TimelineDuration;
			UpdateLiveSimulationSettings();
		}

	}


	// =========================================================================
	// =========================================================================


		// =========================================================================
	// =========================================================================

	std::vector<std::pair<std::string, VfxModule>> ParticleEditorPanel::GetBuiltinModuleTemplates()
	{
		std::vector<std::pair<std::string, VfxModule>> list;

		{
			VfxModule m;
			m.Id = "mod.custom.sine_wave";
			m.Name = "正弦波动 (Sine Wave)";
			m.Description = "使用正交谐波施加周期性侧向力与垂直浮动";
			m.Stage = VfxModuleStage::Update;
			m.Enabled = true;
			m.IsCustom = true;
			m.Parameters = {
				{ "WaveFreq", VfxParamType::Float, 3.0f, {}, 0, false, 0.1f, 20.0f, 0.1f, "(rad/s)", true, "WaveFreq" },
				{ "WaveAmp", VfxParamType::Float, 2.5f, {}, 0, false, 0.0f, 15.0f, 0.1f, "Lateral wave force amplitude (m/s^2)", true, "WaveAmp" }
			};
			m.SlangSource = "// =============================================================================\n"
			                "// \n"
			                "// : Update \n"
			                "// : p.Position, p.Velocity, p.Color, p.Size, p.Life, p.MaxLife, dt\n"
			                "// : u_WaveFreq, u_WaveAmp\n"
			                "// =============================================================================\n\n"
			                "// Compute the composite phase from particle age and Y-axis height oscillation\n"
			                "float phase = p.Life * u_WaveFreq + p.Position.y * 1.5f;\n"
			                "float wave = sin(phase);\n\n"
			                "// Apply sinusoidal lateral acceleration (velocity accumulation) and smooth vertical bobbing\n"
			                "p.Velocity.x += wave * (u_WaveAmp * dt);\n"
			                "p.Position.y += cos(phase) * (0.25f * dt);\n";
			list.push_back({ m.Name, m });
		}

		{
			VfxModule m;
			m.Id = "mod.custom.vortex_swirl";
			m.Name = "旋涡切向力 (Vortex Swirl)";
			m.Description = "绕世界 Y 轴的旋转切向力场与向心引力";
			m.Stage = VfxModuleStage::Update;
			m.Enabled = true;
			m.IsCustom = true;
			m.Parameters = {
				{ "SwirlGain", VfxParamType::Float, 4.0f, {}, 0, false, 0.0f, 30.0f, 0.2f, "Rotational tangential velocity gain", true, "SwirlGain" },
				{ "InwardPull", VfxParamType::Float, 1.2f, {}, 0, false, -10.0f, 10.0f, 0.1f, "Central attraction/repulsion strength", true, "InwardPull" }
			};
			m.SlangSource = "// =============================================================================\n"
			                "// \n"
			                "// Generate spiral tangential torque around world Y and combine it with centripetal attraction\n"
			                "// =============================================================================\n\n"
			                "float3 r = float3(p.Position.x, 0.0f, p.Position.z);\n"
			                "float dist = length(r);\n"
			                "if (dist > 0.05f)\n"
			                "{\n"
			                "    float3 tangent = cross(float3(0, 1, 0), normalize(r));\n"
			                "    p.Velocity += tangent * (u_SwirlGain * dt);\n"
			                "    p.Velocity -= normalize(r) * (u_InwardPull * dt);\n"
			                "}\n";
			list.push_back({ m.Name, m });
		}

		{
			VfxModule m;
			m.Id = "mod.custom.lissajous";
			m.Name = "利萨茹运动 (Lissajous Motion)";
			m.Description = "正交谐波生成复杂三维周期轨迹";
			m.Stage = VfxModuleStage::Update;
			m.Enabled = true;
			m.IsCustom = true;
			m.Parameters = {
				{ "FreqX", VfxParamType::Float, 2.0f, {}, 0, false, 0.1f, 10.0f, 0.1f, "X-axis oscillation frequency", true, "FreqX" },
				{ "FreqZ", VfxParamType::Float, 3.0f, {}, 0, false, 0.1f, 10.0f, 0.1f, "Z-axis oscillation frequency", true, "FreqZ" },
				{ "ChaosGain", VfxParamType::Float, 3.0f, {}, 0, false, 0.0f, 20.0f, 0.1f, "Composite force strength", true, "ChaosGain" }
			};
			m.SlangSource = "// =============================================================================\n"
			                "// \n"
			                "// Use dual-frequency orthogonal harmonics to generate elegant nonlinear motion paths\n"
			                "// =============================================================================\n\n"
			                "float3 lissajous = float3(\n"
			                "    sin(p.Life * u_FreqX),\n"
			                "    cos(p.Life * (u_FreqX + u_FreqZ) * 0.5f) * 0.5f,\n"
			                "    sin(p.Life * u_FreqZ)\n"
			                ");\n"
			                "p.Velocity += lissajous * (u_ChaosGain * dt);\n";
			list.push_back({ m.Name, m });
		}

		{
			VfxModule m;
			m.Id = "mod.custom.spawn_ring";
			m.Name = "圆环生成 (Spawn Ring)";
			m.Description = "在水平圆环上均匀分布粒子并施加初速度";
			m.Stage = VfxModuleStage::Spawn;
			m.Enabled = true;
			m.IsCustom = true;
			m.Parameters = {
				{ "RingRadius", VfxParamType::Float, 1.5f, {}, 0, false, 0.1f, 10.0f, 0.1f, "Ring outer radius (m)", true, "RingRadius" },
				{ "InitialSpeed", VfxParamType::Float, 4.0f, {}, 0, false, 0.0f, 30.0f, 0.2f, "Vertical emission speed (m/s)", true, "InitialSpeed" }
			};
			m.SlangSource = "// =============================================================================\n"
			                "// \n"
			                "// : Spawn \n"
			                "// Spawn particles randomly on a horizontal 3D ring and assign upward initial velocity\n"
			                "// =============================================================================\n\n"
			                "float u = Hash1D(particleId * 11u + 3u);\n"
			                "float phi = 6.2831853f * u;\n\n"
			                "p.Position = float3(cos(phi) * u_RingRadius, 0.0f, sin(phi) * u_RingRadius);\n"
			                "p.Velocity = float3(0.0f, u_InitialSpeed, 0.0f);\n";
			list.push_back({ m.Name, m });
		}

		{
			VfxModule m;
			m.Id = "mod.custom.curl_turbulence";
			m.Name = "卷曲湍流 (Curl Turbulence)";
			m.Description = "3D Curl Noise /";
			m.Stage = VfxModuleStage::Update;
			m.Enabled = true;
			m.IsCustom = true;
			m.Parameters = {
				{ "NoiseScale", VfxParamType::Float, 0.8f, {}, 0, false, 0.1f, 5.0f, 0.05f, "Fluid noise spatial scale", true, "NoiseScale" },
				{ "NoiseGain", VfxParamType::Float, 6.0f, {}, 0, false, 0.0f, 50.0f, 0.2f, "Turbulence force acceleration multiplier", true, "NoiseGain" }
			};
			m.SlangSource = "// =============================================================================\n"
			                "// \n"
			                "// CurlNoise3D(float3 pos) \n"
			                "// =============================================================================\n\n"
			                "float3 turbulence = CurlNoise3D(p.Position * u_NoiseScale);\n"
			                "p.Velocity += turbulence * (u_NoiseGain * dt);\n";
			list.push_back({ m.Name, m });
		}

		{
			VfxModule m;
			m.Id = "mod.custom.attractor";
			m.Name = "点引力源 (Point Attractor)";
			m.Description = "Classic inverse-square gravity attractor";
			m.Stage = VfxModuleStage::Update;
			m.Enabled = true;
			m.IsCustom = true;
			m.Parameters = {
				{ "AttractorStrength", VfxParamType::Float, 8.0f, {}, 0, false, 0.0f, 50.0f, 0.5f, "Gravity well strength", true, "AttractorStrength" },
				{ "MinDistance", VfxParamType::Float, 0.2f, {}, 0, false, 0.05f, 2.0f, 0.02f, "Singularity softening radius", true, "MinDistance" }
			};
			m.SlangSource = "// =============================================================================\n"
			                "// \n"
			                "// Classic inverse-square gravity attraction field (F = G * M / r^2)\n"
			                "// =============================================================================\n\n"
			                "float3 center = float3(0.0f, 1.0f, 0.0f);\n"
			                "float3 toCenter = center - p.Position;\n"
			                "float r2 = max(dot(toCenter, toCenter), u_MinDistance * u_MinDistance);\n"
			                "float3 force = normalize(toCenter) * (u_AttractorStrength / r2);\n\n"
			                "p.Velocity += force * dt;\n";
			list.push_back({ m.Name, m });
		}

		return list;
	}


	void ParticleEditorPanel::RefreshProjectCustomModules()
	{
		m_ProjectCustomModules = VfxModuleLibrary::LoadProjectCustomModules();
	}

	void ParticleEditorPanel::LoadCustomModuleTemplate(int index)
	{
		auto templates = GetBuiltinModuleTemplates();
		if (index < 0 || index >= static_cast<int>(templates.size())) return;

		m_SelectedProjectModuleIndex = -1;
		m_EditingCustomModule = templates[index].second;
		m_EditingCustomModule.Id = "mod.custom." + std::to_string(rand() % 1000000);
		m_CustomModuleCompileError.clear();
		m_CustomModuleCompileSuccess = false;
		m_CustomModuleErrorLine = -1;
		m_CustomModuleCodeBuffer.SetText(m_EditingCustomModule.SlangSource);
		m_NewParamNameBuffer = "MyParam";
		m_NewParamTypeIndex = 0;
		m_ViewMode = ParticleEditorViewMode::CustomModule;
		m_StatusFeedback = "已加载官方基础范例: " + templates[index].first;
	}

	void ParticleEditorPanel::OpenExistingCustomModule(size_t index)
	{
		if (index >= m_ProjectCustomModules.size()) return;
		m_SelectedProjectModuleIndex = static_cast<int>(index);
		m_EditingCustomModule = m_ProjectCustomModules[index];
		m_CustomModuleCompileError.clear();
		m_CustomModuleCompileSuccess = false;
		m_CustomModuleErrorLine = -1;
		m_CustomModuleCodeBuffer.SetText(m_EditingCustomModule.SlangSource);
		m_NewParamNameBuffer = "MyParam";
		m_NewParamTypeIndex = 0;
		m_ViewMode = ParticleEditorViewMode::CustomModule;
	}

	void ParticleEditorPanel::OpenCustomModuleEditor(const std::string& defaultName)
	{
		LoadCustomModuleTemplate(0);
		if (!defaultName.empty())
		{
			m_EditingCustomModule.Name = defaultName;
		}
	}


	void ParticleEditorPanel::RenderCustomModuleWorkspace(Wui::WuiContext& ctx, const Wui::WuiRect& workRect, const Wui::WuiTheme& theme, PanelHost& host)
	{
		(void)host;
		Wui::BarSurface(ctx, workRect, theme.PanelBg, theme.Border);

		if (m_CustomModuleCodeBuffer.Text().empty() && !m_EditingCustomModule.SlangSource.empty())
		{
			m_CustomModuleCodeBuffer.SetText(m_EditingCustomModule.SlangSource);
		}

		const auto doCompile = [this]() {
			std::string testShader = VfxComputeGenerator::GenerateComputeShaderSource(
				"CustomTest", { m_EditingCustomModule }, {}, {}
			);

			int startLine = 1;
			std::istringstream iss(testShader);
			std::string sLine;
			int curLine = 0;
			while (std::getline(iss, sLine))
			{
				curLine++;
				if (sLine.find("// ---- Module: " + m_EditingCustomModule.Name) != std::string::npos)
				{
					startLine = curLine + 1;
					break;
				}
			}

			std::string err;
			bool ok = VfxComputeGenerator::ValidateAndCompile(testShader, &err);
			if (ok)
			{
				m_CustomModuleCompileSuccess = true;
				m_CustomModuleCompileError.clear();
				m_CustomModuleErrorLine = -1;
				m_StatusFeedback = VfxTr("status_compiled", "Slang compilation succeeded.");
			}
			else
			{
				m_CustomModuleCompileSuccess = false;
				m_CustomModuleCompileError = err.empty() ? "Syntax validation failed" : err;

				int errLineRaw = -1;
				size_t lPos = err.find('(');
				size_t rPos = err.find(')', lPos);
				if (lPos != std::string::npos && rPos != std::string::npos && rPos > lPos + 1)
				{
					try {
						errLineRaw = std::stoi(err.substr(lPos + 1, rPos - lPos - 1));
					} catch (...) {}
				}
				if (errLineRaw > 0 && errLineRaw >= startLine)
				{
					m_CustomModuleErrorLine = errLineRaw - startLine + 1;
				}
				else
				{
					m_CustomModuleErrorLine = -1;
				}
			}
		};

		if (ctx.Input().Ctrl && ctx.WasKeyTriggered(KeyCodes::Enter))
		{
			doCompile();
		}

		const float leftW = 240.0f;
		const float rightW = 310.0f;
		const float splitW = 4.0f;
		const float centerW = std::max(380.0f, workRect.W - leftW - rightW - splitW * 2.0f);

		const Wui::WuiRect leftRect { workRect.X, workRect.Y, leftW, workRect.H };
		const Wui::WuiRect centerRect { workRect.X + leftW + splitW, workRect.Y, centerW, workRect.H };
		const Wui::WuiRect rightRect { workRect.X + leftW + splitW + centerW + splitW, workRect.Y, rightW, workRect.H };

		// -------------------------------------------------------------------------
		// -------------------------------------------------------------------------
		Wui::BarSurface(ctx, leftRect, theme.PanelBg, theme.Border);
		const Wui::WuiRect lHead { leftRect.X, leftRect.Y, leftRect.W, 28.0f };
		Wui::BarSurface(ctx, lHead, theme.PanelHeader, theme.Border);
		Wui::Label(ctx, { lHead.X + 8.0f, lHead.Y + 7.0f }, VfxTr("lib_title", "模块库与范例"), theme.Accent, 11.0f);

		float lty = leftRect.Y + 34.0f;
		const Wui::WuiRect newModBtn { leftRect.X + 6.0f, lty, 108.0f, 22.0f };
		if (Wui::Button(ctx, Wui::HashId("vfx.sc.l_new"), newModBtn, VfxTr("lib_new", "+ 新建草稿"), theme))
		{
			LoadCustomModuleTemplate(0);
		}

		const Wui::WuiRect refreshBtn { leftRect.X + 118.0f, lty, 116.0f, 22.0f };
		if (Wui::Button(ctx, Wui::HashId("vfx.sc.l_refresh"), refreshBtn, VfxTr("lib_refresh", "从磁盘刷新"), theme))
		{
			RefreshProjectCustomModules();
		}
		lty += 28.0f;

		const Wui::WuiRect listRect { leftRect.X + 4.0f, lty, leftRect.W - 8.0f, leftRect.H - (lty - leftRect.Y) - 6.0f };
		auto templates = GetBuiltinModuleTemplates();
		float totalListH = static_cast<float>(templates.size() * 32.0f + m_ProjectCustomModules.size() * 34.0f + 80.0f);
		Wui::BeginScrollArea(ctx, listRect, totalListH, m_CustomModuleListScrollY, theme, Wui::HashId("vfx.sc.lib_scroll"));
		float ly = listRect.Y - m_CustomModuleListScrollY;

		Wui::Label(ctx, { listRect.X + 6.0f, ly + 2.0f }, VfxFmt("lib_presets_title", "--- 官方基础范例 ({count}) ---", {{"count", std::to_string(templates.size())}}), theme.Accent, 9.5f);
		ly += 18.0f;

		for (size_t tIdx = 0; tIdx < templates.size(); ++tIdx)
		{
			const auto& tmpl = templates[tIdx];
			const Wui::WuiRect tItem { listRect.X, ly, listRect.W, 26.0f };
			Wui::BarSurface(ctx, tItem, theme.CardBg, theme.Border);

			bool isSpawn = (tmpl.second.Stage == VfxModuleStage::Spawn);
			Wui::Label(ctx, { tItem.X + 4.0f, tItem.Y + 6.0f }, isSpawn ? "[生成]" : "[更新]", isSpawn ? theme.Warning : theme.Accent, 9.0f);

			const Wui::WuiRect selBtn { tItem.X + 50.0f, tItem.Y + 2.0f, tItem.W - 54.0f, 22.0f };
			if (Wui::Button(ctx, Wui::HashId(("vfx.sc.tmpl_" + std::to_string(tIdx)).c_str()), selBtn, tmpl.first.c_str(), theme))
			{
				LoadCustomModuleTemplate(static_cast<int>(tIdx));
			}
			ly += 28.0f;
		}

		ly += 10.0f;
		std::string projTitle = VfxFmt("lib_project_modules", "--- 工程自定义模块 ({count}) ---", {{"count", std::to_string(m_ProjectCustomModules.size())}});
		Wui::Label(ctx, { listRect.X + 6.0f, ly + 2.0f }, projTitle, theme.Accent, 9.5f);
		ly += 18.0f;

		if (m_ProjectCustomModules.empty())
		{
			Wui::Label(ctx, { listRect.X + 8.0f, ly + 4.0f }, VfxTr("lib_no_project_modules", "(暂无已保存的工程模块)"), theme.TextMuted, 9.5f);
			ly += 22.0f;
		}
		else
		{
			for (size_t pIdx = 0; pIdx < m_ProjectCustomModules.size(); ++pIdx)
			{
				const auto& mod = m_ProjectCustomModules[pIdx];
				const Wui::WuiRect pItem { listRect.X, ly, listRect.W, 28.0f };
				bool isSel = (m_SelectedProjectModuleIndex == static_cast<int>(pIdx));
				Wui::BarSurface(ctx, pItem, isSel ? theme.Selection : theme.CardBg, isSel ? theme.Accent : theme.Border);

				bool isSpawn = (mod.Stage == VfxModuleStage::Spawn);
				Wui::Label(ctx, { pItem.X + 4.0f, pItem.Y + 7.0f }, isSpawn ? "[生成]" : "[更新]", isSpawn ? theme.Warning : theme.Accent, 9.0f);

				const Wui::WuiRect selBtn { pItem.X + 50.0f, pItem.Y + 3.0f, pItem.W - 74.0f, 22.0f };
				if (Wui::Button(ctx, Wui::HashId(("vfx.sc.pmod_" + std::to_string(pIdx)).c_str()), selBtn, mod.Name.c_str(), theme))
				{
					OpenExistingCustomModule(pIdx);
				}

				const Wui::WuiRect delBtn { pItem.X + pItem.W - 22.0f, pItem.Y + 4.0f, 18.0f, 20.0f };
				if (Wui::Button(ctx, Wui::HashId(("vfx.sc.pdel_" + std::to_string(pIdx)).c_str()), delBtn, "X", theme))
				{
					VfxModuleLibrary::DeleteProjectCustomModule(mod.Name);
					RefreshProjectCustomModules();
					if (m_SelectedProjectModuleIndex == static_cast<int>(pIdx))
						m_SelectedProjectModuleIndex = -1;
					break;
				}
				ly += 30.0f;
			}
		}
		Wui::EndScrollArea(ctx);

		// -------------------------------------------------------------------------
		// -------------------------------------------------------------------------
		Wui::BarSurface(ctx, centerRect, theme.PanelBg, theme.Border);

		const Wui::WuiRect cHead { centerRect.X, centerRect.Y, centerRect.W, 32.0f };
		Wui::BarSurface(ctx, cHead, theme.PanelHeader, theme.Border);
		std::string editorTitle = VfxTr("sc_center_title", "代码模块编辑工作区 - ") + m_EditingCustomModule.Name;
		Wui::Label(ctx, { cHead.X + 10.0f, cHead.Y + 8.0f }, editorTitle, theme.Accent, 11.5f);

		bool isSpawnStage = (m_EditingCustomModule.Stage == VfxModuleStage::Spawn);
		Wui::Label(ctx, { cHead.X + 10.0f + ctx.MeasureTextWidth(editorTitle, 11.5f) + 12.0f, cHead.Y + 8.0f },
			isSpawnStage ? VfxTr("sc_spawn_stage", "[粒子生成阶段]") : VfxTr("sc_update_stage", "[动力学更新阶段]"),
			isSpawnStage ? theme.Warning : theme.Accent, 10.0f);

		float cbx = cHead.X + cHead.W - 8.0f;

		const float compileBtnW = 168.0f;
		cbx -= compileBtnW;
		const Wui::WuiRect compileBtn { cbx, cHead.Y + 5.0f, compileBtnW, 22.0f };
		Wui::Tooltip(ctx, compileBtn, VfxTr("sc_compile_tip", "编译并校验 Slang 计算着色器语法 (Ctrl+Enter)"));
		if (Wui::Button(ctx, Wui::HashId("vfx.sc.c_compile"), compileBtn, VfxTr("sc_compile_btn", "[编译校验 (Ctrl+Enter)]"), theme))
		{
			doCompile();
		}

		const float resetBtnW = 96.0f;
		cbx -= (resetBtnW + 8.0f);
		const Wui::WuiRect resetBtn { cbx, cHead.Y + 5.0f, resetBtnW, 22.0f };
		Wui::Tooltip(ctx, resetBtn, VfxTr("sc_reset_tip", "将当前代码与参数重置为标准模板"));
		if (Wui::Button(ctx, Wui::HashId("vfx.sc.c_reset"), resetBtn, VfxTr("sc_reset_btn", "重置为预设"), theme))
		{
			LoadCustomModuleTemplate(0);
		}

		float cy = centerRect.Y + 36.0f;
		const Wui::WuiRect snipBar { centerRect.X, cy, centerRect.W, 24.0f };
		Wui::BarSurface(ctx, snipBar, theme.CardBg, theme.Border);
		float sx = snipBar.X + 6.0f;
		Wui::Label(ctx, { sx, snipBar.Y + 5.0f }, VfxTr("sc_snippets", "常用代码片段:"), theme.TextMuted, 9.5f);
		sx += 56.0f;

		const auto renderSnippetBtn = [&](const char* id, const char* label, const char* snippet, float bw = 70.0f) {
			const Wui::WuiRect sBtn { sx, snipBar.Y + 2.0f, bw, 20.0f };
			Wui::Tooltip(ctx, sBtn, "Slang");
			if (Wui::Button(ctx, Wui::HashId(id), sBtn, label, theme))
			{
				m_CustomModuleCodeBuffer.SetText(m_CustomModuleCodeBuffer.Text() + snippet);
				m_EditingCustomModule.SlangSource = m_CustomModuleCodeBuffer.Text();
			}
			sx += bw + 3.0f;
		};

		renderSnippetBtn("vfx.snip.pos", "+ Position", "p.Position", 68.0f);
		renderSnippetBtn("vfx.snip.vel", "+ Velocity", "p.Velocity", 66.0f);
		renderSnippetBtn("vfx.snip.col", "+ Color", "p.Color", 54.0f);
		renderSnippetBtn("vfx.snip.life", "+ Life", "p.Life", 48.0f);
		renderSnippetBtn("vfx.snip.dt", "+ dt", "dt", 36.0f);
		renderSnippetBtn("vfx.snip.norm", "+ norm()", "normalize()", 62.0f);
		renderSnippetBtn("vfx.snip.cross", "+ cross()", "cross(a, b)", 64.0f);
		renderSnippetBtn("vfx.snip.sin", "+ sin()", "sin(x)", 50.0f);
		renderSnippetBtn("vfx.snip.noise", "+ CurlNoise3D", "CurlNoise3D(p.Position)", 92.0f);

		cy += 28.0f;

		const float diagH = 100.0f;
		const float refH = 20.0f;
		const float codeH = std::max(200.0f, centerRect.H - (cy - centerRect.Y) - diagH - refH - 8.0f);
		const Wui::WuiRect editorRect { centerRect.X, cy, centerRect.W, codeH };

		Wui::WuiCodeEditorOptions options;
		options.FontSize = 13.5f;
		options.LineHeight = 20.0f;
		options.GutterWidth = 0.0f;
		options.ReadOnly = false;
		options.ErrorLine = (m_CustomModuleErrorLine > 0) ? m_CustomModuleErrorLine - 1 : -1;
		options.CompletionIdPrefix = "vfx.scratch.suggest";

		options.Highlight = [this](std::string_view line, std::vector<Wui::WuiCodeToken>& out)
		{
			SlangHighlightState state;
			SlangHighlighter::HighlightLine(line, state, out);

			for (const auto& param : m_EditingCustomModule.Parameters)
			{
				std::string uName = param.GetUniformName();
				size_t pos = 0;
				while ((pos = line.find(uName, pos)) != std::string_view::npos)
				{
					bool leftBound = (pos == 0 || (!std::isalnum(static_cast<unsigned char>(line[pos - 1])) && line[pos - 1] != '_'));
					bool rightBound = (pos + uName.size() >= line.size() || (!std::isalnum(static_cast<unsigned char>(line[pos + uName.size()])) && line[pos + uName.size()] != '_'));
					if (leftBound && rightBound)
					{
						out.push_back(Wui::WuiCodeToken { static_cast<uint32_t>(pos), static_cast<uint32_t>(pos + uName.size()), World::Wui::WuiCodeTokenKind::Parameter });
					}
					pos += uName.size();
				}
			}
			std::sort(out.begin(), out.end(), [](const Wui::WuiCodeToken& a, const Wui::WuiCodeToken& b) {
				return a.StartByte < b.StartByte;
			});
		};

		options.Completion = [this](std::string_view linePrefix, std::vector<World::LuauCompletionItem>& out)
		{
			out.clear();
			if (linePrefix.size() >= 2 && linePrefix.substr(linePrefix.size() - 2) == "p.")
			{
				out.push_back({ "Position", "float3", "/ 3D (Position)" });
				out.push_back({ "Velocity", "float3", "/ 3D (Velocity)" });
				out.push_back({ "Color", "float4", "RGBA (Color)" });
				out.push_back({ "Size", "float", "(Size)" });
				out.push_back({ "Life", "float", "Remaining lifetime in seconds (decays to 0 each frame)" });
				out.push_back({ "MaxLife", "float", "Maximum total lifetime set at spawn (seconds)" });
				out.push_back({ "Seed", "uint", "Stable per-particle random seed" });
				out.push_back({ "Flags", "uint", "Particle state flags (1u = alive)" });
				return;
			}

			std::string prefix;
			for (int i = static_cast<int>(linePrefix.size()) - 1; i >= 0; --i)
			{
				char ch = linePrefix[i];
				if (std::isalnum(static_cast<unsigned char>(ch)) || ch == '_')
					prefix.insert(prefix.begin(), ch);
				else
					break;
			}

			if (prefix.empty()) return;

			auto matchPrefix = [&](const std::string& name) {
				if (prefix.size() > name.size()) return false;
				for (size_t i = 0; i < prefix.size(); ++i)
				{
					if (std::tolower(prefix[i]) != std::tolower(name[i])) return false;
				}
				return true;
			};

			const std::vector<World::LuauCompletionItem> builtinSymbols = {
				{ "CurlNoise3D", "float3(float3 p)", "3D (Curl Noise)" },
				{ "Noise3D", "float3(float3 p)", "3D Perlin" },
				{ "Hash1D", "float(uint n)", "Fast pseudo-random hash generator (returns [0.0, 1.0])" },
				{ "cross", "float3(float3 a, float3 b)", "3D vector cross product (orthogonal tangential force)" },
				{ "dot", "float(float3 a, float3 b)", "Vector dot product (scalar projection)" },
				{ "normalize", "float3(float3 v)", "Normalize vector (unit direction)" },
				{ "length", "float(float3 v)", "Euclidean length of a 3D vector" },
				{ "sin", "float(float x)", "Sine harmonic function" },
				{ "cos", "float(float x)", "Cosine harmonic function" },
				{ "lerp", "T(T a, T b, float t)", "Linear interpolation" },
				{ "clamp", "T(T v, T min, T max)", "Clamp to numeric range" },
				{ "radians", "float(float deg)", "(pi/180)" },
				{ "degrees", "float(float rad)", "(180/pi)" },
				{ "dt", "float", "(Delta Time)" },
				{ "particleId", "uint", "ID" },
				{ "float3", "type", "Standard 3D float vector type" },
				{ "float4", "type", "Standard 4D float/color vector type" }
			};

			for (const auto& sym : builtinSymbols)
			{
				if (matchPrefix(sym.Name)) out.push_back(sym);
			}

			for (const auto& param : m_EditingCustomModule.Parameters)
			{
				std::string uName = param.GetUniformName();
				if (matchPrefix(uName))
				{
					std::string typeStr = (param.Type == VfxParamType::Float) ? "float" : ((param.Type == VfxParamType::Vec3) ? "float3" : "float4");
					out.push_back({ uName, typeStr, " " + param.Tooltip });
				}
			}
		};

		options.Hover = [this](std::string_view linePrefix, std::string_view word, World::LuauCompletionItem& out)
		{
			(void)linePrefix;
			if (word == "Position") { out.Name = "Position"; out.Type = "float3"; out.Doc = "World/local 3D position"; return true; }
			if (word == "Velocity") { out.Name = "Velocity"; out.Type = "float3"; out.Doc = "World/local 3D linear velocity"; return true; }
			if (word == "Color") { out.Name = "Color"; out.Type = "float4"; out.Doc = "RGBA"; return true; }
			if (word == "Life") { out.Name = "Life"; out.Type = "float"; out.Doc = "Remaining lifetime in seconds (decrements to 0 each frame)"; return true; }
			if (word == "MaxLife") { out.Name = "MaxLife"; out.Type = "float"; out.Doc = "Maximum total lifetime set at spawn (seconds)"; return true; }
			if (word == "Size") { out.Name = "Size"; out.Type = "float"; out.Doc = "Current particle display size scalar"; return true; }
			if (word == "dt") { out = { "dt", "float", "(Delta Time)" }; return true; }
			if (word == "particleId") { out = { "particleId", "uint", "ID" }; return true; }
			if (word == "CurlNoise3D") { out = { "CurlNoise3D", "float3(float3 p)", "3D (Curl Noise)" }; return true; }
			if (word == "Noise3D") { out = { "Noise3D", "float3(float3 p)", "3D Perlin" }; return true; }
			if (word == "Hash1D") { out = { "Hash1D", "float(uint n)", "Fast pseudo-random hash generator (returns [0.0, 1.0])" }; return true; }
			if (word == "cross") { out = { "cross", "float3(float3 a, float3 b)", "3D vector cross product (orthogonal tangential force)" }; return true; }
			if (word == "normalize") { out = { "normalize", "float3(float3 v)", "Normalize vector (unit direction)" }; return true; }

			for (const auto& param : m_EditingCustomModule.Parameters)
			{
				if (word == param.GetUniformName() || word == param.Name)
				{
					std::string typeStr = (param.Type == VfxParamType::Float) ? "float" : ((param.Type == VfxParamType::Vec3) ? "float3" : "float4");
					out.Name = param.GetUniformName();
					out.Type = typeStr;
					out.Doc = " " + param.Tooltip;
					return true;
				}
			}
			return false;
		};

		options.GetClipboard = [](std::string& out) {
			if (!Application::HasInstance()) return false;
			out = Application::Get().GetWindow().GetClipboardText();
			return !out.empty();
		};
		options.SetClipboard = [](std::string_view text) {
			if (!Application::HasInstance()) return false;
			Application::Get().GetWindow().SetClipboardText(std::string(text));
			return true;
		};

		const Wui::WuiCodeEditorResult result = Wui::CodeEditor(ctx, Wui::HashId("vfx.scratch.code"), editorRect, m_CustomModuleCodeBuffer, options);
		if (result.Changed)
		{
			m_EditingCustomModule.SlangSource = m_CustomModuleCodeBuffer.Text();
		}
		if (result.SaveRequested)
		{
			doCompile();
			if (m_CustomModuleCompileSuccess)
			{
				VfxModuleLibrary::SaveProjectCustomModule(m_EditingCustomModule);
				RefreshProjectCustomModules();
			}
		}

		cy += codeH + 4.0f;

		Wui::Label(ctx, { centerRect.X + 6.0f, cy + 2.0f },
			": p.Position (float3), p.Velocity (float3), p.Color (float4), p.Size, p.Life | : dt, particleId |",
			theme.TextMuted, 9.5f);
		cy += refH;

		const Wui::WuiRect diagBox { centerRect.X, cy, centerRect.W, diagH };
		Wui::BarSurface(ctx, diagBox, theme.ContentBg, theme.Border);
		const Wui::WuiRect diagHead { diagBox.X, diagBox.Y, diagBox.W, 22.0f };
		Wui::BarSurface(ctx, diagHead, theme.PanelHeader, theme.Border);
		Wui::Label(ctx, { diagHead.X + 8.0f, diagHead.Y + 4.0f }, "Slang (Compiler Diagnostic):", theme.Accent, 10.0f);

		if (!m_CustomModuleCompileError.empty())
		{
			const Wui::WuiRect errRect { diagBox.X + 6.0f, diagHead.Y + 26.0f, diagBox.W - 12.0f, diagBox.H - 32.0f };
			Wui::BarSurface(ctx, errRect, theme.CardBg, theme.Danger);
			std::string errLabel = (m_CustomModuleErrorLine > 0)
				? ("[Line " + std::to_string(m_CustomModuleErrorLine) + " syntax error] " + m_CustomModuleCompileError.substr(0, 110))
				: (" " + m_CustomModuleCompileError.substr(0, 110));
			Wui::Label(ctx, { errRect.X + 8.0f, errRect.Y + 6.0f }, errLabel, theme.Warning, 9.5f);
		}
		else if (m_CustomModuleCompileSuccess)
		{
			const Wui::WuiRect okRect { diagBox.X + 6.0f, diagHead.Y + 26.0f, diagBox.W - 12.0f, diagBox.H - 32.0f };
			Wui::BarSurface(ctx, okRect, theme.CardBg, theme.Success);
			Wui::Label(ctx, { okRect.X + 8.0f, okRect.Y + 6.0f }, "Slang SPIR-V 1.3 compiler", theme.Success, 10.0f);
		}
		else
		{
			Wui::Label(ctx, { diagBox.X + 12.0f, diagHead.Y + 34.0f }, "Press Ctrl+Enter to compile", theme.TextMuted, 9.5f);
		}

		// -------------------------------------------------------------------------
		// -------------------------------------------------------------------------
		Wui::BarSurface(ctx, rightRect, theme.PanelBg, theme.Border);

		const Wui::WuiRect rHead { rightRect.X, rightRect.Y, rightRect.W, 28.0f };
		Wui::BarSurface(ctx, rHead, theme.PanelHeader, theme.Border);
		Wui::Label(ctx, { rHead.X + 8.0f, rHead.Y + 7.0f }, VfxTr("sc_inspector_title", "模块属性与参数"), theme.Accent, 11.0f);

		const float bottomBtnsH = 110.0f;
		const Wui::WuiRect rContent { rightRect.X + 4.0f, rightRect.Y + 32.0f, rightRect.W - 8.0f, rightRect.H - 32.0f - bottomBtnsH };
		float totalParamH = static_cast<float>(m_EditingCustomModule.Parameters.size() * 32.0f + 260.0f);
		Wui::BeginScrollArea(ctx, rContent, totalParamH, m_CustomModuleParamsScrollY, theme, Wui::HashId("vfx.sc.param_scroll"));
		float ry = rContent.Y - m_CustomModuleParamsScrollY;

		const float pLabelW = 68.0f;
		const float pValX = rContent.X + pLabelW + 6.0f;
		const float pValW = rContent.W - pLabelW - 12.0f;

		Wui::Label(ctx, { rContent.X + 2.0f, ry + 3.0f }, VfxTr("sc_mod_name", "模块名称:"), theme.TextMuted, 10.0f);
		std::string modName = m_EditingCustomModule.Name;
		if (Wui::TextField(ctx, Wui::HashId("vfx.sc.r_name"), { pValX, ry, pValW, 20.0f }, modName, theme))
		{
			m_EditingCustomModule.Name = modName;
		}
		ry += 26.0f;

		Wui::Label(ctx, { rContent.X + 2.0f, ry + 3.0f }, VfxTr("sc_exec_stage", "执行阶段:"), theme.TextMuted, 10.0f);
		static const std::vector<std::string> s_StageOpts = { "动力学更新 (Update)", "粒子生成 (Spawn)" };
		int stageIdx = (m_EditingCustomModule.Stage == VfxModuleStage::Spawn) ? 1 : 0;
		if (Wui::Combo(ctx, Wui::HashId("vfx.sc.r_stage"), { pValX, ry, pValW, 20.0f }, "", s_StageOpts, stageIdx, theme))
		{
			m_EditingCustomModule.Stage = (stageIdx == 1) ? VfxModuleStage::Spawn : VfxModuleStage::Update;
		}
		ry += 26.0f;

		Wui::Label(ctx, { rContent.X + 2.0f, ry + 3.0f }, VfxTr("sc_mod_desc", "模块说明:"), theme.TextMuted, 10.0f);
		std::string modDesc = m_EditingCustomModule.Description;
		if (Wui::TextField(ctx, Wui::HashId("vfx.sc.r_desc"), { pValX, ry, pValW, 20.0f }, modDesc, theme))
		{
			m_EditingCustomModule.Description = modDesc;
		}
		ry += 32.0f;

		Wui::Label(ctx, { rContent.X + 2.0f, ry + 3.0f }, VfxTr("sc_uniforms_title", "输入参数 (Dynamic Uniforms):"), theme.Accent, 10.5f);
		ry += 22.0f;

		for (size_t pIdx = 0; pIdx < m_EditingCustomModule.Parameters.size(); ++pIdx)
		{
			auto& p = m_EditingCustomModule.Parameters[pIdx];
			const Wui::WuiRect pRow { rContent.X, ry, rContent.W, 26.0f };
			Wui::BarSurface(ctx, pRow, theme.CardBg, theme.Border);

			std::string typeStr = (p.Type == VfxParamType::Float) ? "[Float]" : ((p.Type == VfxParamType::Vec3) ? "[Vec3]" : "[Color]");
			Wui::Label(ctx, { pRow.X + 6.0f, pRow.Y + 5.0f }, typeStr + " " + p.Name + " (" + p.GetUniformName() + ")", theme.Text, 9.5f);

			const Wui::WuiRect delPBtn { pRow.X + pRow.W - 22.0f, pRow.Y + 3.0f, 18.0f, 20.0f };
			if (Wui::Button(ctx, Wui::HashId((std::string("vfx.sc.delp_") + std::to_string(pIdx)).c_str()), delPBtn, "X", theme))
			{
				m_EditingCustomModule.Parameters.erase(m_EditingCustomModule.Parameters.begin() + pIdx);
				break;
			}
			ry += 30.0f;
		}

		const Wui::WuiRect addParamBox { rContent.X, ry, rContent.W, 58.0f };
		Wui::BarSurface(ctx, addParamBox, theme.CardBg, theme.Border);
		Wui::Label(ctx, { addParamBox.X + 6.0f, addParamBox.Y + 4.0f }, VfxTr("sc_add_param_title", "+ 添加新输入参数:"), theme.TextMuted, 9.5f);

		const Wui::WuiRect pNameRect { addParamBox.X + 6.0f, addParamBox.Y + 28.0f, 85.0f, 22.0f };
		Wui::TextField(ctx, Wui::HashId("vfx.sc.newp_name"), pNameRect, m_NewParamNameBuffer, theme);

		static const std::vector<std::string> s_ParamTypeOpts = { "浮点数 (Float)", "三维向量 (Vec3)", "颜色RGBA (Color)" };
		const Wui::WuiRect pTypeRect { addParamBox.X + 96.0f, addParamBox.Y + 28.0f, 124.0f, 22.0f };
		Wui::Combo(ctx, Wui::HashId("vfx.sc.newp_type"), pTypeRect, "", s_ParamTypeOpts, m_NewParamTypeIndex, theme);

		const Wui::WuiRect addPBtn { addParamBox.X + 224.0f, addParamBox.Y + 28.0f, 66.0f, 22.0f };
		if (Wui::Button(ctx, Wui::HashId("vfx.sc.addp_btn"), addPBtn, VfxTr("sc_add_param_btn", "+ 添加"), theme))
		{
			if (!m_NewParamNameBuffer.empty())
			{
				VfxModuleParam newP;
				newP.Name = m_NewParamNameBuffer;
				newP.Type = (m_NewParamTypeIndex == 0) ? VfxParamType::Float : ((m_NewParamTypeIndex == 1) ? VfxParamType::Vec3 : VfxParamType::Vec4);
				newP.FloatVal = 1.0f;
				newP.VecVal = glm::vec4(1.0f);
				newP.IsExposed = true;
				newP.ExposedName = newP.Name;
				m_EditingCustomModule.Parameters.push_back(newP);
				m_NewParamNameBuffer = "Param" + std::to_string(m_EditingCustomModule.Parameters.size() + 1);
			}
		}
		Wui::EndScrollArea(ctx);

		float bY = rightRect.Y + rightRect.H - bottomBtnsH + 6.0f;
		const Wui::WuiRect saveModBtn { rightRect.X + 6.0f, bY, rightRect.W - 12.0f, 28.0f };
		Wui::Tooltip(ctx, saveModBtn, "Slang compilation failed assets/vfx/modules/");
		if (Wui::Button(ctx, Wui::HashId("vfx.sc.r_save_mod"), saveModBtn, "[编译并保存为工程全局模块]", theme))
		{
			doCompile();
			if (m_CustomModuleCompileSuccess)
			{
				VfxModuleLibrary::SaveProjectCustomModule(m_EditingCustomModule);
				RefreshProjectCustomModules();
				m_StatusFeedback = VfxFmt("status_module_saved", "Module {name} saved to assets/vfx/modules/.", {{"name", m_EditingCustomModule.Name}});
			}
		}
		bY += 32.0f;

		const Wui::WuiRect addEmBtn { rightRect.X + 6.0f, bY, rightRect.W - 12.0f, 28.0f };
		Wui::Tooltip(ctx, addEmBtn, "Slang");
		if (Wui::Button(ctx, Wui::HashId("vfx.sc.r_add_em"), addEmBtn, "[+ 附加至当前发射器图层]", theme))
		{
			AddModuleToSelectedEmitter(m_EditingCustomModule);
			SyncSimulationFromAsset();
			m_ViewMode = ParticleEditorViewMode::Visual;
			m_StatusFeedback = VfxFmt("status_module_attached", "Attached module {name} to the emitter.", {{"name", m_EditingCustomModule.Name}});
		}
		bY += 32.0f;

		const Wui::WuiRect backBtn { rightRect.X + 6.0f, bY, rightRect.W - 12.0f, 24.0f };
		if (Wui::Button(ctx, Wui::HashId("vfx.sc.r_back"), backBtn, "返回视口与模块栈工作台", theme))
		{
			m_ViewMode = ParticleEditorViewMode::Visual;
		}
	}


	void ParticleEditorPanel::UpdateLiveSimulationSettings()
	{
		for (size_t i = 0; i < m_Asset.Emitters.size(); ++i)
		{
			auto& em = m_Asset.Emitters[i];
			if (const auto* rateMod = em.FindModule("mod.emitter.spawn_rate"))
			{
				em.EmissionRate = rateMod->GetFloat("SpawnRate", em.EmissionRate);
				em.MaxParticles = static_cast<uint32_t>(rateMod->GetFloat("MaxParticles", static_cast<float>(em.MaxParticles)));
			}
			else if (const auto* burstMod = em.FindModule("mod.emitter.spawn_burst"))
			{
				em.MaxParticles = static_cast<uint32_t>(burstMod->GetFloat("MaxParticles", static_cast<float>(em.MaxParticles)));
			}
			if (const auto* initMod = em.FindModule("mod.spawn.init_particle"))
			{
				em.Lifetime = initMod->GetFloat("Lifetime", em.Lifetime);
				em.SizeStart = initMod->GetFloat("SizeStart", em.SizeStart);
				em.SizeEnd = initMod->GetFloat("SizeEnd", em.SizeEnd);
				em.ColorStart = initMod->GetVec4("ColorStart", em.ColorStart);
				em.ColorEnd = initMod->GetVec4("ColorEnd", em.ColorEnd);
			}

			if (const auto* scaleMod = em.FindModule("mod.update.scale_over_life"))
			{
				for (const auto& p : scaleMod->Parameters)
				{
					if (p.Mode == VfxParamMode::Curve && i < m_EmitterSizeCurves.size())
						m_EmitterSizeCurves[i] = p.Curve;
				}
			}
			if (const auto* colorMod = em.FindModule("mod.update.color_over_life"))
			{
				for (const auto& p : colorMod->Parameters)
				{
					if (p.Mode == VfxParamMode::Curve && i < m_EmitterAlphaCurves.size())
						m_EmitterAlphaCurves[i] = p.Curve;
				}
			}
			if (const auto* rotMod = em.FindModule("mod.update.rotation_over_life"))
			{
				for (const auto& p : rotMod->Parameters)
				{
					if (p.Mode == VfxParamMode::Curve && i < m_EmitterRotationCurves.size())
						m_EmitterRotationCurves[i] = p.Curve;
				}
			}
			if (const auto* shockMod = em.FindModule("mod.update.shockwave_expansion"))
			{
				for (const auto& p : shockMod->Parameters)
				{
					if (p.Mode == VfxParamMode::Curve && i < m_EmitterShockwaveCurves.size())
						m_EmitterShockwaveCurves[i] = p.Curve;
				}
			}
		}

		ParticleAsset previewAsset = m_Asset;
		for (size_t i = 0; i < previewAsset.Emitters.size(); ++i)
		{
			previewAsset.Emitters[i].Enabled = IsEmitterActive(i);
		}
		previewAsset.Guid = 0; // Keep one stable entry across document switches.
		m_PreviewAssets.RegisterAssetFromMemory(m_PreviewPath, previewAsset);

		for (size_t i = 0; i < m_Asset.Emitters.size() && i < m_LivePools.size(); ++i)
		{
			const auto& em = m_Asset.Emitters[i];
			auto& pool = m_LivePools[i];
			if (!IsEmitterActive(i))
			{
				pool->Reset();
				continue;
			}

			pool->SetMaterialSettings(em.Material);
			pool->SetCollisionSettings(em.Collision);
			pool->SetLinearDrag(em.LinearDrag);
			pool->SetVortex(em.VortexStrength, em.VortexAxis);
			pool->SetTurbulence(em.TurbulenceStrength, em.TurbulenceFrequency);

			for (const auto& mod : em.Modules)
			{
				if (!mod.Enabled) continue;
				for (const auto& p : mod.Parameters)
				{
					if (p.Name.find("Gravity") != std::string::npos)
					{
						if (p.SplitAxes || p.Mode == VfxParamMode::Curve)
						{
							pool->SetGravityAxisCurves(p.AxisCurve[0], p.AxisCurve[1], p.AxisCurve[2]);
						}
						else
						{
							pool->ClearGravityCurve();
							pool->ClearGravityAxisCurves();
						}
					}
					else if (p.Name.find("Color") != std::string::npos)
					{
						if (p.SplitColor || p.Mode == VfxParamMode::Curve)
						{
							pool->SetColorCurves(p.ColorCurves[0], p.ColorCurves[1], p.ColorCurves[2], p.ColorCurves[3]);
						}
						else
						{
							pool->ClearColorCurves();
						}
					}
					else if (p.Mode == VfxParamMode::Curve)
					{
						if (p.Name.find("Speed") != std::string::npos)
							pool->SetSpeedCurve(p.Curve);
						else if (p.Name.find("Scale") != std::string::npos || p.Name.find("Size") != std::string::npos)
							pool->SetSizeCurve(p.Curve);
					}
				}
			}
		}
	}

	void ParticleEditorPanel::RenderSystemInspector(Wui::WuiContext& ctx, const Wui::WuiRect& inspectorRect, const Wui::WuiTheme& theme)
	{
		const Wui::WuiRect headRect { inspectorRect.X, inspectorRect.Y, inspectorRect.W, 28.0f };
		Wui::BarSurface(ctx, headRect, theme.PanelHeader, theme.Border);
		Wui::Label(ctx, { headRect.X + 8.0f, headRect.Y + 7.0f }, VfxTr("sys_overview", "特效系统全局概览"), theme.Accent, 11.5f);

		float curY = inspectorRect.Y + 32.0f;
		const float scrollAreaH = inspectorRect.H - (curY - inspectorRect.Y) - 4.0f;
		const Wui::WuiRect scrollAreaRect { inspectorRect.X, curY, inspectorRect.W, scrollAreaH };

		float totalContentH = 340.0f + static_cast<float>(m_Asset.Emitters.size() * 30.0f);
		Wui::BeginScrollArea(ctx, scrollAreaRect, totalContentH, m_InspectorScrollY, theme, Wui::HashId("vfx.sys.inspector.scroll"));
		float cy = scrollAreaRect.Y - m_InspectorScrollY;

		Wui::Label(ctx, { inspectorRect.X + 12.0f, cy + 4.0f }, VfxTr("sys_settings", "特效系统全局配置"), theme.Accent, 11.0f);
		cy += 24.0f;

		Wui::Label(ctx, { inspectorRect.X + 12.0f, cy + 3.0f }, VfxTr("sys_name", "系统名称:"), theme.TextMuted, 10.0f);
		const Wui::WuiRect nameBox { inspectorRect.X + 110.0f, cy, inspectorRect.W - 130.0f, 20.0f };
		std::string sysName = m_Asset.Name;
		if (Wui::TextField(ctx, Wui::HashId("vfx.sys.name"), nameBox, sysName, theme))
		{
			m_Asset.Name = sysName;
			MarkChanged();
		}
		cy += 24.0f;

		Wui::Label(ctx, { inspectorRect.X + 12.0f, cy + 3.0f }, VfxTr("sys_duration", "总循环周期 (s):"), theme.TextMuted, 10.0f);
		const Wui::WuiRect durBox { inspectorRect.X + 110.0f, cy, inspectorRect.W - 130.0f, 20.0f };
		if (Wui::DragFloat(ctx, Wui::HashId("vfx.sys.dur"), durBox, m_TimelineDuration, 0.2f, 0.1f, 3600.0f, theme))
		{
			m_Asset.Duration = m_TimelineDuration;
			MarkChanged();
		}
		cy += 24.0f;

		Wui::Label(ctx, { inspectorRect.X + 12.0f, cy + 3.0f }, VfxTr("sys_looping", "无限循环播放:"), theme.TextMuted, 10.0f);
		const Wui::WuiRect loopBox { inspectorRect.X + 110.0f, cy, 20.0f, 20.0f };
		bool loop = m_Asset.Looping;
		if (Wui::Checkbox(ctx, Wui::HashId("vfx.sys.loop"), loopBox, "", loop, theme))
		{
			PushUndoSnapshot();
			m_Asset.Looping = loop;
			MarkChanged();
			SyncSimulationFromAsset();
		}
		cy += 24.0f;

		Wui::Label(ctx, { inspectorRect.X + 12.0f, cy + 3.0f }, VfxTr("sys_warmup", "预热预演时长 (s):"), theme.TextMuted, 10.0f);
		const Wui::WuiRect warmBox { inspectorRect.X + 110.0f, cy, inspectorRect.W - 130.0f, 20.0f };
		if (Wui::DragFloat(ctx, Wui::HashId("vfx.sys.warmup"), warmBox, m_Asset.WarmupTime, 0.1f, 0.0f, 60.0f, theme))
		{
			MarkChanged();
		}
		cy += 24.0f;

		Wui::Label(ctx, { inspectorRect.X + 12.0f, cy + 3.0f }, VfxTr("sys_cull_dist", "视锥剔除距离 (m):"), theme.TextMuted, 10.0f);
		const Wui::WuiRect cullBox { inspectorRect.X + 110.0f, cy, inspectorRect.W - 130.0f, 20.0f };
		if (Wui::DragFloat(ctx, Wui::HashId("vfx.sys.cull"), cullBox, m_Asset.CullDistance, 1.0f, 0.0f, 1000.0f, theme))
		{
			MarkChanged();
		}
		cy += 24.0f;

		Wui::Label(ctx, { inspectorRect.X + 12.0f, cy + 3.0f }, VfxTr("sys_pause_offscreen", "离开视野暂停模拟:"), theme.TextMuted, 10.0f);
		const Wui::WuiRect pauseBox { inspectorRect.X + 110.0f, cy, 20.0f, 20.0f };
		bool pauseOff = m_Asset.PauseWhenOffscreen;
		if (Wui::Checkbox(ctx, Wui::HashId("vfx.sys.pauseoff"), pauseBox, "", pauseOff, theme))
		{
			m_Asset.PauseWhenOffscreen = pauseOff;
			MarkChanged();
		}
		cy += 30.0f;

		Wui::Label(ctx, { inspectorRect.X + 12.0f, cy + 4.0f }, VfxFmt("sys_emitters_count", "包含发射器图层列表 ({count})", {{"count", std::to_string(m_Asset.Emitters.size())}}), theme.Accent, 11.0f);
		cy += 24.0f;
		for (size_t eIdx = 0; eIdx < m_Asset.Emitters.size(); ++eIdx)
		{
			const auto& e = m_Asset.Emitters[eIdx];
			const Wui::WuiRect eCard { inspectorRect.X + 12.0f, cy, inspectorRect.W - 24.0f, 22.0f };
			Wui::BarSurface(ctx, eCard, theme.CardBg, theme.Border);
			std::string eDesc = e.Name + " (" + std::to_string(e.Modules.size()) + " modules, " + std::to_string(e.MaxParticles) + " particles)";
			Wui::Label(ctx, { eCard.X + 6.0f, eCard.Y + 3.0f }, eDesc, e.Enabled ? theme.Text : theme.TextMuted, 10.0f);
			if (PanelTargets::Action(ctx, "vfx.emitter.card." + std::to_string(eIdx), eCard, eDesc, theme,
				true, PanelTargets::Id(m_LoadedPath + "/" + e.Name), "list-item").Activated)
			{
				m_SelectedEmitterIndex = eIdx;
			}
			cy += 26.0f;
		}

		Wui::EndScrollArea(ctx);
	}
	void ParticleEditorPanel::RenderInspector(Wui::WuiContext& ctx, const Wui::WuiRect& inspectorRect, const Wui::WuiTheme& theme, PanelHost& host)
	{
		(void)host;
		Wui::BarSurface(ctx, inspectorRect, theme.PanelBg, theme.Border);

		const Wui::WuiRect headRect { inspectorRect.X, inspectorRect.Y, inspectorRect.W, 28.0f };
		Wui::BarSurface(ctx, headRect, theme.PanelHeader, theme.Border);
		Wui::Label(ctx, { headRect.X + 8.0f, headRect.Y + 7.0f }, VfxTr("inspector_title", "发射器模块栈属性详情"), theme.Accent, 11.5f);

		if (m_SelectedEmitterIndex >= m_Asset.Emitters.size())
		{
			RenderSystemInspector(ctx, inspectorRect, theme);
			return;
		}

		auto& em = m_Asset.Emitters[m_SelectedEmitterIndex];
		const bool isLocked = IsEmitterLocked(m_SelectedEmitterIndex);
		auto& ext = m_EmitterExtended[m_SelectedEmitterIndex];

		float curY = inspectorRect.Y + 32.0f;

		if (isLocked)
		{
			const Wui::WuiRect lockBanner { inspectorRect.X + 6.0f, curY, inspectorRect.W - 12.0f, 22.0f };
			Wui::BarSurface(ctx, lockBanner, theme.CardBg, theme.Warning);
			Wui::Label(ctx, { lockBanner.X + 8.0f, lockBanner.Y + 4.0f }, VfxTr("locked_hint", "[已锁定] 当前发射器已加锁 (只读)"), theme.Warning, 10.5f);
			curY += 26.0f;
		}

		const float scrollAreaH = inspectorRect.H - (curY - inspectorRect.Y) - 4.0f;
		const Wui::WuiRect scrollAreaRect { inspectorRect.X, curY, inspectorRect.W, scrollAreaH };

		float totalCardsHeight = 90.0f;
		totalCardsHeight += 4 * 38.0f;
		if (m_AddModuleStageTarget >= 0)
		{
			totalCardsHeight += 280.0f;
		}
		for (size_t mIdx = 0; mIdx < em.Modules.size(); ++mIdx)
		{
			totalCardsHeight += GetModuleCardHeight(em.Modules[mIdx], mIdx) + 8.0f;
		}
		totalCardsHeight += 80.0f;

		Wui::BeginScrollArea(ctx, scrollAreaRect, totalCardsHeight, m_InspectorScrollY, theme, Wui::HashId("vfx.inspector.scroll"));
		float cy = scrollAreaRect.Y - m_InspectorScrollY;

		// -------------------------------------------------------------
		// -------------------------------------------------------------
		Wui::Label(ctx, { inspectorRect.X + 12.0f, cy + 4.0f }, VfxTr("emitter_summary", "发射器基础概览"), theme.Accent, 11.0f);
		cy += 22.0f;

		const Wui::WuiRect activeToggleRect { inspectorRect.X + 12.0f, cy, 70.0f, 20.0f };
		if (Wui::Checkbox(ctx, Wui::HashId("vfx.em.enabled"), activeToggleRect, VfxTr("lbl_active", "启用"), em.Enabled, theme))
		{
			MarkChanged();
			UpdateLiveSimulationSettings();
		}

		Wui::Label(ctx, { inspectorRect.X + 88.0f, cy + 3.0f }, VfxTr("lbl_duration", "发射时长:"), theme.TextMuted, 10.0f);
		const Wui::WuiRect durRect { inspectorRect.X + 145.0f, cy, inspectorRect.W - 165.0f, 20.0f };
		Wui::Tooltip(ctx, durRect, "Emission active time within the cycle (0.0s follows the system duration)");
		if (Wui::DragFloat(ctx, Wui::HashId("vfx.em.duration"), durRect, em.EmitterDuration, 0.1f, 0.0f, 3600.0f, theme))
		{
			MarkChanged();
			UpdateLiveSimulationSettings();
		}
		cy += 24.0f;

		std::string capInfo = "最大容量: " + std::to_string(em.MaxParticles) + " | 发射率: " + std::to_string(static_cast<int>(em.EmissionRate)) + "/s | 寿命: " + std::to_string(em.Lifetime).substr(0, 3) + "s | 模块数: " + std::to_string(em.Modules.size());
		Wui::Label(ctx, { inspectorRect.X + 12.0f, cy + 2.0f }, capInfo, theme.TextMuted, 9.5f);
		cy += 24.0f;

		// -------------------------------------------------------------
		// -------------------------------------------------------------
		struct StageSectionDef {
			VfxModuleStage Stage;
			std::string Tag;
			std::string Title;
			std::string Subtitle;
			Wui::WuiColor Color;
		} stageDefs[] = {
			{ VfxModuleStage::Emitter, VfxTr("stg_emitter_tag", "[发射器更新]"), VfxTr("stg_emitter_title", "发射器更新阶段"), "控制发射器每秒发射量与瞬时爆发", theme.Info },
			{ VfxModuleStage::Spawn,   VfxTr("stg_spawn_tag", "[粒子生成]"),   VfxTr("stg_spawn_title", "粒子生成阶段"),   "设置粒子生成时的初速度、寿命与几何空间分布", theme.Success },
			{ VfxModuleStage::Update,  VfxTr("stg_update_tag", "[粒子动态更新]"), VfxTr("stg_update_title", "粒子动力学更新阶段"), "逐帧外力积分、随寿命曲线与物理碰撞解算", theme.Warning },
			{ VfxModuleStage::Render,  VfxTr("stg_render_tag", "[粒子渲染]"),   VfxTr("stg_render_title", "粒子渲染配置阶段"), "配置材质、纹理贴图、对齐朝向与渲染管线", theme.Accent }
		};

		const float cardX = inspectorRect.X + 12.0f;
		const float cardW = inspectorRect.W - 24.0f;

		for (size_t s = 0; s < 4; ++s)
		{
			const auto& sd = stageDefs[s];
			const Wui::WuiRect stageHeadRect { inspectorRect.X + 8.0f, cy, inspectorRect.W - 16.0f, 26.0f };
			Wui::BarSurface(ctx, stageHeadRect, theme.PanelHeader, sd.Color);

			Wui::Label(ctx, { stageHeadRect.X + 8.0f, stageHeadRect.Y + 5.0f }, sd.Tag, sd.Color, 10.5f);
			Wui::Label(ctx, { stageHeadRect.X + 128.0f, stageHeadRect.Y + 5.0f }, sd.Title, theme.Text, 10.0f);

			const Wui::WuiRect addBtn { stageHeadRect.X + stageHeadRect.W - 68.0f, stageHeadRect.Y + 3.0f, 62.0f, 20.0f };
			Wui::Tooltip(ctx, addBtn, "Slang");
			if (Wui::Button(ctx, Wui::HashId(("vfx.stg.add_" + std::to_string(s)).c_str()), addBtn, VfxTr("btn_add_module", "+ 添加"), theme))
			{
				m_AddModuleStageTarget = (m_AddModuleStageTarget == static_cast<int>(s)) ? -1 : static_cast<int>(s);
				if (m_AddModuleStageTarget >= 0) RefreshProjectCustomModules();
			}
			cy += 30.0f;

			if (m_AddModuleStageTarget == static_cast<int>(s))
			{
				float menuH = 70.0f;
				if (s == 0) menuH = 68.0f;
				else if (s == 1) menuH = 150.0f;
				else if (s == 2) menuH = 260.0f + static_cast<float>(m_ProjectCustomModules.size() * 22.0f);
				else if (s == 3) menuH = 68.0f;

				const Wui::WuiRect menuRect { inspectorRect.X + 12.0f, cy, inspectorRect.W - 24.0f, menuH };
				Wui::BarSurface(ctx, menuRect, theme.PanelHeader, sd.Color);

				float my = menuRect.Y + 4.0f;
				const auto renderMenuItem = [&](const char* id, const char* label, const VfxModule& mod) {
					const Wui::WuiRect itemRect { menuRect.X + 4.0f, my, menuRect.W - 8.0f, 20.0f };
					if (Wui::Button(ctx, Wui::HashId(id), itemRect, label, theme))
					{
						AddModuleToSelectedEmitter(mod);
						m_AddModuleStageTarget = -1;
					}
					my += 22.0f;
				};

				if (s == 0) // Emitter Update
				{
					renderMenuItem("vfx.stg0.rate", "+ 基础发射速率 (Spawn Rate)", VfxModuleLibrary::CreateSpawnRateModule(50.0f, 500));
					renderMenuItem("vfx.stg0.burst", "+ 瞬时爆发粒子 (Spawn Burst)", VfxModuleLibrary::CreateSpawnBurstModule(1, 0.0f, 500));
				}
				else if (s == 1) // Particle Spawn
				{
					renderMenuItem("vfx.stg1.init", "+ 粒子属性初始化 (Initialize Particle)", VfxModuleLibrary::CreateInitParticleModule(2.0f, 0.3f, 0.05f));
					renderMenuItem("vfx.stg1.cone", "+ 圆锥范围生成 (Cone Location)", VfxModuleLibrary::CreateConeSpawnModule());
					renderMenuItem("vfx.stg1.sphere", "+ 球体范围生成 (Sphere Location)", VfxModuleLibrary::CreateSphereSpawnModule());
					renderMenuItem("vfx.stg1.box", "+ 盒体范围生成 (Box Location)", VfxModuleLibrary::CreateBoxSpawnModule());
					renderMenuItem("vfx.stg1.ring", "+ 圆环范围生成 (Ring Location)", VfxModuleLibrary::CreateRingSpawnModule());
					renderMenuItem("vfx.stg1.point", "+ 单点位置生成 (Point Location)", VfxModuleLibrary::CreatePointSpawnModule());
				}
				else if (s == 2) // Particle Update
				{
					renderMenuItem("vfx.stg2.scale", "+ 随寿命缩放尺寸 (Scale Over Life)", VfxModuleLibrary::CreateScaleOverLifeModule());
					renderMenuItem("vfx.stg2.color", "+ 随寿命颜色变化 (Color Over Life)", VfxModuleLibrary::CreateColorOverLifeModule());
					renderMenuItem("vfx.stg2.rot", "+ 随寿命旋转角速度 (Rotation Over Life)", VfxModuleLibrary::CreateRotationOverLifeModule());
					renderMenuItem("vfx.stg2.shock", "+ 冲击波扩散衰减 (Shockwave Expansion)", VfxModuleLibrary::CreateShockwaveExpansionModule());
					renderMenuItem("vfx.stg2.grav", "+ 重力加速力场 (Gravity Force)", VfxModuleLibrary::CreateGravityModule());
					renderMenuItem("vfx.stg2.drag", "+ 空气阻尼阻力 (Linear Drag)", VfxModuleLibrary::CreateLinearDragModule());
					renderMenuItem("vfx.stg2.noise", "+ 3D 卷曲旋涡扰动 (Curl Noise)", VfxModuleLibrary::CreateCurlNoiseModule());
					renderMenuItem("vfx.stg2.tornado", "+ 龙卷旋风力场 (Vortex Tornado)", VfxModuleLibrary::CreateVortexTornadoModule());
					renderMenuItem("vfx.stg2.attract", "+ 点引力吸引源 (Point Attractor)", VfxModuleLibrary::CreatePointAttractorModule());
					renderMenuItem("vfx.stg2.solve", "+ 动力学解算推进 (Solve Velocity)", VfxModuleLibrary::CreateSolveVelocityModule());

					if (!m_ProjectCustomModules.empty())
					{
						for (size_t pModIdx = 0; pModIdx < m_ProjectCustomModules.size(); ++pModIdx)
						{
							const auto& pMod = m_ProjectCustomModules[pModIdx];
							std::string pId = "vfx.stg2.proj_" + std::to_string(pModIdx);
							std::string pLabel = "[★] " + pMod.Name;
							renderMenuItem(pId.c_str(), pLabel.c_str(), pMod);
						}
					}
				}
				else if (s == 3) // Render
				{
					renderMenuItem("vfx.stg3.sprite", "+ 精灵图渲染器 (Sprite Renderer)", VfxModuleLibrary::CreateSpriteRendererModule());
					renderMenuItem("vfx.stg3.flipbook", "+ 序列帧动画渲染 (SubUV Flipbook)", VfxModuleLibrary::CreateFlipbookModule());
				}

				cy += menuH + 8.0f;
			}

			size_t modCountInStage = 0;
			for (size_t mIdx = 0; mIdx < em.Modules.size(); ++mIdx)
			{
				if (em.Modules[mIdx].Stage == sd.Stage)
				{
					RenderModuleCard(ctx, em.Modules[mIdx], mIdx, cardX, cy, cardW, theme, host);
					modCountInStage++;
				}
			}

			if (modCountInStage == 0)
			{
				Wui::Label(ctx, { inspectorRect.X + 16.0f, cy + 3.0f }, "[阶段为空 - 点击右上方 '+ 添加' 为此阶段装载模块]", theme.TextMuted, 9.5f);
				cy += 22.0f;
			}

			cy += 8.0f;
		}

		cy += 20.0f;
		Wui::EndScrollArea(ctx);

		const float scrollbarW = 6.0f;
		const Wui::WuiRect scrollbarRect { inspectorRect.X + inspectorRect.W - scrollbarW - 2.0f, curY, scrollbarW, scrollAreaH };
		Wui::ScrollBar(ctx, Wui::HashId("vfx.insp.scrollbar"), scrollbarRect, totalCardsHeight, scrollAreaH, m_InspectorScrollY, theme, false);
	}

	// =========================================================================
	// =========================================================================

	void ParticleEditorPanel::AddModuleToSelectedEmitter(const VfxModule& module)
	{
		if (m_SelectedEmitterIndex >= m_Asset.Emitters.size()) return;
		PushUndoSnapshot();
		auto& em = m_Asset.Emitters[m_SelectedEmitterIndex];
		em.Modules.push_back(module);
		MarkChanged();
		SyncSlangShaderFromModules();
		SyncSimulationFromAsset();
		m_StatusFeedback = VfxFmt("status_module_added", "Added module: {name}", {{"name", module.Name}});
	}

	void ParticleEditorPanel::RemoveModuleFromSelectedEmitter(size_t moduleIndex)
	{
		if (m_SelectedEmitterIndex >= m_Asset.Emitters.size()) return;
		auto& em = m_Asset.Emitters[m_SelectedEmitterIndex];
		if (moduleIndex >= em.Modules.size()) return;
		PushUndoSnapshot();
		const std::string name = em.Modules[moduleIndex].Name;
		em.Modules.erase(em.Modules.begin() + moduleIndex);
		MarkChanged();
		SyncSlangShaderFromModules();
		SyncSimulationFromAsset();
		m_StatusFeedback = VfxFmt("status_module_removed", "Removed module: {name}", {{"name", name}});
	}

	void ParticleEditorPanel::MoveModuleUp(size_t moduleIndex)
	{
		if (m_SelectedEmitterIndex >= m_Asset.Emitters.size() || moduleIndex == 0) return;
		auto& em = m_Asset.Emitters[m_SelectedEmitterIndex];
		if (moduleIndex >= em.Modules.size()) return;
		PushUndoSnapshot();
		std::swap(em.Modules[moduleIndex], em.Modules[moduleIndex - 1]);
		MarkChanged();
		SyncSlangShaderFromModules();
		SyncSimulationFromAsset();
	}

	void ParticleEditorPanel::MoveModuleDown(size_t moduleIndex)
	{
		if (m_SelectedEmitterIndex >= m_Asset.Emitters.size()) return;
		auto& em = m_Asset.Emitters[m_SelectedEmitterIndex];
		if (moduleIndex + 1 >= em.Modules.size()) return;
		PushUndoSnapshot();
		std::swap(em.Modules[moduleIndex], em.Modules[moduleIndex + 1]);
		MarkChanged();
		SyncSlangShaderFromModules();
		SyncSimulationFromAsset();
	}

	void ParticleEditorPanel::SyncSlangShaderFromModules()
	{
		if (m_SelectedEmitterIndex >= m_Asset.Emitters.size()) return;
		auto& em = m_Asset.Emitters[m_SelectedEmitterIndex];

		m_SlangShaderBuffer = VfxComputeGenerator::GenerateComputeShaderSource(
			em.Name,
			em.Modules,
			m_Asset.UserParamsFloat,
			m_Asset.UserParamsVec4
		);
		m_SlangCompileError.clear();
		m_SlangCompileSuccess = true;
		m_StatusFeedback = "Slang";
	}

	void ParticleEditorPanel::CompileAndApplySlangShader()
	{
		if (m_SelectedEmitterIndex >= m_Asset.Emitters.size()) return;
		auto& em = m_Asset.Emitters[m_SelectedEmitterIndex];

		std::string err;
		const bool ok = VfxComputeGenerator::ValidateAndCompile(m_SlangShaderBuffer, &err);
		if (ok)
		{
			PushUndoSnapshot();
			em.UseCustomShaderOverride = true;
			em.CustomSlangShaderOverride = m_SlangShaderBuffer;
			m_SlangCompileSuccess = true;
			m_SlangCompileError.clear();
			MarkChanged();
			SyncSimulationFromAsset();
			m_StatusFeedback = VfxTr("status_compiled", "Slang compilation succeeded.");
		}
		else
		{
			m_SlangCompileSuccess = false;
			m_SlangCompileError = err;
			m_StatusFeedback = VfxTr("status_compile_failed", "Slang compilation failed.");
		}
	}

		void ParticleEditorPanel::RenderEmbeddedCurveEditor(Wui::WuiContext& ctx, VfxModuleParam& param, size_t modIdx, size_t pIdx, const Wui::WuiRect& areaRect, const Wui::WuiTheme& theme)
	{
		param.EnsureCurve();
		RenderEmbeddedCurveEditor(ctx, param.Curve, modIdx, pIdx, 0, areaRect, theme);
	}

	void ParticleEditorPanel::RenderEmbeddedCurveEditor(Wui::WuiContext& ctx, CubicBezierCurve& curve, size_t modIdx, size_t pIdx, size_t subIdx, const Wui::WuiRect& areaRect, const Wui::WuiTheme& theme)
	{
		if (curve.KeyframeCount() == 0)
		{
			curve = CubicBezierCurve::EaseOut();
			curve.PrecomputeLut(256);
		}

		Wui::BarSurface(ctx, areaRect, theme.ContentBg, theme.Border);

		const int fullParamId = static_cast<int>(pIdx * 10 + subIdx);
		const bool isThisCurveActive = (m_InlineCurveModIdx == static_cast<int>(modIdx) && m_InlineCurveParamIdx == fullParamId);
		const bool hasSelKf = (isThisCurveActive && m_InlineCurveKfIdx >= 0 && m_InlineCurveKfIdx < static_cast<int>(curve.KeyframeCount()));

		VfxToolRow tools(ctx, theme, areaRect, 20);
		const struct TangentModeBtn {
			TangentMode mode;
			const char* key;
			std::string label;
			std::string tip;
		} tModeBtns[] = {
			{ TangentMode::Clamped, "Flat", VfxTr("curve.flat", "Flat"), VfxTr("curve.flat_tip", "Set both tangents to zero.") },
			{ TangentMode::Aligned, "Smooth", VfxTr("curve.smooth", "Smooth"), VfxTr("curve.smooth_tip", "Smooth the curve tangents.") },
			{ TangentMode::Free, "Linear", VfxTr("curve.linear", "Linear"), VfxTr("curve.linear_tip", "Align tangents with adjacent keys.") },
			{ TangentMode::Broken, "Broken", VfxTr("curve.broken", "Broken"), VfxTr("curve.broken_tip", "Edit the incoming and outgoing tangents separately.") }
		};

		for (const auto& tb : tModeBtns)
		{
			const bool current = hasSelKf && curve.GetKeyframe(m_InlineCurveKfIdx).Mode == tb.mode;
			const auto tbId = "vfx.ecv.tm_" + std::string(tb.key) + "_" + std::to_string(modIdx * 100 + pIdx) + "_" + std::to_string(subIdx);
			if (Wui::ButtonEx(ctx, Wui::HashId(tbId.c_str()), tools.Button(tb.label), tb.label, theme, hasSelKf, current,
				hasSelKf ? tb.tip : VfxTr("curve.select_key", "Select a keyframe first.")))
			{
				if (hasSelKf)
				{
					PushUndoSnapshot();
					auto& kf = curve.GetKeyframeMut(m_InlineCurveKfIdx);
					kf.Mode = tb.mode;
					if (tb.mode == TangentMode::Clamped)
					{
						kf.InTangent = 0.0f;
						kf.OutTangent = 0.0f;
					}
					else if (tb.mode == TangentMode::Aligned)
					{
						curve.AutoSmoothTangents();
					}
					else if (tb.mode == TangentMode::Free)
					{
						if (m_InlineCurveKfIdx + 1 < static_cast<int>(curve.KeyframeCount()))
						{
							const auto& nextKf = curve.GetKeyframe(m_InlineCurveKfIdx + 1);
							float dt = nextKf.Time - kf.Time;
							if (dt > 1e-4f) kf.OutTangent = (nextKf.Value - kf.Value) / dt;
						}
						if (m_InlineCurveKfIdx > 0)
						{
							const auto& prevKf = curve.GetKeyframe(m_InlineCurveKfIdx - 1);
							float dt = kf.Time - prevKf.Time;
							if (dt > 1e-4f) kf.InTangent = (kf.Value - prevKf.Value) / dt;
						}
					}
					curve.PrecomputeLut(256);
					MarkChanged();
					UpdateLiveSimulationSettings();
				}
			}
		}

		const auto editArea = tools.Next(60);
		const float keyWidth = (editArea.W - theme.PadSmall) * 0.5f;
		const Wui::WuiRect addKfBtn {editArea.X, editArea.Y, keyWidth, editArea.H};
		Wui::Tooltip(ctx, addKfBtn, VfxTr("curve.add_tip", "Add a keyframe, or double-click the plot."));
		std::string addKfId = "vfx.ecv.add_" + std::to_string(modIdx * 100 + pIdx) + "_" + std::to_string(subIdx);
		if (Wui::Button(ctx, Wui::HashId(addKfId.c_str()), addKfBtn, "+", theme))
		{
			PushUndoSnapshot();
			float t = 0.5f;
			float v = curve.Evaluate(t);
			size_t nIdx = curve.AddKeyframe(Keyframe(t, v));
			curve.AutoSmoothTangents();
			curve.PrecomputeLut(256);
			m_InlineCurveModIdx = static_cast<int>(modIdx);
			m_InlineCurveParamIdx = fullParamId;
			m_InlineCurveKfIdx = static_cast<int>(nIdx);
			MarkChanged();
			UpdateLiveSimulationSettings();
		}


		const bool canDeleteKf = (hasSelKf && curve.KeyframeCount() > 2);
		const Wui::WuiRect delKfBtn {editArea.X + keyWidth + theme.PadSmall, editArea.Y, keyWidth, editArea.H};
		std::string delKfId = "vfx.ecv.del_" + std::to_string(modIdx * 100 + pIdx) + "_" + std::to_string(subIdx);
		if (Wui::ButtonEx(ctx, Wui::HashId(delKfId.c_str()), delKfBtn, "-", theme, canDeleteKf, false,
			canDeleteKf ? VfxTr("curve.delete_tip", "Delete the selected keyframe.") : VfxTr("curve.keep_two", "Select a keyframe. At least two must remain.")))
		{
			if (canDeleteKf)
			{
				PushUndoSnapshot();
				curve.RemoveKeyframe(static_cast<size_t>(m_InlineCurveKfIdx));
				curve.AutoSmoothTangents();
				curve.PrecomputeLut(256);
				m_InlineCurveKfIdx = std::max(0, m_InlineCurveKfIdx - 1);
				MarkChanged();
				UpdateLiveSimulationSettings();
			}
		}

		if (hasSelKf && tools.Remaining() >= 48 && m_InlineCurveKfIdx < static_cast<int>(curve.KeyframeCount()))
		{
			const auto& key = curve.GetKeyframe(m_InlineCurveKfIdx);
			std::ostringstream readout;
			readout << std::setprecision(3) << "t=" << key.Time << "  v=" << key.Value;
			Wui::LiteralLabel(ctx, {tools.X, tools.Y, tools.Remaining(), tools.Height}, readout.str(), theme.Accent, theme.FontSizeCaption);
		}
		const float plotY = tools.Bottom();
		if (plotY + theme.Pad >= areaRect.Y + areaRect.H) return;
		const float plotH = areaRect.H - (plotY - areaRect.Y) - 3.0f;
		const Wui::WuiRect plotRect { areaRect.X + 20.0f, plotY, areaRect.W - 26.0f, plotH };
		Wui::BarSurface(ctx, plotRect, theme.WindowBg, theme.Border);

		const Wui::WuiColor gridCol { theme.Border.R, theme.Border.G, theme.Border.B, 0.5f };
		for (int s = 0; s <= 2; ++s)
		{
			float frac = static_cast<float>(s) * 0.5f;
			float gx = plotRect.X + frac * plotRect.W;
			Wui::LineSegment(ctx, { gx, plotRect.Y }, { gx, plotRect.Y + plotRect.H }, gridCol, 1.0f);
			float gy = plotRect.Y + (1.0f - frac) * plotRect.H;
			Wui::LineSegment(ctx, { plotRect.X, gy }, { plotRect.X + plotRect.W, gy }, gridCol, 1.0f);
		}
		Wui::Label(ctx, { areaRect.X + 4.0f, plotRect.Y - 2.0f }, "1", theme.TextMuted, 8.0f);
		Wui::Label(ctx, { areaRect.X + 4.0f, plotRect.Y + plotRect.H - 8.0f }, "0", theme.TextMuted, 8.0f);

		auto timeToScreenX = [&](float t) -> float {
			return plotRect.X + std::clamp(t, 0.0f, 1.0f) * plotRect.W;
		};
		auto valToScreenY = [&](float v) -> float {
			return plotRect.Y + (1.0f - std::clamp(v, 0.0f, 1.0f)) * plotRect.H;
		};
		auto screenXToTime = [&](float sx) -> float {
			return std::clamp((sx - plotRect.X) / plotRect.W, 0.0f, 1.0f);
		};
		auto screenYToVal = [&](float sy) -> float {
			return std::clamp(1.0f - (sy - plotRect.Y) / plotRect.H, 0.0f, 1.0f);
		};

		const int samples = 36;
		glm::vec2 prevPt { timeToScreenX(0.0f), valToScreenY(curve.Evaluate(0.0f)) };
		for (int s = 1; s <= samples; ++s)
		{
			float t = static_cast<float>(s) / static_cast<float>(samples);
			float v = curve.Evaluate(t);
			glm::vec2 curPt { timeToScreenX(t), valToScreenY(v) };
			Wui::LineSegment(ctx, prevPt, curPt, theme.Accent, 2.0f);
			prevPt = curPt;
		}

		const glm::vec2 mousePos = ctx.Input().MousePos;

		glm::vec2 selectedKfScreenPt { 0.0f };
		glm::vec2 inHandleScreenPos { 0.0f };
		glm::vec2 outHandleScreenPos { 0.0f };
		bool hoveredInArm = false;
		bool hoveredOutArm = false;

		if (hasSelKf)
		{
			const auto& selKf = curve.GetKeyframe(m_InlineCurveKfIdx);
			selectedKfScreenPt = glm::vec2(timeToScreenX(selKf.Time), valToScreenY(selKf.Value));
			const float armLength = 22.0f;
			float inAngle = std::atan(selKf.InTangent);
			float outAngle = std::atan(selKf.OutTangent);

			inHandleScreenPos = selectedKfScreenPt + glm::vec2(-std::cos(inAngle), std::sin(inAngle)) * armLength;
			outHandleScreenPos = selectedKfScreenPt + glm::vec2(std::cos(outAngle), -std::sin(outAngle)) * armLength;

			Wui::LineSegment(ctx, selectedKfScreenPt, inHandleScreenPos, theme.Info, 1.2f);
			Wui::LineSegment(ctx, selectedKfScreenPt, outHandleScreenPos, theme.Warning, 1.2f);

			const float handleRadius = 3.5f;
			hoveredInArm = (glm::length(mousePos - inHandleScreenPos) <= handleRadius + 2.0f);
			hoveredOutArm = (glm::length(mousePos - outHandleScreenPos) <= handleRadius + 2.0f);

			const Wui::WuiRect inHandleRect { inHandleScreenPos.x - handleRadius, inHandleScreenPos.y - handleRadius, handleRadius * 2.0f, handleRadius * 2.0f };
			const Wui::WuiRect outHandleRect { outHandleScreenPos.x - handleRadius, outHandleScreenPos.y - handleRadius, handleRadius * 2.0f, handleRadius * 2.0f };

			Wui::BarSurface(ctx, inHandleRect, hoveredInArm ? theme.TextBright : theme.Info, theme.Border);
			Wui::BarSurface(ctx, outHandleRect, hoveredOutArm ? theme.TextBright : theme.Warning, theme.Border);
		}

		for (size_t k = 0; k < curve.KeyframeCount(); ++k)
		{
			const auto& kf = curve.GetKeyframe(k);
			glm::vec2 kfPos(timeToScreenX(kf.Time), valToScreenY(kf.Value));
			const float nodeSize = (hasSelKf && m_InlineCurveKfIdx == static_cast<int>(k)) ? 7.0f : 5.0f;
			const Wui::WuiRect nodeRect { kfPos.x - nodeSize * 0.5f, kfPos.y - nodeSize * 0.5f, nodeSize, nodeSize };

			bool isHovered = ctx.IsHovered(nodeRect);

			Wui::WuiColor nodeBg = (hasSelKf && m_InlineCurveKfIdx == static_cast<int>(k))
				? theme.Warning
				: (isHovered ? theme.TextBright : theme.Accent);
			Wui::BarSurface(ctx, nodeRect, nodeBg, theme.Border);
		}

		const std::string curveKey = "vfx.inline.single." + std::to_string(modIdx) + "." + std::to_string(fullParamId);
		const auto input = PanelTargets::Curve(ctx, curveKey,
			InlineCurveOwner(m_LoadedPath, m_Asset, m_SelectedEmitterIndex, modIdx, pIdx), plotRect, curve.KeyframeCount(),
			[&](size_t i)
			{
				const auto& kf = curve.GetKeyframe(i);
				return glm::vec2 { timeToScreenX(kf.Time), valToScreenY(kf.Value) };
			}, hasSelKf ? m_InlineCurveKfIdx : -1, inHandleScreenPos, outHandleScreenPos, 4.0f, 6.0f);
		if (input.Plot.Activated && input.Plot.Released && input.Plot.DoubleClicked)
		{
			PushUndoSnapshot();
			float newT = screenXToTime(input.Plot.ReleasePosition.x);
			float newV = screenYToVal(input.Plot.ReleasePosition.y);
			size_t newIdx = curve.AddKeyframe(Keyframe(newT, newV));
			curve.AutoSmoothTangents();
			curve.PrecomputeLut(256);
			m_InlineCurveModIdx = static_cast<int>(modIdx);
			m_InlineCurveParamIdx = fullParamId;
			m_InlineCurveKfIdx = static_cast<int>(newIdx);
			MarkChanged();
			UpdateLiveSimulationSettings();
		}
		if (input.Point.Pressed)
		{
			m_InlineCurveModIdx = static_cast<int>(modIdx);
			m_InlineCurveParamIdx = fullParamId;
			m_InlineCurveKfIdx = input.Key;
		}
		const auto pointer = input.Position;
		const bool moving = input.Moving && input.Key == m_InlineCurveKfIdx;
		if (moving && input.BeginMove) PushUndoSnapshot();
		if (moving && input.In)
		{
			glm::vec2 delta = pointer - selectedKfScreenPt;
			if (std::abs(delta.x) > 1e-4f)
			{
				float slope = -delta.y / (-delta.x);
				auto& kf = curve.GetKeyframeMut(m_InlineCurveKfIdx);
				kf.InTangent = slope;
				if (kf.Mode != TangentMode::Broken) kf.OutTangent = slope;
				curve.PrecomputeLut(256);
				MarkChanged();
				UpdateLiveSimulationSettings();
			}
		}
		else if (moving && input.Out)
		{
			glm::vec2 delta = pointer - selectedKfScreenPt;
			if (std::abs(delta.x) > 1e-4f)
			{
				float slope = -delta.y / delta.x;
				auto& kf = curve.GetKeyframeMut(m_InlineCurveKfIdx);
				kf.OutTangent = slope;
				if (kf.Mode != TangentMode::Broken) kf.InTangent = slope;
				curve.PrecomputeLut(256);
				MarkChanged();
				UpdateLiveSimulationSettings();
			}
		}
		else if (moving)
		{
			float newT = screenXToTime(pointer.x);
			float newV = screenYToVal(pointer.y);
			auto& kf = curve.GetKeyframeMut(m_InlineCurveKfIdx);
			kf.Time = newT;
			kf.Value = newV;
			curve.PrecomputeLut(256);
			MarkChanged();
			UpdateLiveSimulationSettings();
		}

		if (input.Context.Pressed && input.ContextKey >= 0 && curve.KeyframeCount() > 2)
		{
			PushUndoSnapshot();
			m_InlineCurveModIdx = static_cast<int>(modIdx);
			m_InlineCurveParamIdx = fullParamId;
			curve.RemoveKeyframe(static_cast<size_t>(input.ContextKey));
			curve.AutoSmoothTangents();
			curve.PrecomputeLut(256);
			m_InlineCurveKfIdx = std::max(0, input.ContextKey - 1);
			MarkChanged();
			UpdateLiveSimulationSettings();
		}
	}

	void ParticleEditorPanel::RenderMultiCurveEditor(
		Wui::WuiContext& ctx,
		CubicBezierCurve* curves,
		int curveCount,
		int& activeChannel,
		const std::vector<std::string>& channelNames,
		const std::vector<Wui::WuiColor>& channelColors,
		size_t modIdx,
		size_t pIdx,
		const Wui::WuiRect& areaRect,
		const Wui::WuiTheme& theme)
	{
		if (!curves || curveCount <= 0) return;

		for (int c = 0; c < curveCount; ++c)
		{
			if (curves[c].KeyframeCount() == 0)
			{
				curves[c] = CubicBezierCurve::Linear();
				curves[c].PrecomputeLut(256);
			}
		}

		Wui::BarSurface(ctx, areaRect, theme.ContentBg, theme.Border);

		int curTarget = (activeChannel >= 0 && activeChannel < curveCount) ? activeChannel : 0;
		CubicBezierCurve& curCurve = curves[curTarget];

		const int fullParamId = static_cast<int>(pIdx * 10 + curTarget);
		const bool isThisCurveActive = (m_InlineCurveModIdx == static_cast<int>(modIdx) && m_InlineCurveParamIdx == fullParamId);
		const bool hasSelKf = (isThisCurveActive && m_InlineCurveKfIdx >= 0 && m_InlineCurveKfIdx < static_cast<int>(curCurve.KeyframeCount()));

		VfxToolRow tools(ctx, theme, areaRect, 20);
		for (int c = 0; c < curveCount; ++c)
		{
			const auto chId = "vfx.mcv.ch_" + std::to_string(c) + "_" + std::to_string(modIdx * 100 + pIdx);
			const auto channel = c < static_cast<int>(channelNames.size()) ? channelNames[c] : std::to_string(c);
			const auto name = channel.substr(0, channel.find(' '));
			const auto area = tools.Button(name);
			if (Wui::ButtonEx(ctx, Wui::HashId(chId.c_str()), area, name, theme, true, activeChannel == c,
				VfxFmt("curve.channel_tip", "Edit channel {name}", {{"name", name}})))
			{
				activeChannel = c;
				m_InlineCurveModIdx = static_cast<int>(modIdx);
				m_InlineCurveParamIdx = static_cast<int>(pIdx * 10 + c);
				m_InlineCurveKfIdx = 0;
			}
			Wui::LineSegment(ctx, {area.X, area.Y + area.H}, {area.X + area.W, area.Y + area.H}, channelColors[c], 2);
		}
		const auto all = VfxTr("curve.all", "All");
		const auto allId = "vfx.mcv.all_" + std::to_string(modIdx * 100 + pIdx);
		if (Wui::ButtonEx(ctx, Wui::HashId(allId.c_str()), tools.Button(all), all, theme, true, activeChannel == -1,
			VfxTr("curve.all_tip", "Highlight all channel curves.")))
			activeChannel = activeChannel == -1 ? 0 : -1;

		const struct TangentModeBtn {
			TangentMode mode;
			const char* key;
			std::string label;
			std::string tip;
		} tModeBtns[] = {
			{ TangentMode::Clamped, "Flat", VfxTr("curve.flat", "Flat"), VfxTr("curve.flat_tip", "Set both tangents to zero.") },
			{ TangentMode::Aligned, "Smooth", VfxTr("curve.smooth", "Smooth"), VfxTr("curve.smooth_tip", "Smooth the curve tangents.") },
			{ TangentMode::Free, "Linear", VfxTr("curve.linear", "Linear"), VfxTr("curve.linear_tip", "Align tangents with adjacent keys.") },
			{ TangentMode::Broken, "Broken", VfxTr("curve.broken", "Broken"), VfxTr("curve.broken_tip", "Edit the incoming and outgoing tangents separately.") }
		};

		for (const auto& tb : tModeBtns)
		{
			const bool current = hasSelKf && curCurve.GetKeyframe(m_InlineCurveKfIdx).Mode == tb.mode;
			const auto tbId = "vfx.mcv.tm_" + std::string(tb.key) + "_" + std::to_string(modIdx * 100 + pIdx);
			if (Wui::ButtonEx(ctx, Wui::HashId(tbId.c_str()), tools.Button(tb.label), tb.label, theme, hasSelKf, current,
				hasSelKf ? tb.tip : VfxTr("curve.select_key", "Select a keyframe first.")))
			{
				if (hasSelKf)
				{
					PushUndoSnapshot();
					auto& kf = curCurve.GetKeyframeMut(m_InlineCurveKfIdx);
					kf.Mode = tb.mode;
					if (tb.mode == TangentMode::Clamped)
					{
						kf.InTangent = 0.0f;
						kf.OutTangent = 0.0f;
					}
					else if (tb.mode == TangentMode::Aligned)
					{
						curCurve.AutoSmoothTangents();
					}
					else if (tb.mode == TangentMode::Free)
					{
						if (m_InlineCurveKfIdx + 1 < static_cast<int>(curCurve.KeyframeCount()))
						{
							const auto& nextKf = curCurve.GetKeyframe(m_InlineCurveKfIdx + 1);
							float dt = nextKf.Time - kf.Time;
							if (dt > 1e-4f) kf.OutTangent = (nextKf.Value - kf.Value) / dt;
						}
						if (m_InlineCurveKfIdx > 0)
						{
							const auto& prevKf = curCurve.GetKeyframe(m_InlineCurveKfIdx - 1);
							float dt = kf.Time - prevKf.Time;
							if (dt > 1e-4f) kf.InTangent = (kf.Value - prevKf.Value) / dt;
						}
					}
					curCurve.PrecomputeLut(256);
					MarkChanged();
					UpdateLiveSimulationSettings();
				}
			}
		}

		const auto editArea = tools.Next(60);
		const float keyWidth = (editArea.W - theme.PadSmall) * 0.5f;
		const Wui::WuiRect addKfBtn {editArea.X, editArea.Y, keyWidth, editArea.H};
		Wui::Tooltip(ctx, addKfBtn, VfxTr("curve.add_tip", "Add a keyframe, or double-click the plot."));
		std::string addKfId = "vfx.mcv.add_" + std::to_string(modIdx * 100 + pIdx);
		if (Wui::Button(ctx, Wui::HashId(addKfId.c_str()), addKfBtn, "+", theme))
		{
			PushUndoSnapshot();
			float t = 0.5f;
			float v = curCurve.Evaluate(t);
			size_t nIdx = curCurve.AddKeyframe(Keyframe(t, v));
			curCurve.AutoSmoothTangents();
			curCurve.PrecomputeLut(256);
			m_InlineCurveModIdx = static_cast<int>(modIdx);
			m_InlineCurveParamIdx = fullParamId;
			m_InlineCurveKfIdx = static_cast<int>(nIdx);
			MarkChanged();
			UpdateLiveSimulationSettings();
		}


		const bool canDeleteKf = (hasSelKf && curCurve.KeyframeCount() > 2);
		const Wui::WuiRect delKfBtn {editArea.X + keyWidth + theme.PadSmall, editArea.Y, keyWidth, editArea.H};
		std::string delKfId = "vfx.mcv.del_" + std::to_string(modIdx * 100 + pIdx);
		if (Wui::ButtonEx(ctx, Wui::HashId(delKfId.c_str()), delKfBtn, "-", theme, canDeleteKf, false,
			canDeleteKf ? VfxTr("curve.delete_tip", "Delete the selected keyframe.") : VfxTr("curve.keep_two", "Select a keyframe. At least two must remain.")))
		{
			if (canDeleteKf)
			{
				PushUndoSnapshot();
				curCurve.RemoveKeyframe(static_cast<size_t>(m_InlineCurveKfIdx));
				curCurve.AutoSmoothTangents();
				curCurve.PrecomputeLut(256);
				m_InlineCurveKfIdx = std::max(0, m_InlineCurveKfIdx - 1);
				MarkChanged();
				UpdateLiveSimulationSettings();
			}
		}

		if (hasSelKf && tools.Remaining() >= 48 && m_InlineCurveKfIdx < static_cast<int>(curCurve.KeyframeCount()))
		{
			const auto& key = curCurve.GetKeyframe(m_InlineCurveKfIdx);
			std::ostringstream readout;
			readout << std::setprecision(3) << "t=" << key.Time << "  v=" << key.Value;
			Wui::LiteralLabel(ctx, {tools.X, tools.Y, tools.Remaining(), tools.Height}, readout.str(), theme.Accent, theme.FontSizeCaption);
		}
		const float plotY = tools.Bottom();
		if (plotY + theme.Pad >= areaRect.Y + areaRect.H) return;
		const float plotH = areaRect.H - (plotY - areaRect.Y) - 3.0f;
		const Wui::WuiRect plotRect { areaRect.X + 20.0f, plotY, areaRect.W - 26.0f, plotH };
		Wui::BarSurface(ctx, plotRect, theme.WindowBg, theme.Border);

		const Wui::WuiColor gridCol { theme.Border.R, theme.Border.G, theme.Border.B, 0.5f };
		for (int s = 0; s <= 2; ++s)
		{
			float frac = static_cast<float>(s) * 0.5f;
			float gx = plotRect.X + frac * plotRect.W;
			Wui::LineSegment(ctx, { gx, plotRect.Y }, { gx, plotRect.Y + plotRect.H }, gridCol, 1.0f);
			float gy = plotRect.Y + (1.0f - frac) * plotRect.H;
			Wui::LineSegment(ctx, { plotRect.X, gy }, { plotRect.X + plotRect.W, gy }, gridCol, 1.0f);
		}
		Wui::Label(ctx, { areaRect.X + 4.0f, plotRect.Y - 2.0f }, "1", theme.TextMuted, 8.0f);
		Wui::Label(ctx, { areaRect.X + 4.0f, plotRect.Y + plotRect.H - 8.0f }, "0", theme.TextMuted, 8.0f);

		auto timeToScreenX = [&](float t) -> float {
			return plotRect.X + std::clamp(t, 0.0f, 1.0f) * plotRect.W;
		};
		auto valToScreenY = [&](float v) -> float {
			return plotRect.Y + (1.0f - std::clamp(v, 0.0f, 1.0f)) * plotRect.H;
		};
		auto screenXToTime = [&](float sx) -> float {
			return std::clamp((sx - plotRect.X) / plotRect.W, 0.0f, 1.0f);
		};
		auto screenYToVal = [&](float sy) -> float {
			return std::clamp(1.0f - (sy - plotRect.Y) / plotRect.H, 0.0f, 1.0f);
		};

		const int samples = 36;
		for (int c = 0; c < curveCount; ++c)
		{
			bool isCurActive = (activeChannel == -1 || activeChannel == c);
			float lineWidth = isCurActive ? 2.2f : 1.2f;
			Wui::WuiColor lineCol = channelColors[c];
			if (!isCurActive)
			{
				lineCol.A = 0.35f;
			}

			glm::vec2 prevPt { timeToScreenX(0.0f), valToScreenY(curves[c].Evaluate(0.0f)) };
			for (int s = 1; s <= samples; ++s)
			{
				float t = static_cast<float>(s) / static_cast<float>(samples);
				float v = curves[c].Evaluate(t);
				glm::vec2 curPt { timeToScreenX(t), valToScreenY(v) };
				Wui::LineSegment(ctx, prevPt, curPt, lineCol, lineWidth);
				prevPt = curPt;
			}
		}

		const glm::vec2 mousePos = ctx.Input().MousePos;

		glm::vec2 selectedKfScreenPt { 0.0f };
		glm::vec2 inHandleScreenPos { 0.0f };
		glm::vec2 outHandleScreenPos { 0.0f };
		bool hoveredInArm = false;
		bool hoveredOutArm = false;

		if (hasSelKf)
		{
			const auto& selKf = curCurve.GetKeyframe(m_InlineCurveKfIdx);
			selectedKfScreenPt = glm::vec2(timeToScreenX(selKf.Time), valToScreenY(selKf.Value));
			const float armLength = 22.0f;
			float inAngle = std::atan(selKf.InTangent);
			float outAngle = std::atan(selKf.OutTangent);

			inHandleScreenPos = selectedKfScreenPt + glm::vec2(-std::cos(inAngle), std::sin(inAngle)) * armLength;
			outHandleScreenPos = selectedKfScreenPt + glm::vec2(std::cos(outAngle), -std::sin(outAngle)) * armLength;

			Wui::LineSegment(ctx, selectedKfScreenPt, inHandleScreenPos, theme.Info, 1.2f);
			Wui::LineSegment(ctx, selectedKfScreenPt, outHandleScreenPos, theme.Warning, 1.2f);

			const float handleRadius = 3.5f;
			hoveredInArm = (glm::length(mousePos - inHandleScreenPos) <= handleRadius + 2.0f);
			hoveredOutArm = (glm::length(mousePos - outHandleScreenPos) <= handleRadius + 2.0f);

			const Wui::WuiRect inHandleRect { inHandleScreenPos.x - handleRadius, inHandleScreenPos.y - handleRadius, handleRadius * 2.0f, handleRadius * 2.0f };
			const Wui::WuiRect outHandleRect { outHandleScreenPos.x - handleRadius, outHandleScreenPos.y - handleRadius, handleRadius * 2.0f, handleRadius * 2.0f };

			Wui::BarSurface(ctx, inHandleRect, hoveredInArm ? theme.TextBright : theme.Info, theme.Border);
			Wui::BarSurface(ctx, outHandleRect, hoveredOutArm ? theme.TextBright : theme.Warning, theme.Border);
		}

		for (size_t k = 0; k < curCurve.KeyframeCount(); ++k)
		{
			const auto& kf = curCurve.GetKeyframe(k);
			glm::vec2 kfPos(timeToScreenX(kf.Time), valToScreenY(kf.Value));
			const float nodeSize = (hasSelKf && m_InlineCurveKfIdx == static_cast<int>(k)) ? 7.0f : 5.0f;
			const Wui::WuiRect nodeRect { kfPos.x - nodeSize * 0.5f, kfPos.y - nodeSize * 0.5f, nodeSize, nodeSize };

			bool isHovered = ctx.IsHovered(nodeRect);

			Wui::WuiColor nodeBg = (hasSelKf && m_InlineCurveKfIdx == static_cast<int>(k))
				? theme.Warning
				: (isHovered ? theme.TextBright : channelColors[curTarget]);
			Wui::BarSurface(ctx, nodeRect, nodeBg, theme.Border);
		}

		const std::string curveKey = "vfx.inline.multi." + std::to_string(modIdx) + "." + std::to_string(fullParamId);
		const auto input = PanelTargets::Curve(ctx, curveKey,
			InlineCurveOwner(m_LoadedPath, m_Asset, m_SelectedEmitterIndex, modIdx, pIdx), plotRect, curCurve.KeyframeCount(),
			[&](size_t i)
			{
				const auto& kf = curCurve.GetKeyframe(i);
				return glm::vec2 { timeToScreenX(kf.Time), valToScreenY(kf.Value) };
			}, hasSelKf ? m_InlineCurveKfIdx : -1, inHandleScreenPos, outHandleScreenPos, 4.0f, 6.0f);
		if (input.Plot.Activated && input.Plot.Released && input.Plot.DoubleClicked)
		{
			PushUndoSnapshot();
			float newT = screenXToTime(input.Plot.ReleasePosition.x);
			float newV = screenYToVal(input.Plot.ReleasePosition.y);
			size_t newIdx = curCurve.AddKeyframe(Keyframe(newT, newV));
			curCurve.AutoSmoothTangents();
			curCurve.PrecomputeLut(256);
			m_InlineCurveModIdx = static_cast<int>(modIdx);
			m_InlineCurveParamIdx = fullParamId;
			m_InlineCurveKfIdx = static_cast<int>(newIdx);
			MarkChanged();
			UpdateLiveSimulationSettings();
		}
		if (input.Point.Pressed)
		{
			m_InlineCurveModIdx = static_cast<int>(modIdx);
			m_InlineCurveParamIdx = fullParamId;
			m_InlineCurveKfIdx = input.Key;
		}
		const auto pointer = input.Position;
		const bool moving = input.Moving && input.Key == m_InlineCurveKfIdx;
		if (moving && input.BeginMove) PushUndoSnapshot();
		if (moving && input.In)
		{
			glm::vec2 delta = pointer - selectedKfScreenPt;
			if (std::abs(delta.x) > 1e-4f)
			{
				float slope = -delta.y / (-delta.x);
				auto& kf = curCurve.GetKeyframeMut(m_InlineCurveKfIdx);
				kf.InTangent = slope;
				if (kf.Mode != TangentMode::Broken) kf.OutTangent = slope;
				curCurve.PrecomputeLut(256);
				MarkChanged();
				UpdateLiveSimulationSettings();
			}
		}
		else if (moving && input.Out)
		{
			glm::vec2 delta = pointer - selectedKfScreenPt;
			if (std::abs(delta.x) > 1e-4f)
			{
				float slope = -delta.y / delta.x;
				auto& kf = curCurve.GetKeyframeMut(m_InlineCurveKfIdx);
				kf.OutTangent = slope;
				if (kf.Mode != TangentMode::Broken) kf.InTangent = slope;
				curCurve.PrecomputeLut(256);
				MarkChanged();
				UpdateLiveSimulationSettings();
			}
		}
		else if (moving)
		{
			float newT = screenXToTime(pointer.x);
			float newV = screenYToVal(pointer.y);
			auto& kf = curCurve.GetKeyframeMut(m_InlineCurveKfIdx);
			kf.Time = newT;
			kf.Value = newV;
			curCurve.PrecomputeLut(256);
			MarkChanged();
			UpdateLiveSimulationSettings();
		}

		if (input.Context.Pressed && input.ContextKey >= 0 && curCurve.KeyframeCount() > 2)
		{
			PushUndoSnapshot();
			m_InlineCurveModIdx = static_cast<int>(modIdx);
			m_InlineCurveParamIdx = fullParamId;
			curCurve.RemoveKeyframe(static_cast<size_t>(input.ContextKey));
			curCurve.AutoSmoothTangents();
			curCurve.PrecomputeLut(256);
			m_InlineCurveKfIdx = std::max(0, input.ContextKey - 1);
			MarkChanged();
			UpdateLiveSimulationSettings();
		}
	}

	float ParticleEditorPanel::GetModuleCardHeight(const VfxModule& mod, size_t modIdx) const
	{
		const float headerH = 26.0f;
		float cardH = headerH + 8.0f; // 34.0f base (header + padding)

		const std::string modKey = mod.Id + "_" + std::to_string(modIdx);
		auto it = m_ModuleSourceExpanded.find(modKey);
		if (it != m_ModuleSourceExpanded.end() && it->second)
		{
			cardH += 130.0f;
		}

		if (mod.Enabled)
		{
			if (mod.Id == "mod.render.sprite")
			{
				cardH += 6 * 24.0f + 6.0f; // 150.0f
			}
			else
			{
				for (const auto& p : mod.Parameters)
				{
					if (p.Type == VfxParamType::Vec3)
					{
						if (p.SplitAxes)
						{
							cardH += 24.0f;
							for (int a = 0; a < 3; ++a)
							{
								if (p.AxisMode[a] == VfxParamMode::Curve) cardH += 24.0f + (p.AxisCurveExpanded[a] ? 116.0f : 0.0f);
								else if (p.AxisMode[a] == VfxParamMode::RandomRange) cardH += 48.0f;
								else cardH += 24.0f;
							}
						}
						else
						{
							if (p.Mode == VfxParamMode::Curve) cardH += 24.0f + (p.CurveExpanded ? 120.0f : 0.0f);
							else if (p.Mode == VfxParamMode::RandomRange) cardH += 48.0f;
							else cardH += 24.0f;
						}
					}
					else if (p.Type == VfxParamType::Vec4 && p.Name.find("Color") != std::string::npos)
					{
						if (p.SplitColor)
						{
							cardH += 24.0f;
							for (int c = 0; c < 4; ++c)
							{
								if (p.ColorMode[c] == VfxParamMode::Curve) cardH += 24.0f + (p.ColorCurveExpanded[c] ? 116.0f : 0.0f);
								else if (p.ColorMode[c] == VfxParamMode::RandomRange) cardH += 48.0f;
								else cardH += 24.0f;
							}
						}
						else
						{
							if (p.Mode == VfxParamMode::Curve) cardH += 24.0f + (p.CurveExpanded ? 120.0f : 0.0f);
							else if (p.Mode == VfxParamMode::RandomRange) cardH += 48.0f;
							else cardH += 24.0f;
						}
					}
					else if (p.Type == VfxParamType::Float)
					{
						if (p.Mode == VfxParamMode::Curve) cardH += 24.0f + (p.CurveExpanded ? 116.0f : 0.0f);
						else if (p.Mode == VfxParamMode::RandomRange) cardH += 48.0f;
						else cardH += 24.0f;
					}
					else
					{
						cardH += 24.0f;
					}
				}
			}
		}

		return cardH;
	}

	void ParticleEditorPanel::RenderModuleCard(Wui::WuiContext& ctx, VfxModule& mod, size_t modIdx, float cardX, float& curY, float cardW, const Wui::WuiTheme& theme, PanelHost& host)
	{
		const float cardContentH = GetModuleCardHeight(mod, modIdx);
		const Wui::WuiRect cardRect { cardX, curY, cardW, cardContentH };
		Wui::BarSurface(ctx, cardRect, theme.CardBg, theme.Border);

		const float headerH = 26.0f;
		const std::string modKey = mod.Id + "_" + std::to_string(modIdx);
		const bool isSourceExpanded = m_ModuleSourceExpanded[modKey];

		float hx = cardRect.X + 6.0f;
		const float hy = cardRect.Y + 3.0f;

		const Wui::WuiRect enCheck { hx, hy + 2.0f, 16.0f, 16.0f };
		if (Wui::Checkbox(ctx, Wui::HashId((std::string("vfx.mod.en_") + std::to_string(modIdx)).c_str()), enCheck, "", mod.Enabled, theme))
		{
			PushUndoSnapshot();
			SyncSlangShaderFromModules();
			SyncSimulationFromAsset();
		}
		hx += 20.0f;

		Wui::WuiColor badgeCol { 0.9f, 0.55f, 0.2f, 1.0f };
		const char* badgeText = "[动态]";
		if (mod.Stage == VfxModuleStage::Emitter)
		{
			badgeCol = theme.Info;
			badgeText = "[发射]";
		}
		else if (mod.Stage == VfxModuleStage::Spawn)
		{
			badgeCol = theme.Success;
			badgeText = "[生成]";
		}
		else if (mod.Stage == VfxModuleStage::Render)
		{
			badgeCol = theme.Accent;
			badgeText = "[渲染]";
		}
		Wui::Label(ctx, { hx, hy + 3.0f }, badgeText, badgeCol, 9.5f);
		hx += 52.0f;

		const Wui::WuiRect modTitleRect { hx, hy, cardRect.W - 190.0f, 22.0f };
		Wui::Tooltip(ctx, modTitleRect, mod.Description.empty() ? mod.Name : mod.Description);
		std::string localizedModName = LocalizeModuleName(mod.Id, mod.Name);
Wui::Label(ctx, { hx, hy + 3.0f }, localizedModName, mod.Enabled ? theme.Text : theme.TextMuted, 10.5f);

		float rx = cardRect.X + cardRect.W - 22.0f;

		const Wui::WuiRect delBtn { rx, hy, 18.0f, 20.0f };
		Wui::Tooltip(ctx, delBtn, "Remove this module from the stack");
		if (Wui::Button(ctx, Wui::HashId((std::string("vfx.mod.del_") + std::to_string(modIdx)).c_str()), delBtn, "X", theme))
		{
			RemoveModuleFromSelectedEmitter(modIdx);
			return;
		}
		rx -= 22.0f;

		const Wui::WuiRect srcBtn { rx - 20.0f, hy, 38.0f, 20.0f };
		Wui::Tooltip(ctx, srcBtn, isSourceExpanded ? "Slang" : "Slang");
		if (Wui::Button(ctx, Wui::HashId((std::string("vfx.mod.src_") + std::to_string(modIdx)).c_str()), srcBtn, isSourceExpanded ? VfxTr("btn_collapse", "收起") : VfxTr("btn_source", "源码"), theme))
		{
			m_ModuleSourceExpanded[modKey] = !isSourceExpanded;
		}
		rx -= 44.0f;

		const Wui::WuiRect dnBtn { rx, hy, 20.0f, 20.0f };
		Wui::Tooltip(ctx, dnBtn, "Move later in execution order");
		if (Wui::Button(ctx, Wui::HashId((std::string("vfx.mod.dn_") + std::to_string(modIdx)).c_str()), dnBtn, "↓", theme))
		{
			MoveModuleDown(modIdx);
			return;
		}
		rx -= 22.0f;

		const Wui::WuiRect upBtn { rx, hy, 20.0f, 20.0f };
		Wui::Tooltip(ctx, upBtn, "Move earlier in execution order");
		if (Wui::Button(ctx, Wui::HashId((std::string("vfx.mod.up_") + std::to_string(modIdx)).c_str()), upBtn, "↑", theme))
		{
			MoveModuleUp(modIdx);
			return;
		}

		float fieldY = cardRect.Y + headerH + 4.0f;

		// =============================================================
		// Industry standard VFX particle system architecture:
		// =============================================================
		if (mod.Id == "mod.render.sprite" && mod.Enabled && m_SelectedEmitterIndex < m_Asset.Emitters.size())
		{
			auto& em = m_Asset.Emitters[m_SelectedEmitterIndex];
			const bool isLocked = IsEmitterLocked(m_SelectedEmitterIndex);
			const float comboW = std::max(1.0f, cardRect.W - 124.0f);
			const auto assetRow = [&](bool texture)
			{
				const std::string label = texture ? VfxTr("lbl_texture", "Main texture:")
					: VfxTr("lbl_material", "Material:");
				Wui::Label(ctx, { cardRect.X + 10.0f, fieldY + 3.0f }, label, theme.TextMuted, 10.0f);
				const Wui::WuiRect field { cardRect.X + 110.0f, fieldY, comboW, 20.0f };
				fieldY += 24.0f;

				std::string& path = texture ? em.Material.TexturePath : em.Material.MaterialPath;
				std::string picked = path;
				Editor::AssetFieldOptions options;
				options.Extensions = texture ? ".wtex|.png" : ".wmat";
				options.Enabled = !isLocked && !host.IsReadOnlyMode();
				options.Owner = m_LoadedPath + "/" + std::to_string(m_AssetBindingRevision) + "/"
					+ std::to_string(m_SelectedEmitterIndex) + "/" + em.Name + "/" + modKey;
				options.EmptyLabel = texture ? VfxTr("texture_default", "White (1 × 1)")
					: VfxTr("material_default", "Default material");
				options.Tooltip = texture
					? VfxTr("texture_tip", "Clear to use a white texture. The fire flipbook uses a 4 × 4 grid.")
					: VfxTr("material_tip", "Clear to use the default particle material.");
				const std::string key = (texture ? "vfx.rend.tex_combo_" : "vfx.rend.mat_combo_")
					+ std::to_string(modIdx);
				if (!Editor::AssetReferenceField(ctx, Wui::HashId(key.c_str()), field, label, picked, options, host)
					|| picked == path || !options.Enabled)
					return;

				PushUndoSnapshot();
				path = picked;
				if (texture && std::filesystem::u8path(picked).stem() == "fire_flipbook_4x4")
				{
					em.Material.SubUVTilesX = 4;
					em.Material.SubUVTilesY = 4;
				}
				MarkChanged();
				UpdateLiveSimulationSettings();
			};
			assetRow(false);
			assetRow(true);

			Wui::Label(ctx, { cardRect.X + 10.0f, fieldY + 3.0f }, "(Blend):", theme.TextMuted, 10.0f);
			static const std::vector<std::string> s_RendBlendOpts = {
				VfxTr("blend_alpha", "透明混合 (AlphaBlend)"),
				VfxTr("blend_additive", "加色叠加 (Additive)"),
				VfxTr("blend_multiply", "正片叠底 (Multiply)"),
				VfxTr("blend_opaque", "完全不透明 (Opaque)")
			};
			int curBlendIdx = (em.Material.BlendMode == ParticleBlendMode::Additive) ? 1 :
			                  ((em.Material.BlendMode == ParticleBlendMode::Multiply) ? 2 :
			                  ((em.Material.BlendMode == ParticleBlendMode::Opaque) ? 3 : 0));
			const Wui::WuiRect blendRect { cardRect.X + 110.0f, fieldY, comboW, 20.0f };
			if (!isLocked && Wui::Combo(ctx, Wui::HashId((std::string("vfx.rend.bld_") + std::to_string(modIdx)).c_str()), blendRect, "", s_RendBlendOpts, curBlendIdx, theme))
			{
				PushUndoSnapshot();
				if (curBlendIdx == 1) em.Material.BlendMode = ParticleBlendMode::Additive;
				else if (curBlendIdx == 2) em.Material.BlendMode = ParticleBlendMode::Multiply;
				else if (curBlendIdx == 3) em.Material.BlendMode = ParticleBlendMode::Opaque;
				else em.Material.BlendMode = ParticleBlendMode::AlphaBlend;
				mod.SetFloat("BlendMode", static_cast<float>(curBlendIdx));
				MarkChanged();
				UpdateLiveSimulationSettings();
			}
			fieldY += 24.0f;

			Wui::Label(ctx, { cardRect.X + 10.0f, fieldY + 3.0f }, "(Facing):", theme.TextMuted, 10.0f);
			static const std::vector<std::string> s_RendFacingOpts = {
				VfxTr("facing_billboard", "面向摄像机 (Billboard)"),
				VfxTr("facing_horizontal", "水平贴地 (HorizontalQuad)"),
				VfxTr("facing_stretched", "沿速度拉伸 (StretchedVelocity)"),
				VfxTr("facing_quad2d", "2D平面朝向 (Quad2D)")
			};
			int curFacingIdx = (em.FacingMode == ParticleRenderMode::HorizontalQuad) ? 1 :
			                   ((em.FacingMode == ParticleRenderMode::StretchedVelocity) ? 2 :
			                   ((em.FacingMode == ParticleRenderMode::Quad2D) ? 3 : 0));
			const Wui::WuiRect facingRect { cardRect.X + 110.0f, fieldY, comboW, 20.0f };
			if (!isLocked && Wui::Combo(ctx, Wui::HashId((std::string("vfx.rend.fc_") + std::to_string(modIdx)).c_str()), facingRect, "", s_RendFacingOpts, curFacingIdx, theme))
			{
				PushUndoSnapshot();
				if (curFacingIdx == 1) em.FacingMode = ParticleRenderMode::HorizontalQuad;
				else if (curFacingIdx == 2) em.FacingMode = ParticleRenderMode::StretchedVelocity;
				else if (curFacingIdx == 3) em.FacingMode = ParticleRenderMode::Quad2D;
				else em.FacingMode = ParticleRenderMode::Billboard;
				em.Material.FacingMode = em.FacingMode;
				mod.SetFloat("FacingMode", static_cast<float>(curFacingIdx));
				MarkChanged();
				UpdateLiveSimulationSettings();
			}
			fieldY += 24.0f;

			Wui::Label(ctx, { cardRect.X + 10.0f, fieldY + 3.0f }, "(HDR):", theme.TextMuted, 10.0f);
			const Wui::WuiRect emissiveRect { cardRect.X + 110.0f, fieldY, comboW, 20.0f };
			Wui::Tooltip(ctx, emissiveRect, "HDR");
			if (!isLocked && Wui::DragFloat(ctx, Wui::HashId((std::string("vfx.rend.emiss_") + std::to_string(modIdx)).c_str()), emissiveRect, em.Material.EmissiveBoost, 0.1f, 0.1f, 20.0f, theme))
			{
				mod.SetFloat("EmissiveBoost", em.Material.EmissiveBoost);
				MarkChanged();
				UpdateLiveSimulationSettings();
			}
			fieldY += 24.0f;

			Wui::Label(ctx, { cardRect.X + 10.0f, fieldY + 3.0f }, "SubUV sequence slice:", theme.TextMuted, 10.0f);
			const float subUvHalfW = (comboW - 6.0f) * 0.5f;
			float fTilesX = static_cast<float>(em.Material.SubUVTilesX);
			float fTilesY = static_cast<float>(em.Material.SubUVTilesY);
			const Wui::WuiRect uvXRect { cardRect.X + 110.0f, fieldY, subUvHalfW, 20.0f };
			const Wui::WuiRect uvYRect { cardRect.X + 110.0f + subUvHalfW + 6.0f, fieldY, subUvHalfW, 20.0f };
			Wui::Tooltip(ctx, uvXRect, "SubUV");
			if (!isLocked && Wui::DragFloat(ctx, Wui::HashId((std::string("vfx.rend.uvx_") + std::to_string(modIdx)).c_str()), uvXRect, fTilesX, 1.0f, 1.0f, 16.0f, theme))
			{
				em.Material.SubUVTilesX = static_cast<uint32_t>(fTilesX);
				MarkChanged();
				UpdateLiveSimulationSettings();
			}
			Wui::Tooltip(ctx, uvYRect, "SubUV");
			if (!isLocked && Wui::DragFloat(ctx, Wui::HashId((std::string("vfx.rend.uvy_") + std::to_string(modIdx)).c_str()), uvYRect, fTilesY, 1.0f, 1.0f, 16.0f, theme))
			{
				em.Material.SubUVTilesY = static_cast<uint32_t>(fTilesY);
				MarkChanged();
				UpdateLiveSimulationSettings();
			}
			fieldY += 24.0f;
		}
		else if (mod.Enabled)
		{
			for (size_t pIdx = 0; pIdx < mod.Parameters.size(); ++pIdx)
			{
				auto& param = mod.Parameters[pIdx];
				const float rowH = 24.0f;

				bool isMultiComponent = (param.Type == VfxParamType::Vec3) || (param.Type == VfxParamType::Vec4 && param.Name.find("Color") != std::string::npos);
				if (isMultiComponent)
				{
					bool isSplit = (param.Type == VfxParamType::Vec3) ? param.SplitAxes : param.SplitColor;
					const Wui::WuiRect chevronRect { cardRect.X + 6.0f, fieldY + 2.0f, 18.0f, 18.0f };
					const std::string tip = isSplit ? "Click to collapse into combined mode" : "Click to expand channel components";
					if (Wui::TreeChevron(ctx, Wui::HashId((std::string("vfx.p.tree_chev_") + std::to_string(modIdx * 100 + pIdx)).c_str()),
						chevronRect, isSplit, theme, tip))
					{
						PushUndoSnapshot();
						if (param.Type == VfxParamType::Vec3)
						{
							param.SplitAxes = !param.SplitAxes;
							if (param.SplitAxes) param.EnsureAxisCurves();
						}
						else
						{
							param.SplitColor = !param.SplitColor;
							if (param.SplitColor) param.EnsureColorCurves();
						}
						MarkChanged();
						UpdateLiveSimulationSettings();
					}

					const Wui::WuiRect labelRect { cardRect.X + 28.0f, fieldY, 80.0f, 20.0f };
					Wui::Tooltip(ctx, labelRect, LocalizeParamTooltip(param.Name, param.Tooltip));
					Wui::Label(ctx, { cardRect.X + 28.0f, fieldY + 3.0f }, LocalizeParamName(param.Name) + ":", theme.Text, 10.0f);
				}
				else
				{
					const Wui::WuiRect labelRect { cardRect.X + 28.0f, fieldY, 80.0f, 20.0f };
					Wui::Tooltip(ctx, labelRect, LocalizeParamTooltip(param.Name, param.Tooltip));
					Wui::Label(ctx, { cardRect.X + 28.0f, fieldY + 3.0f }, LocalizeParamName(param.Name) + ":", theme.TextMuted, 10.0f);
				}

				const Wui::WuiRect expBtn { cardRect.X + cardRect.W - 28.0f, fieldY, 22.0f, 20.0f };
				Wui::Tooltip(ctx, expBtn, param.IsExposed ? "Exposed as a public system parameter (Inspector/script driven)" : "Click to expose this parameter (editable in external Inspector)");
				const char* expLabel = param.IsExposed ? "●" : "○";
				if (param.IsExposed) Wui::BarSurface(ctx, expBtn, theme.Selection, theme.Accent);
				if (Wui::Button(ctx, Wui::HashId((std::string("vfx.p.exp_") + std::to_string(modIdx * 100 + pIdx)).c_str()), expBtn, expLabel, theme))
				{
					PushUndoSnapshot();
					param.IsExposed = !param.IsExposed;
					if (param.IsExposed)
					{
						if (param.ExposedName.empty()) param.ExposedName = param.Name;
						m_Asset.UserParamsFloat[param.ExposedName] = param.FloatVal;
					}
					else
					{
						m_Asset.UserParamsFloat.erase(param.ExposedName);
					}
					SyncSlangShaderFromModules();
				}

				const float valW = cardRect.W - 150.0f;
				const Wui::WuiRect valRect { cardRect.X + 110.0f, fieldY, valW, 20.0f };

				if (param.Name.find("Mode") != std::string::npos || param.Name == "FacingMode" || param.Name == "BlendMode")
				{
					std::vector<std::string> comboOpts;
					if (param.Name == "BlendMode")
					{
						comboOpts = {
							VfxTr("blend_alpha", "透明混合 (AlphaBlend)"),
							VfxTr("blend_additive", "加色叠加 (Additive)"),
							VfxTr("blend_multiply", "正片叠底 (Multiply)"),
							VfxTr("blend_opaque", "完全不透明 (Opaque)")
						};
					}
					else if (param.Name == "FacingMode")
					{
						comboOpts = {
							VfxTr("facing_billboard", "面向摄像机 (Billboard)"),
							VfxTr("facing_horizontal", "水平贴地 (HorizontalQuad)"),
							VfxTr("facing_stretched", "沿速度拉伸 (StretchedVelocity)"),
							VfxTr("facing_quad2d", "2D平面朝向 (Quad2D)")
						};
					}
					else if (param.Name == "AnimationMode")
					{
						comboOpts = {
							VfxTr("anim_mode_loop", "循环播放 (Looping FPS)"),
							VfxTr("anim_mode_lifetime", "随生命周期单次 (Lifetime One-Shot)")
						};
					}
					else
					{
						comboOpts = { "模式 0", "模式 1", "模式 2" };
					}

				int selected = static_cast<int>(param.FloatVal);
				if (selected < 0 || selected >= static_cast<int>(comboOpts.size())) selected = 0;
				Wui::Tooltip(ctx, valRect, param.Tooltip.empty() ? (param.Name + " enum selection") : param.Tooltip);
				if (Wui::Combo(ctx, Wui::HashId((std::string("vfx.combo_") + std::to_string(modIdx * 100 + pIdx)).c_str()), valRect, "", comboOpts, selected, theme))
				{
					param.FloatVal = static_cast<float>(selected);
					MarkChanged();
					UpdateLiveSimulationSettings();
				}
				fieldY += 24.0f;
				}
				else if (param.Type == VfxParamType::Vec4 && param.Name.find("Color") != std::string::npos)
				{
					if (!param.SplitColor)
					{
						std::vector<std::string> modeOptions = { "常量", "随机", "曲线" };
						int curMode = static_cast<int>(param.Mode);
						const Wui::WuiRect modeComboRect { cardRect.X + cardRect.W - 96.0f, fieldY, 66.0f, 20.0f };
						Wui::Tooltip(ctx, modeComboRect, "Select color evaluation mode (constant / random two-color / lifetime Bezier curves)");
						if (Wui::Combo(ctx, Wui::HashId((std::string("vfx.p.cmcombo_") + std::to_string(modIdx * 100 + pIdx)).c_str()), modeComboRect, "", modeOptions, curMode, theme))
						{
							PushUndoSnapshot();
							param.Mode = static_cast<VfxParamMode>(curMode);
							if (param.Mode == VfxParamMode::Curve) param.EnsureColorCurves();
							MarkChanged();
							UpdateLiveSimulationSettings();
						}

						const float cValW = cardRect.W - 225.0f;
						const Wui::WuiRect cValRect { cardRect.X + 110.0f, fieldY, cValW, 20.0f };

						if (param.Mode == VfxParamMode::Constant)
						{
		Wui::Tooltip(ctx, cValRect, param.Tooltip.empty() ? (param.Name + " - click to open the color picker (wheel/HEX/alpha)") : param.Tooltip);
							if (Wui::ColorField(ctx, Wui::HashId((std::string("vfx.cf_") + std::to_string(modIdx * 100 + pIdx)).c_str()), cValRect, param.VecVal, theme))
							{
								MarkChanged();
								UpdateLiveSimulationSettings();
							}
							fieldY += 24.0f;
						}
						else if (param.Mode == VfxParamMode::RandomRange)
						{
							Wui::Tooltip(ctx, cValRect, param.Tooltip.empty() ? (param.Name + "(Min Color)") : param.Tooltip);
							if (Wui::ColorField(ctx, Wui::HashId((std::string("vfx.cf_min_") + std::to_string(modIdx * 100 + pIdx)).c_str()), cValRect, param.RandomMinVec, theme))
							{
								MarkChanged();
								UpdateLiveSimulationSettings();
							}
							fieldY += 24.0f;

							const Wui::WuiRect cVal2Rect { cardRect.X + 110.0f, fieldY, cardRect.W - 138.0f, 20.0f };
							Wui::Label(ctx, { cardRect.X + 24.0f, fieldY + 3.0f }, VfxTr("lbl_max", "(最大值):"), theme.TextMuted, 9.5f);
							if (Wui::ColorField(ctx, Wui::HashId((std::string("vfx.cf_max_") + std::to_string(modIdx * 100 + pIdx)).c_str()), cVal2Rect, param.RandomMaxVec, theme))
							{
								MarkChanged();
								UpdateLiveSimulationSettings();
							}
							fieldY += 24.0f;
						}
						else if (param.Mode == VfxParamMode::Curve)
						{
							Wui::Tooltip(ctx, cValRect, param.Tooltip.empty() ? (param.Name + "(Base Color)") : param.Tooltip);
							if (Wui::ColorField(ctx, Wui::HashId((std::string("vfx.cf_base_") + std::to_string(modIdx * 100 + pIdx)).c_str()), cValRect, param.VecVal, theme))
							{
								MarkChanged();
								UpdateLiveSimulationSettings();
							}

							const Wui::WuiRect foldBtn { cardRect.X + cardRect.W - 146.0f, fieldY, 46.0f, 20.0f };
							if (Wui::Button(ctx, Wui::HashId((std::string("vfx.p.cfold_") + std::to_string(modIdx * 100 + pIdx)).c_str()), foldBtn, param.CurveExpanded ? VfxTr("curve.collapse", "Collapse") : VfxTr("curve.expand", "Expand"), theme))
							{
								param.CurveExpanded = !param.CurveExpanded;
							}

							fieldY += 24.0f;
							if (param.CurveExpanded)
							{
								param.EnsureColorCurves();
								std::vector<std::string> chNames = { "R ", "G ", "B ", "A " };
								std::vector<Wui::WuiColor> chCols = {
									theme.AxisX,
									theme.AxisY,
									theme.AxisZ,
									theme.Text
								};
								const float curveBoxH = 112.0f;
								const Wui::WuiRect inlineCurveRect { cardRect.X + 8.0f, fieldY, cardRect.W - 16.0f, curveBoxH };
								RenderMultiCurveEditor(ctx, param.ColorCurves, 4, param.ActiveColorCurveChannel, chNames, chCols, modIdx, pIdx, inlineCurveRect, theme);
								fieldY += curveBoxH + 4.0f;
							}
						}
					}
					else
					{
						fieldY += 24.0f;
						static const char* s_ColorTreeLabels[4] = { "  ├─ R:", "  ├─ G:", "  ├─ B:", "  └─ A:" };
						static const char* s_ColorIds[4] = { "r", "g", "b", "a" };
						const Wui::WuiColor s_ColorChannelCols[4] = {
							theme.AxisX,
							theme.AxisY,
							theme.AxisZ,
						theme.Text
						};
						std::vector<std::string> cModeOpts = { "常量", "随机", "曲线" };

						for (int c = 0; c < 4; ++c)
						{
							float& cVal = (&param.VecVal.x)[c];
							Wui::Label(ctx, { cardRect.X + 16.0f, fieldY + 3.0f }, s_ColorTreeLabels[c], s_ColorChannelCols[c], 9.5f);

							int curMode = static_cast<int>(param.ColorMode[c]);
							const Wui::WuiRect cModeRect { cardRect.X + cardRect.W - 96.0f, fieldY, 66.0f, 20.0f };
							if (Wui::Combo(ctx, Wui::HashId((std::string("vfx.mod.col_m_") + s_ColorIds[c] + "_" + std::to_string(modIdx * 100 + pIdx)).c_str()), cModeRect, "", cModeOpts, curMode, theme))
							{
								param.ColorMode[c] = static_cast<VfxParamMode>(curMode);
								if (param.ColorMode[c] == VfxParamMode::Curve) param.EnsureColorCurves();
								MarkChanged();
								UpdateLiveSimulationSettings();
							}

							const float cValW = cardRect.W - 225.0f;
							const Wui::WuiRect cValRect { cardRect.X + 110.0f, fieldY, cValW, 20.0f };

							if (param.ColorMode[c] == VfxParamMode::Constant)
							{
								if (Wui::DragFloat(ctx, Wui::HashId((std::string("vfx.mod.col_") + s_ColorIds[c] + "_" + std::to_string(modIdx * 100 + pIdx)).c_str()), cValRect, cVal, 0.01f, 0.0f, 10.0f, theme))
								{
									MarkChanged();
									UpdateLiveSimulationSettings();
								}
								fieldY += 24.0f;
							}
							else if (param.ColorMode[c] == VfxParamMode::RandomRange)
							{
								if (Wui::DragFloat(ctx, Wui::HashId((std::string("vfx.mod.col_rmin_") + s_ColorIds[c] + "_" + std::to_string(modIdx * 100 + pIdx)).c_str()), cValRect, param.ColorRandomMin[c], 0.01f, 0.0f, 10.0f, theme)) { MarkChanged(); UpdateLiveSimulationSettings(); }
								fieldY += 24.0f;

								const Wui::WuiRect cVal2Rect { cardRect.X + 110.0f, fieldY, cardRect.W - 138.0f, 20.0f };
								Wui::Label(ctx, { cardRect.X + 24.0f, fieldY + 3.0f }, VfxTr("lbl_max_indented", "  最大值:"), theme.TextMuted, 9.5f);
								if (Wui::DragFloat(ctx, Wui::HashId((std::string("vfx.mod.col_rmax_") + s_ColorIds[c] + "_" + std::to_string(modIdx * 100 + pIdx)).c_str()), cVal2Rect, param.ColorRandomMax[c], 0.01f, 0.0f, 10.0f, theme)) { MarkChanged(); UpdateLiveSimulationSettings(); }
								fieldY += 24.0f;
							}
							else if (param.ColorMode[c] == VfxParamMode::Curve)
							{
								if (Wui::DragFloat(ctx, Wui::HashId((std::string("vfx.mod.col_") + s_ColorIds[c] + "_" + std::to_string(modIdx * 100 + pIdx)).c_str()), cValRect, cVal, 0.01f, 0.0f, 10.0f, theme)) { MarkChanged(); UpdateLiveSimulationSettings(); }

								const Wui::WuiRect cFoldBtn { cardRect.X + cardRect.W - 146.0f, fieldY, 46.0f, 20.0f };
								if (Wui::Button(ctx, Wui::HashId((std::string("vfx.mod.col_fold_") + s_ColorIds[c] + "_" + std::to_string(modIdx * 100 + pIdx)).c_str()), cFoldBtn, param.ColorCurveExpanded[c] ? VfxTr("curve.collapse", "Collapse") : VfxTr("curve.expand", "Expand"), theme))
								{
									param.ColorCurveExpanded[c] = !param.ColorCurveExpanded[c];
								}

								fieldY += 24.0f;
								if (param.ColorCurveExpanded[c])
								{
									const float curveBoxH = 108.0f;
									const Wui::WuiRect inlineCurveRect { cardRect.X + 8.0f, fieldY, cardRect.W - 16.0f, curveBoxH };
									RenderEmbeddedCurveEditor(ctx, param.ColorCurves[c], modIdx, pIdx, c + 1, inlineCurveRect, theme);
									fieldY += curveBoxH + 4.0f;
								}
							}
						}
					}
				}
				else if (param.Type == VfxParamType::Float)
				{
					std::vector<std::string> modeOptions = { "常量", "随机", "曲线" };
				int curMode = static_cast<int>(param.Mode);
					const Wui::WuiRect modeComboRect { cardRect.X + cardRect.W - 96.0f, fieldY, 66.0f, 20.0f };
					Wui::Tooltip(ctx, modeComboRect, "Select parameter evaluation mode (constant / random range / lifetime curve)");
					if (Wui::Combo(ctx, Wui::HashId((std::string("vfx.p.mcombo_") + std::to_string(modIdx * 100 + pIdx)).c_str()), modeComboRect, "", modeOptions, curMode, theme))
					{
						PushUndoSnapshot();
						param.Mode = static_cast<VfxParamMode>(curMode);
						if (param.Mode == VfxParamMode::Curve) param.EnsureCurve();
						MarkChanged();
						UpdateLiveSimulationSettings();
					}

					const float valW = cardRect.W - 208.0f;
					const Wui::WuiRect valRect { cardRect.X + 110.0f, fieldY, valW, 20.0f };

					if (param.Mode == VfxParamMode::Constant)
					{
						Wui::Tooltip(ctx, valRect, param.Tooltip.empty() ? param.Name : param.Tooltip);
						if (Wui::DragFloat(ctx, Wui::HashId((std::string("vfx.mod.val_") + std::to_string(modIdx * 100 + pIdx)).c_str()), valRect, param.FloatVal, param.Step, param.Min, param.Max, theme))
						{
							if (param.IsExposed)
							{
								m_Asset.UserParamsFloat[param.ExposedName.empty() ? param.Name : param.ExposedName] = param.FloatVal;
							}
							MarkChanged();
							UpdateLiveSimulationSettings();
						}
						fieldY += 24.0f;
					}
					else if (param.Mode == VfxParamMode::RandomRange)
					{
						const float halfValW = (valW - 6.0f) * 0.5f;
						if (Wui::DragFloat(ctx, Wui::HashId((std::string("vfx.mod.rmin_") + std::to_string(modIdx * 100 + pIdx)).c_str()), { valRect.X, valRect.Y, halfValW, valRect.H }, param.RandomMin, param.Step, param.Min, param.Max, theme)) { MarkChanged(); UpdateLiveSimulationSettings(); }
						if (Wui::DragFloat(ctx, Wui::HashId((std::string("vfx.mod.rmax_") + std::to_string(modIdx * 100 + pIdx)).c_str()), { valRect.X + halfValW + 6.0f, valRect.Y, halfValW, valRect.H }, param.RandomMax, param.Step, param.Min, param.Max, theme)) { MarkChanged(); UpdateLiveSimulationSettings(); }
						fieldY += 24.0f;
					}
					else if (param.Mode == VfxParamMode::Curve)
					{
						const Wui::WuiRect foldBtn { cardRect.X + cardRect.W - 146.0f, fieldY, 46.0f, 20.0f };
						Wui::Tooltip(ctx, foldBtn, param.CurveExpanded ? VfxTr("curve.collapse_tip", "Collapse the inline curve.") : VfxTr("curve.expand_tip", "Expand the inline curve."));
						if (Wui::Button(ctx, Wui::HashId((std::string("vfx.p.fold_") + std::to_string(modIdx * 100 + pIdx)).c_str()), foldBtn, param.CurveExpanded ? VfxTr("curve.collapse", "Collapse") : VfxTr("curve.expand", "Expand"), theme))
						{
							param.CurveExpanded = !param.CurveExpanded;
						}

						fieldY += 24.0f;
						if (param.CurveExpanded)
						{
							const float curveBoxH = 108.0f;
							const Wui::WuiRect inlineCurveRect { cardRect.X + 8.0f, fieldY, cardRect.W - 16.0f, curveBoxH };
							RenderEmbeddedCurveEditor(ctx, param.Curve, modIdx, pIdx, 0, inlineCurveRect, theme);
							fieldY += curveBoxH + 4.0f;
						}
					}
				}
				else if (param.Type == VfxParamType::Vec3)
				{
					if (!param.SplitAxes)
					{
						std::vector<std::string> modeOptions = { "常量", "随机", "曲线" };
					int curMode = static_cast<int>(param.Mode);
						const Wui::WuiRect modeComboRect { cardRect.X + cardRect.W - 96.0f, fieldY, 66.0f, 20.0f };
						Wui::Tooltip(ctx, modeComboRect, "Select vector evaluation mode (constant / random range / lifetime Bezier curves)");
						if (Wui::Combo(ctx, Wui::HashId((std::string("vfx.p.v3m_") + std::to_string(modIdx * 100 + pIdx)).c_str()), modeComboRect, "", modeOptions, curMode, theme))
						{
							PushUndoSnapshot();
							param.Mode = static_cast<VfxParamMode>(curMode);
							if (param.Mode == VfxParamMode::Curve) param.EnsureAxisCurves();
							MarkChanged();
							UpdateLiveSimulationSettings();
						}

						const float vValW = cardRect.W - 225.0f;
						const Wui::WuiRect vValRect { cardRect.X + 110.0f, fieldY, vValW, 20.0f };
						const float subW = (vValW - 8.0f) / 3.0f;

						if (param.Mode == VfxParamMode::Constant)
						{
							if (Wui::DragFloat(ctx, Wui::HashId((std::string("vfx.mod.v3x_") + std::to_string(modIdx * 100 + pIdx)).c_str()), { vValRect.X, vValRect.Y, subW, vValRect.H }, param.VecVal.x, param.Step, param.Min, param.Max, theme))
							{
								MarkChanged();
								UpdateLiveSimulationSettings();
							}
							if (Wui::DragFloat(ctx, Wui::HashId((std::string("vfx.mod.v3y_") + std::to_string(modIdx * 100 + pIdx)).c_str()), { vValRect.X + subW + 4.0f, vValRect.Y, subW, vValRect.H }, param.VecVal.y, param.Step, param.Min, param.Max, theme))
							{
								MarkChanged();
								UpdateLiveSimulationSettings();
							}
							if (Wui::DragFloat(ctx, Wui::HashId((std::string("vfx.mod.v3z_") + std::to_string(modIdx * 100 + pIdx)).c_str()), { vValRect.X + (subW + 4.0f) * 2.0f, vValRect.Y, subW, vValRect.H }, param.VecVal.z, param.Step, param.Min, param.Max, theme))
							{
								MarkChanged();
								UpdateLiveSimulationSettings();
							}
							fieldY += 24.0f;
						}
						else if (param.Mode == VfxParamMode::RandomRange)
						{
							Wui::Tooltip(ctx, vValRect, param.Tooltip.empty() ? (param.Name + "(Min)") : param.Tooltip);
							if (Wui::DragFloat(ctx, Wui::HashId((std::string("vfx.mod.v3rminx_") + std::to_string(modIdx * 100 + pIdx)).c_str()), { vValRect.X, vValRect.Y, subW, vValRect.H }, param.RandomMinVec.x, param.Step, param.Min, param.Max, theme)) { MarkChanged(); UpdateLiveSimulationSettings(); }
							if (Wui::DragFloat(ctx, Wui::HashId((std::string("vfx.mod.v3rminy_") + std::to_string(modIdx * 100 + pIdx)).c_str()), { vValRect.X + subW + 4.0f, vValRect.Y, subW, vValRect.H }, param.RandomMinVec.y, param.Step, param.Min, param.Max, theme)) { MarkChanged(); UpdateLiveSimulationSettings(); }
							if (Wui::DragFloat(ctx, Wui::HashId((std::string("vfx.mod.v3rminz_") + std::to_string(modIdx * 100 + pIdx)).c_str()), { vValRect.X + (subW + 4.0f) * 2.0f, vValRect.Y, subW, vValRect.H }, param.RandomMinVec.z, param.Step, param.Min, param.Max, theme)) { MarkChanged(); UpdateLiveSimulationSettings(); }
							fieldY += 24.0f;

							const Wui::WuiRect vVal2Rect { cardRect.X + 110.0f, fieldY, cardRect.W - 138.0f, 20.0f };
							const float sub2W = (vVal2Rect.W - 8.0f) / 3.0f;
							Wui::Label(ctx, { cardRect.X + 24.0f, fieldY + 3.0f }, VfxTr("lbl_max", "(最大值):"), theme.TextMuted, 9.5f);
							if (Wui::DragFloat(ctx, Wui::HashId((std::string("vfx.mod.v3rmaxx_") + std::to_string(modIdx * 100 + pIdx)).c_str()), { vVal2Rect.X, vVal2Rect.Y, sub2W, vVal2Rect.H }, param.RandomMaxVec.x, param.Step, param.Min, param.Max, theme)) { MarkChanged(); UpdateLiveSimulationSettings(); }
							if (Wui::DragFloat(ctx, Wui::HashId((std::string("vfx.mod.v3rmaxy_") + std::to_string(modIdx * 100 + pIdx)).c_str()), { vVal2Rect.X + sub2W + 4.0f, vVal2Rect.Y, sub2W, vVal2Rect.H }, param.RandomMaxVec.y, param.Step, param.Min, param.Max, theme)) { MarkChanged(); UpdateLiveSimulationSettings(); }
							if (Wui::DragFloat(ctx, Wui::HashId((std::string("vfx.mod.v3rmaxz_") + std::to_string(modIdx * 100 + pIdx)).c_str()), { vVal2Rect.X + (sub2W + 4.0f) * 2.0f, vVal2Rect.Y, sub2W, vVal2Rect.H }, param.RandomMaxVec.z, param.Step, param.Min, param.Max, theme)) { MarkChanged(); UpdateLiveSimulationSettings(); }
							fieldY += 24.0f;
						}
						else if (param.Mode == VfxParamMode::Curve)
						{
							if (Wui::DragFloat(ctx, Wui::HashId((std::string("vfx.mod.v3x_") + std::to_string(modIdx * 100 + pIdx)).c_str()), { vValRect.X, vValRect.Y, subW, vValRect.H }, param.VecVal.x, param.Step, param.Min, param.Max, theme))
							{
								MarkChanged();
								UpdateLiveSimulationSettings();
							}
							if (Wui::DragFloat(ctx, Wui::HashId((std::string("vfx.mod.v3y_") + std::to_string(modIdx * 100 + pIdx)).c_str()), { vValRect.X + subW + 4.0f, vValRect.Y, subW, vValRect.H }, param.VecVal.y, param.Step, param.Min, param.Max, theme))
							{
								MarkChanged();
								UpdateLiveSimulationSettings();
							}
							if (Wui::DragFloat(ctx, Wui::HashId((std::string("vfx.mod.v3z_") + std::to_string(modIdx * 100 + pIdx)).c_str()), { vValRect.X + (subW + 4.0f) * 2.0f, vValRect.Y, subW, vValRect.H }, param.VecVal.z, param.Step, param.Min, param.Max, theme))
							{
								MarkChanged();
								UpdateLiveSimulationSettings();
							}

							const Wui::WuiRect foldBtn { cardRect.X + cardRect.W - 146.0f, fieldY, 46.0f, 20.0f };
							if (Wui::Button(ctx, Wui::HashId((std::string("vfx.p.v3fold_") + std::to_string(modIdx * 100 + pIdx)).c_str()), foldBtn, param.CurveExpanded ? VfxTr("curve.collapse", "Collapse") : VfxTr("curve.expand", "Expand"), theme))
							{
								param.CurveExpanded = !param.CurveExpanded;
							}

							fieldY += 24.0f;
							if (param.CurveExpanded)
							{
								param.EnsureAxisCurves();
								std::vector<std::string> chNames = { "X ", "Y ", "Z " };
								std::vector<Wui::WuiColor> chCols = {
									theme.AxisX,
									theme.AxisY,
									theme.AxisZ
								};
								const float curveBoxH = 112.0f;
								const Wui::WuiRect inlineCurveRect { cardRect.X + 8.0f, fieldY, cardRect.W - 16.0f, curveBoxH };
								RenderMultiCurveEditor(ctx, param.AxisCurve, 3, param.ActiveAxisCurveChannel, chNames, chCols, modIdx, pIdx, inlineCurveRect, theme);
								fieldY += curveBoxH + 4.0f;
							}
						}
					}
					else
					{
						fieldY += 24.0f;
						static const char* s_AxisTreeLabels[3] = { "  ├─ X:", "  ├─ Y:", "  └─ Z:" };
						static const char* s_AxisIds[3] = { "x", "y", "z" };
						const Wui::WuiColor s_AxisColors[3] = {
							theme.AxisX,
							theme.AxisY,
						theme.AxisZ
						};
						std::vector<std::string> axisModeOpts = { "常量", "随机", "曲线" };

						for (int a = 0; a < 3; ++a)
						{
							float& aVal = (&param.VecVal.x)[a];
							Wui::Label(ctx, { cardRect.X + 16.0f, fieldY + 3.0f }, s_AxisTreeLabels[a], s_AxisColors[a], 9.5f);

						int aCurMode = static_cast<int>(param.AxisMode[a]);
							const Wui::WuiRect aModeRect { cardRect.X + cardRect.W - 96.0f, fieldY, 66.0f, 20.0f };
							if (Wui::Combo(ctx, Wui::HashId((std::string("vfx.mod.ax_m_") + s_AxisIds[a] + "_" + std::to_string(modIdx * 100 + pIdx)).c_str()), aModeRect, "", axisModeOpts, aCurMode, theme))
							{
								param.AxisMode[a] = static_cast<VfxParamMode>(aCurMode);
								if (param.AxisMode[a] == VfxParamMode::Curve) param.EnsureAxisCurve(a);
								MarkChanged();
								UpdateLiveSimulationSettings();
							}

							const float aValW = cardRect.W - 225.0f;
							const Wui::WuiRect aValRect { cardRect.X + 110.0f, fieldY, aValW, 20.0f };

							if (param.AxisMode[a] == VfxParamMode::Constant)
							{
								if (Wui::DragFloat(ctx, Wui::HashId((std::string("vfx.mod.ax_") + s_AxisIds[a] + "_" + std::to_string(modIdx * 100 + pIdx)).c_str()), aValRect, aVal, param.Step, param.Min, param.Max, theme))
								{
									MarkChanged();
									UpdateLiveSimulationSettings();
								}
								fieldY += 24.0f;
							}
							else if (param.AxisMode[a] == VfxParamMode::RandomRange)
							{
								if (Wui::DragFloat(ctx, Wui::HashId((std::string("vfx.mod.ax_rmin_") + s_AxisIds[a] + "_" + std::to_string(modIdx * 100 + pIdx)).c_str()), aValRect, param.AxisRandomMin[a], param.Step, param.Min, param.Max, theme)) { MarkChanged(); UpdateLiveSimulationSettings(); }
								fieldY += 24.0f;

								const Wui::WuiRect aVal2Rect { cardRect.X + 110.0f, fieldY, cardRect.W - 138.0f, 20.0f };
								Wui::Label(ctx, { cardRect.X + 24.0f, fieldY + 3.0f }, VfxTr("lbl_max_indented", "  最大值:"), theme.TextMuted, 9.5f);
								if (Wui::DragFloat(ctx, Wui::HashId((std::string("vfx.mod.ax_rmax_") + s_AxisIds[a] + "_" + std::to_string(modIdx * 100 + pIdx)).c_str()), aVal2Rect, param.AxisRandomMax[a], param.Step, param.Min, param.Max, theme)) { MarkChanged(); UpdateLiveSimulationSettings(); }
								fieldY += 24.0f;
							}
							else if (param.AxisMode[a] == VfxParamMode::Curve)
							{
								if (Wui::DragFloat(ctx, Wui::HashId((std::string("vfx.mod.ax_") + s_AxisIds[a] + "_" + std::to_string(modIdx * 100 + pIdx)).c_str()), aValRect, aVal, param.Step, param.Min, param.Max, theme)) { MarkChanged(); UpdateLiveSimulationSettings(); }

								const Wui::WuiRect aFoldBtn { cardRect.X + cardRect.W - 146.0f, fieldY, 46.0f, 20.0f };
								if (Wui::Button(ctx, Wui::HashId((std::string("vfx.mod.ax_fold_") + s_AxisIds[a] + "_" + std::to_string(modIdx * 100 + pIdx)).c_str()), aFoldBtn, param.AxisCurveExpanded[a] ? VfxTr("curve.collapse", "Collapse") : VfxTr("curve.expand", "Expand"), theme))
								{
									param.AxisCurveExpanded[a] = !param.AxisCurveExpanded[a];
								}

								fieldY += 24.0f;
								if (param.AxisCurveExpanded[a])
								{
									const float curveBoxH = 108.0f;
									const Wui::WuiRect inlineCurveRect { cardRect.X + 8.0f, fieldY, cardRect.W - 16.0f, curveBoxH };
									RenderEmbeddedCurveEditor(ctx, param.AxisCurve[a], modIdx, pIdx, a + 1, inlineCurveRect, theme);
									fieldY += curveBoxH + 4.0f;
								}
							}
						}
					}
				}
			}
		}

		if (isSourceExpanded)
		{
			const Wui::WuiRect srcBox { cardRect.X + 8.0f, fieldY, cardRect.W - 16.0f, 120.0f };
			Wui::BarSurface(ctx, srcBox, theme.ContentBg, theme.Border);

			std::istringstream stream(mod.SlangSource);
			std::string line;
			float lineY = srcBox.Y + 4.0f;
			while (std::getline(stream, line) && lineY < srcBox.Y + srcBox.H - 14.0f)
			{
				Wui::WuiColor col = theme.Text;
				if (line.find("//") != std::string::npos) col = theme.TextMuted;
				else if (line.find("Velocity") != std::string::npos || line.find("Position") != std::string::npos)
					col = theme.Accent;
				Wui::Label(ctx, { srcBox.X + 6.0f, lineY }, line, col, 9.5f);
				lineY += 14.0f;
			}
			fieldY += 126.0f;
		}

		curY += cardContentH + 8.0f;
	}

	void ParticleEditorPanel::RenderSlangShaderView(Wui::WuiContext& ctx, const Wui::WuiRect& rect, const Wui::WuiTheme& theme, PanelHost& host)
	{
		(void)host;
		const Wui::WuiRect toolbar { rect.X, rect.Y, rect.W, 36.0f };
		Wui::BarSurface(ctx, toolbar, theme.PanelHeader, theme.Border);

		float cx = toolbar.X + 10.0f;
		Wui::Label(ctx, { cx, toolbar.Y + 10.0f }, "Slang 统一计算着色器", theme.Accent, 11.5f);
		cx += 360.0f;

		const Wui::WuiRect applyBtn { cx, toolbar.Y + 6.0f, 160.0f, 24.0f };
		Wui::Tooltip(ctx, applyBtn, VfxTr("slang_apply_tip", "编译并应用 Slang GPU 着色器 (Ctrl+Enter)"));
		if (Wui::Button(ctx, Wui::HashId("vfx.slang.apply"), applyBtn, VfxTr("btn_apply_ctrl_enter", "[应用修改 (Ctrl+Enter)]"), theme))
		{
			CompileAndApplySlangShader();
		}
		cx += 166.0f;

		const Wui::WuiRect syncBtn { cx, toolbar.Y + 6.0f, 120.0f, 24.0f };
		Wui::Tooltip(ctx, syncBtn, VfxTr("slang_sync_tip", "放弃手动修改，从模块栈重新生成统一着色器代码"));
		if (Wui::Button(ctx, Wui::HashId("vfx.slang.sync"), syncBtn, "[重构] 从模块栈重新生成", theme))
		{
			SyncSlangShaderFromModules();
		}
		cx += 128.0f;

		if (!m_SlangCompileError.empty())
		{
			Wui::Label(ctx, { cx, toolbar.Y + 10.0f }, " " + m_SlangCompileError.substr(0, 60), theme.Danger, 10.0f);
		}
		else if (m_SlangCompileSuccess)
		{
			Wui::Label(ctx, { cx, toolbar.Y + 10.0f }, "Slang (SPIR-V 1.3)", theme.Success, 10.0f);
		}

		const Wui::WuiRect codeBox { rect.X, rect.Y + 40.0f, rect.W, rect.H - 40.0f };
		Wui::BarSurface(ctx, codeBox, theme.ContentBg, theme.Border);

		if (m_SlangShaderBuffer.empty())
		{
			SyncSlangShaderFromModules();
		}

		std::istringstream stream(m_SlangShaderBuffer);
		std::string line;
		int lineIdx = 0;
		float lineY = codeBox.Y + 8.0f - m_SlangScrollY;
		const float lineHeight = 18.0f;

		const glm::vec2 mousePos = ctx.Input().MousePos;
		const bool hovered = (mousePos.x >= codeBox.X && mousePos.x <= codeBox.X + codeBox.W &&
		                      mousePos.y >= codeBox.Y && mousePos.y <= codeBox.Y + codeBox.H);
		if (hovered && std::abs(ctx.Input().Wheel) > 0.01f)
		{
			m_SlangScrollY = std::max(0.0f, m_SlangScrollY - ctx.Input().Wheel * 36.0f);
		}

		while (std::getline(stream, line))
		{
			lineIdx++;
			if (lineY >= codeBox.Y && lineY <= codeBox.Y + codeBox.H - lineHeight)
			{
				Wui::Label(ctx, { codeBox.X + 8.0f, lineY }, std::to_string(lineIdx), theme.TextDisabled, 9.5f);

				Wui::WuiColor textCol = theme.Text;
				if (line.find("//") != std::string::npos)
				{
					textCol = theme.TextMuted;
				}
				else if (line.find("struct") != std::string::npos || line.find("float") != std::string::npos ||
				         line.find("uint") != std::string::npos || line.find("void") != std::string::npos ||
				         line.find("cbuffer") != std::string::npos)
				{
					textCol = theme.Info;
				}
				else if (line.find("[numthreads") != std::string::npos || line.find("[[vk") != std::string::npos)
				{
					textCol = theme.Warning;
				}
				else if (line.find("CS_Spawn") != std::string::npos || line.find("CS_Update") != std::string::npos)
				{
					textCol = theme.Accent;
				}

				Wui::Label(ctx, { codeBox.X + 42.0f, lineY }, line, textCol, 10.5f);
			}
			lineY += lineHeight;
		}
	}

	void ParticleEditorPanel::RenderDataView(Wui::WuiContext& ctx, const Wui::WuiRect& rect, const Wui::WuiTheme& theme, PanelHost& host)
	{
		(void)host;
		const Wui::WuiRect codeToolbar { rect.X, rect.Y, rect.W, 36.0f };
		Wui::BarSurface(ctx, codeToolbar, theme.PanelHeader, theme.Border);

		float cx = codeToolbar.X + 8.0f;
		const Wui::WuiRect applyBtn { cx, codeToolbar.Y + 6.0f, 150.0f, 24.0f };
		Wui::Tooltip(ctx, applyBtn, VfxTr("yaml_apply_tip", "编译并应用 YAML 清单配置至视口 (Ctrl+Enter)"));
		if (Wui::Button(ctx, Wui::HashId("vfx.data.apply"), applyBtn, VfxTr("btn_apply_ctrl_enter", "[应用修改 (Ctrl+Enter)]"), theme))
		{
			ApplyCodeToAsset();
		}
		cx += 156.0f;

		const Wui::WuiRect syncBtn { cx, codeToolbar.Y + 6.0f, 120.0f, 24.0f };
		Wui::Tooltip(ctx, syncBtn, VfxTr("yaml_sync_tip", "从当前视口与图层状态重新同步生成 YAML 清单"));
		if (Wui::Button(ctx, Wui::HashId("vfx.data.sync"), syncBtn, "[重构] 从视口重新生成", theme))
		{
			SyncCodeFromAsset();
		}
		cx += 128.0f;

		Wui::Label(ctx, { cx, codeToolbar.Y + 10.0f }, "数据清单配置", theme.TextMuted, 10.0f);

		const Wui::WuiRect codeBox { rect.X, rect.Y + 40.0f, rect.W, rect.H - 40.0f };
		Wui::BarSurface(ctx, codeBox, theme.ContentBg, theme.Border);

		std::istringstream stream(m_CodeBuffer);
		std::string line;
		int lineIdx = 0;
		float lineY = codeBox.Y + 8.0f - m_CodeScrollY;
		const float lineHeight = 18.0f;

		const glm::vec2 mousePos = ctx.Input().MousePos;
		const bool hovered = (mousePos.x >= codeBox.X && mousePos.x <= codeBox.X + codeBox.W &&
		                      mousePos.y >= codeBox.Y && mousePos.y <= codeBox.Y + codeBox.H);
		if (hovered && std::abs(ctx.Input().Wheel) > 0.01f)
		{
			m_CodeScrollY = std::max(0.0f, m_CodeScrollY - ctx.Input().Wheel * 36.0f);
		}

		while (std::getline(stream, line))
		{
			lineIdx++;
			if (lineY >= codeBox.Y && lineY <= codeBox.Y + codeBox.H - lineHeight)
			{
				Wui::Label(ctx, { codeBox.X + 8.0f, lineY }, std::to_string(lineIdx), theme.TextDisabled, 9.5f);
				Wui::WuiColor textCol = theme.Text;
				if (line.find(":") != std::string::npos && line.find("-") == std::string::npos)
				{
					if (line.find("Emitters") != std::string::npos || line.find("Name") != std::string::npos)
						textCol = theme.Accent;
					else
						textCol = theme.Text;
				}
				else if (line.find("-") != std::string::npos)
				{
					textCol = theme.Warning;
				}
				Wui::Label(ctx, { codeBox.X + 36.0f, lineY }, line, textCol, 10.5f);
			}
			lineY += lineHeight;
		}
	}

} // namespace World

namespace World
{
	void ParticleEditorPanel::BindDocumentView(EditorViewState& view)
	{
		view.Text(m_CustomModuleCodeBuffer);
		view.Copy(m_ViewMode, m_SelectedEmitterIndex, m_CodeScrollY, m_SlangScrollY, m_SelectedCodeLine,
			m_ModuleSourceExpanded, m_CustomModuleListScrollY, m_CustomModuleEditorScrollY, m_CustomModuleParamsScrollY,
			m_OutlinerWidth, m_TimelineHeight, m_InspectorWidth, m_FilterText, m_OutlinerScrollY, m_CameraDistance,
			m_OrbitYaw, m_OrbitPitch, m_CameraFocus, m_TargetCameraFocus, m_DisplayMode, m_HeatmapMode, m_BoundsMode,
			m_ShowSpawnGizmo, m_IsPlaying, m_PlaybackSpeed, m_TimelineCurvesExpanded, m_ActiveCurveTarget,
			m_SelectedKeyframeIndex, m_InlineCurveModIdx, m_InlineCurveParamIdx, m_InlineCurveKfIdx, m_InspectorScrollY,
			m_CardSpawningExpanded, m_CardShapeExpanded, m_CardForcesExpanded, m_CardSizeRotationExpanded,
			m_CardColorAlphaExpanded, m_CardRenderersExpanded, m_StageExpanded, m_CardCollisionExpanded,
			m_CurvingModuleIndex);
		view.Init(m_RenamingEmitterIndex, -1);
		view.Init(m_HoveredGizmoHandle, -1);
		view.Init(m_ActiveGizmoHandle, -1);
		view.Init(m_HoveredKeyframeIndex, -1);
		view.Init(m_AddModuleStageTarget, -1);
		view.Fresh(m_PendingPreviewCapture, m_AddModuleMenuOpen, m_CustomModuleMenuOpen,
			m_CustomModuleMenuPos, m_TemplateMenuOpen, m_NewEmitterMenuOpen, m_IsOrbiting, m_IsPanning,
			m_LastMousePos, m_IsDraggingGizmo, m_GizmoDragInitialParam, m_GizmoDragStartPos,
			m_IsScrubbing, m_IsDraggingKeyframe, m_IsDraggingInlineKf, m_IsDraggingInlineInHandle,
			m_IsDraggingInlineOutHandle, m_IsDraggingInHandle, m_IsDraggingOutHandle, m_DragStartMouse,
			m_DragKeyframeStartTime, m_DragKeyframeStartVal, m_HoveredInHandle, m_HoveredOutHandle,
			m_ContextMenuOpen, m_ContextMenuPos, m_ContextMenuTargetEmitter, m_ContextMenuTargetCard,
			m_AddModulePopupOpen, m_SaveKey, m_SaveFolder, m_SaveName, m_SaveError);
		view.Fresh(m_PreviewRenderer, m_PreviewGpuDevice, m_PreviewScene, m_PreviewEntity, m_PreviewTextureId,
			m_UiTextureGeneration, m_CurrentRenderedTexture, m_PreviewParticles, m_PreviewAssets,
			m_LivePools, m_SimTime, m_ViewRevision);
		view.Init(m_PreviewPath, "__vfx_editor_preview_" + std::to_string(static_cast<uint64_t>(UUID())) + ".wvfx");
		view.ReleasePreview = [this](bool) {
			auto& registry = Wui::WuiTextureRegistry::Get();
			if (m_PreviewTextureId && registry.Generation() == m_UiTextureGeneration)
				registry.Update(m_PreviewTextureId, nullptr);
			m_PreviewTextureId = 0;
			ReleasePreviewResources();
		};
	}
}
