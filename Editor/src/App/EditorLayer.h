#pragma once

#include <cstddef>
#include "World.h"
#include "World/Gameplay/Runtime/GameHost.h"
#include "World/Events/KeyEvent.h"
#include "World/Events/ApplicationEvent.h"
#include "World/Renderer/SceneRenderer.h"
#include "World/Renderer/EditorCamera3D.h"
#include "World/Renderer/AssetHotReload.h"
#include "World/Script/Runtime/ScriptFileWatch.h"
#include "World/Modules/GameModuleReload.h"
#include "Document/EditorDocument.h"
#include "World/UI/UiHost.h"
#include "World/Command/CommandHistory.h"
#include "World/Scene/SelectionFilter.h"
#include "World/WUI/WuiCommand.h"
#include "World/WUI/WuiGizmo.h"
#include "WUI/Shell/EditorShell.h"
#include "AiControl/AiControlServer.h"
#include "Build/ProjectBuildRunner.h"
#include "HotReload/EditorHotReloadHost.h"
#include <atomic>
#include <functional>
#include <string>
#include <thread>
namespace World
{
	// Script hot reload operates on components by reference (defined in Scene/Components.h).
	// PLUG-T3:插件管理器(定义在 World/Plugins/PluginManager.h;这里只前置声明 ——
	// 析构在 .cpp 定义,unique_ptr 的删除器能看到完整类型)。
	namespace Plugins { class PluginManager; }
	// Two-phase plugin hot reload result contract (defined in World/Plugins/PluginReload.h).
	namespace Plugins { struct PluginReloadResult; }

	// PROJ-3/T1:`Editor.exe` 纯启动器模式(无参数 / `--launcher`,且没有 `--project`)——
	// "不挂载任何项目"必须在 Application 构造**之前**生效:Application 的基类构造函数会
	// 依次 MountProjectContent() 与 Renderer::Init(),两者都按"进程 CWD + World::Paths"
	// 定位项目清单(见 Engine/src/World/Asset/ProjectManifest.cpp 的 Locate):
	//   1) World::Paths 的项目根覆盖成哨兵目录(不存在)⇒ 编译期默认(build/no-project)不命中;
	//   2) 构造期间把 CWD 临时切到 Editor.exe 所在目录(与双击 exe 的 CWD 一致)⇒
	//      `cwd/project.we.yaml` 与"当前项目根"两条兜底也不命中;
	//   3) 作用域结束(Application 构造完成)恢复原 CWD —— 之后按 CWD 解析的东西
	//      (WUI 操作日志导出、AI 抓图白名单)行为与普通编辑器一致。
	// 结果:引擎走"没有清单 ⇒ 什么都不挂"的既有路径(记一条 ERROR 日志,不崩),
	// Renderer 用引擎默认设置初始化。哨兵项目根在启动器进程里一直保留:启动器没有"当前项目"。
	class LauncherBootScope
	{
	public:
		LauncherBootScope();
		~LauncherBootScope();
		LauncherBootScope(const LauncherBootScope&) = delete;
		LauncherBootScope& operator=(const LauncherBootScope&) = delete;
	private:
		std::filesystem::path m_PreviousWorkingDirectory;   // 空 = 没有改过 CWD(不需要恢复)
	};

	class EditorLayer : public Layer
	{
	public:
		// PROJ-2/T1:projectExplicit = 宿主给了显式项目(`--project` 或非空 `WLD_PROJECT_DIR`)。
		// 显式 ⇒ 不显示项目启动器、也不触发"自动打开上次项目";隐式 ⇒ 按偏好决定
		// 自动重启到最近项目一次,否则显示启动器(见 OnAttach 的启动决策)。
		// PROJ-3/T1:launcherMode = 纯启动器模式(宿主在 Application 构造前已按
		// LauncherBootScope 的口径挡住项目挂载;这里负责跳过项目级初始化、只画启动器页)。
		explicit EditorLayer(bool projectExplicit = false, bool launcherMode = false);
		// PLUG-T3:析构在 .cpp 定义(unique_ptr<Plugins::PluginManager> 需要完整类型)。
		virtual ~EditorLayer();
		virtual void OnAttach() override;
		virtual void OnDetach() override;
		virtual void OnUpdate(Timestep ts) override;
		virtual void OnUiFrame() override;
		virtual void OnEvent(Event& event) override;

		void NewScene();
		void OpenScene();
		void OpenScene(const std::filesystem::path& path);
		bool SaveScene();
		// ---- P4-U13:prefab 文档编辑会话 ----
		// 打开编辑:把 .wprefab 当文档打开(记住进来之前的场景);保存 = 写回该 prefab;
		// 返回 = 重新打开原来的场景。逻辑路径相对内容根(与内容浏览器同一约定)。
		void OpenPrefab(const std::string& logicalPath);
		// P4-U13c:打开 prefab **资产窗口**(看/管理:树 + 组件摘要 + 引用资产 + 场景实例)。
		// 本函数只负责打开面板,窗口内容与读盘全在 PrefabPanel;编辑仍是 OpenPrefab(文档会话)。
		void OpenPrefabWindow(const std::string& logicalPath);
		bool SavePrefab();
		void ClosePrefab();
		bool IsEditingPrefab() const { return !m_PrefabEditLogical.empty(); }
		const std::string& PrefabEditLogical() const { return m_PrefabEditLogical; }
		// Instantiates prefab into current scene at origin; selects root and marks dirty on success.
		bool InstantiatePrefabAsset(const std::string& logicalPath, std::string* message = nullptr);
		// ---- P4-U13d:把选中实体的子树导出成 .wprefab 资产(创建/覆盖二合一)----
		// 逻辑路径相对内容根;缺 .wprefab 自动补;overwrite=false 且目标已存在 = false + 可读原因
		// (绝不静默覆盖)。成功:写盘 + `[prefab] created <逻辑路径> (N entities)` 日志 +
		// 内容浏览器选中该资产 + 打开它的 prefab 资产窗口(**不**进编辑会话)。
		// 层级面板的"Create Prefab from Selection…"与 AI 通道 asset.create_prefab 共用这一条。
		struct PrefabCreateResult
		{
			std::string LogicalPath;      // 规范化后的逻辑路径(已补 .wprefab)
			uint32_t EntityCount = 0;     // 写进资产的实体数(含 subtree 全部后代)
			bool Overwrote = false;       // 目标此前已存在(本次是覆盖)
		};
		bool CreatePrefabFromSelection(Entity root, const std::string& logicalPath, bool overwrite,
			std::string* message = nullptr, PrefabCreateResult* result = nullptr);
		// ---- P4-U13b:prefab 实例(属性面板实例条 + 层级右键菜单共用同一条实现)----
		// 实体属于哪个实例(根或子树成员)→ 来源路径 / 覆盖计数 / 实例根;不属于实例时返回 false。
		bool PrefabInstanceInfo(Entity entity, std::string* sourcePath, size_t* overrideCount, Entity* root);
		// 三个实例动作:Revert 读回资产、Apply 写回资产并清覆盖、Unpack 断开链接。
		// 成功后标脏;失败把可读原因写进 message(面板/菜单直接显示)。
		bool PrefabInstanceRevert(Entity root, std::string* message = nullptr);
		bool PrefabInstanceApply(Entity root, std::string* message = nullptr);
		bool PrefabInstanceUnpack(Entity root, std::string* message = nullptr);
		// ---- U25-M2:材质工作流(编辑器侧唯一写入口;与 AI 通道 scene.set Material / 属性面板
		// 同一条字段写入)----
		// 把材质逻辑路径写进指定实体的 MeshRendererComponent.MaterialPath。
		// 成功时 MarkDocumentDirty 并把写入前的路径写进 outPreviousPath(供"撤销本次赋值");
		// 失败(false)把可读原因写进 message:实体无效 / 没有 MeshRenderer / Play-Simulate 只读。
		bool AssignMaterialToEntity(Entity entity, const std::string& logicalPath,
			std::string* message = nullptr, std::string* outPreviousPath = nullptr);
		// 同上,但目标是**当前选中实体**(面板的 "Assign to Selection" 走这条)。
		bool AssignMaterialToSelection(const std::string& logicalPath, Entity* outEntity,
			std::string* outPreviousPath, std::string* message = nullptr);
		void StartCookingAction();
		void GenerateLuaStubsAction();
		void CloseAction();
		void DuplicateSelectedEntity();
		// Requests RHI backend switch; rebuilds GPU resources safely at start of next frame.
		void ApplyRendererChange(const std::string& name);
		// PROJ-1/T1:打开另一个项目 = 重启编辑器进程到该项目根(不做同进程热切换)。
		// 复用渲染后端重启那套 CreateProcessW + 环境块 + ShellExecuteW 兜底;子进程拿到
		// `--project <root>` 与 `WLD_PROJECT_DIR=<root>`(World::Paths 读它),并把工作目录
		// 设成项目根(清单按 CWD → 项目根解析)。有未保存改动时先走既有的未保存确认模态。
		void RelaunchWithProject(const std::filesystem::path& projectRoot);

		// ---- PROJ-2/T1:项目启动器 + 一键启动项目 ----
		// 启动器是否可见(启动决策在 OnAttach 定一次;关闭后不再出现)。
		bool ShowProjectLauncher() const { return m_ShowProjectLauncher; }
		// PROJ-3/T1:纯启动器模式(不挂载项目;窗口只画启动器页)。
		bool IsLauncherMode() const { return m_LauncherMode; }
		// 关闭启动器 = 退出进程(启动器模式没有"当前项目"可停留;固定日志 `[launcher] closed; exiting`)。
		// 启动器页的"退出"按钮与主窗口关闭事件(Alt+F4 / WM_CLOSE)共用这一条。
		void RequestLauncherExit();
		// 关闭启动器:停在当前已挂载的项目(写日志说明),不再显示。
		void DismissProjectLauncher();
		// 启动独立 Runtime 进程跑指定项目(不重启编辑器、不要求先切项目):
		// 定位 `<WLD_REPO_ROOT>/<WLD_OUTPUT_DIR>Runtime/<WLD_BUILD_TYPE>/Runtime.exe` + 同级
		// WorldRuntime.dll;缺失 ⇒ 通知里给一行可复制的构建命令;固定日志行
		// `[project] launch runtime: exe=<abs> project=<abs> mode=<launch|shell|missing>`。
		void LaunchProjectRuntime(const std::filesystem::path& projectRoot);

		// ---- WUI 面板访问(W2) ----
		Ref<Scene> GetActiveScene() const { return m_ActiveScene; }
		// T5c:场景资产的流式加载进度(状态栏据此显示 "assets: N pending")。
		// 0 = 全部就绪;编辑器不因此停渲染(视口用同步解析路径,先到的资产先出现)。
		std::size_t PendingAssetLoads() const;
		std::string DescribeAssetLoads() const;
		EditorDocument& GetDocument() { return m_Document; }
		// 当前文档的逻辑路径(相对内容根;无文档 / 不在内容根内 → 空)。供面板查询
		// (如 Levels 面板拒绝"删掉正在编辑的关卡"),与内部同名私有方法同一口径。
		std::string OpenDocumentLogicalPath() const { return CurrentDocumentLogicalPath(); }

		// ---- 关卡数据层编辑(数据层编辑 UI 的宿主面)----
		// 打开的是关卡文档 ⇒ 填出它声明的层并返回 true;否则 false(面板画提示)。
		bool GetEditableDataLayers(std::vector<Level::DataLayerDefinition>* out) const;
		// 写回:交给 EditorDocument(归一化 + 只重写入口 manifest),成功后同步视口开关用的那份。
		bool ApplyDataLayers(const std::vector<Level::DataLayerDefinition>& layers, std::string* message);
		Entity GetSelectedEntity() const { return m_SelectedEntity; }
		void SetSelectedEntity(Entity entity) { m_SelectedEntity = entity; }
		EditorCamera& GetEditorCamera() { return m_EditorCamera; }
		// D7-1a:视口 3D 相机(轨道/飞行)。与 2D EditorCamera 二选一用于视口渲染。
		EditorCamera3D& GetEditorCamera3D() { return m_EditorCamera3D; }
		World::ViewportProjection GetViewportProjection() const { return m_EditorCamera3D.GetProjection(); }
		void SetViewportProjection(World::ViewportProjection proj) { m_EditorCamera3D.SetProjection(proj); }
		World::ViewportViewpoint GetViewportViewpoint() const { return m_EditorCamera3D.GetViewpoint(); }
		void SetViewportViewpoint(World::ViewportViewpoint vp) { m_EditorCamera3D.SetViewpoint(vp); }
		bool IsViewportCamera3D() const { return m_EditorCamera3D.GetProjection() == World::ViewportProjection::Perspective; }
		void ToggleViewportCamera3D();
		void FocusOnSelectedEntity();
		float GetFlySpeedScale() const { return m_FlySpeedScale; }
		float GetFlySpeedTimer() const { return m_FlySpeedFeedbackTimer; }
		bool IsFlyNavigating() const { return m_Viewport3DDragging == Viewport3DDrag::Orbit; }
		bool IsReferenceGridEnabled() const { return m_ShowReferenceGrid; }
		void SetReferenceGridEnabled(bool enabled) { m_ShowReferenceGrid = enabled; }
		Ref<SceneRenderer>& GetSceneRenderer() { return m_SceneRenderer; }
		// 相机可视化:预览小窗(用场景相机渲一份 PiP)与视锥显示。
		uint64_t GetCameraPreviewTextureId() const { return m_PreviewTextureId; }
		bool IsCameraPreviewEnabled() const { return m_CameraPreviewEnabled; }
		void ToggleCameraPreview() { m_CameraPreviewEnabled = !m_CameraPreviewEnabled; }
		std::string CameraPreviewLabel() const;
		// W8:编辑器的存档服务(场景来源 = 当前活动场景),供存档面板使用。
		Gameplay::SaveService* GetSaveService() { return m_SaveService.get(); }
		bool IsPlaying() const { return m_SceneState == SceneState::Play; }
		bool IsSimulating() const { return m_SceneState == SceneState::Simulate; }
		bool IsPaused() const { return m_ScenePaused; }
		void TogglePlay();
		void ToggleSimulate();
		void TogglePause();
		void SetGizmoOperation(Wui::GizmoOperation operation) { m_CurrentGizmoOperation = operation; }
		bool Is2DMode() const { return m_EditorCamera3D.Is2DMode(); }
		void Set2DMode(bool enabled) { m_EditorCamera3D.Set2DMode(enabled); }
		bool IsEditingCollider() const { return m_IsEditingCollider; }
		void SetEditingCollider(bool editing) { m_IsEditingCollider = editing; }
		Wui::GizmoOperation GetGizmoOperation() const { return m_CurrentGizmoOperation; }
		EditorToolMode GetEditorToolMode() const { return m_EditorToolMode; }
		void SetEditorToolMode(EditorToolMode mode);
		bool IsPixelSnapEnabled() const { return m_PixelSnapEnabled; }
		void SetPixelSnapEnabled(bool enabled) { m_PixelSnapEnabled = enabled; }
		float GetPixelSnapPpu() const { return m_PixelSnapPpu; }
		void SetPixelSnapPpu(float ppu) { m_PixelSnapPpu = ppu > 0.0f ? ppu : 16.0f; }
		Entity PickEntityAt(glm::vec2 viewportLocal) { return GetEntityAtMousePosition(viewportLocal); }
		uint64_t GetIconId(int index) const;
		// 旧式纹理纪元:窗口/上下文重建后自增,面板据此重载自己的 GL 图标。
		uint32_t TextureEpoch() const { return m_TextureEpoch; }
		uint64_t GetSceneTextureId() const { return m_SceneTextureId; }
		// 视口状态(由 WUI 视口面板回填)
		void SetViewportState(bool focused, bool hovered, glm::vec2 size, glm::vec2 bounds[2]);
		glm::vec2 GetViewportSize() const { return m_ViewportSize; }
		void MarkDocumentDirty() { if (m_SceneState == SceneState::Edit && m_ActiveScene == m_Document.GetScene()) m_Document.MarkDirty(); }

		// ---- 模态状态(WUI 读取) ----
		bool& ShowUnsavedModal() { return m_ShowUnsavedModal; }
		bool& ShowErrorModal() { return m_ShowErrorModal; }
		std::string& ErrorText() { return m_ErrorText; }
		bool& ShowCookingProgress() { return m_ShowCookingProgress; }
		bool CookingFinished() const { return m_CookingFinished.load(std::memory_order_acquire); }
		bool CookingSucceeded() const { return m_CookingSucceeded; }
		const std::string& CookingError() const { return m_CookingError; }
		void ResolveUnsavedModal(bool save);
		void CancelUnsavedModal();
		bool HasRenderedScene() const { return m_HasRenderedScene; }
		void ExportOperationLog();
		// 屏幕快照钩子(诊断):WLD_SCREEN_CAPTURE_DIR 存在时,把用户看到的最终窗口
		// 连续写成 PPM(screen-<n>.ppm),供自动化比对"闪烁"这类最终画面问题。
		void CaptureScreenSequence();
		// GameUI(M7b):Play/Simulate 时把游戏 UI 画进视口面板的场景矩形并登记无障碍节点。
		// 必须紧跟 `m_Shell.OnRender(...)` 之后、`m_WuiContext.EndFrame()` 之前调用:
		// 命令进主通道 ⇒ 压在场景贴图之上、编辑器 overlay 通道(视图按钮/播放药丸/状态徽标)之下。
		// 非 Play/Simulate,或没有加载到 `.wui`,或视口面板本帧未渲染 = 零操作。
		void DrawPlayModeGameUi(Wui::WuiContext& ctx, const Wui::WuiInputState& input);
		Wui::WuiCommandRegistry& Commands() { return m_Commands; }
		CommandHistory& GetCommandHistory() { return m_CommandHistory; }
		const CommandHistory& GetCommandHistory() const { return m_CommandHistory; }
		SelectionFilter& GetSelectionFilter() { return m_SelectionFilter; }
		const SelectionFilter& GetSelectionFilter() const { return m_SelectionFilter; }

		// ---- P2 W5b:脚本热重载(编辑器侧接线)----
		// 唯一的重载入口:帧边界轮询、属性面板 Reload 按钮、AI 通道 script.reload 共用。
		// 2026-09-26 组件重写:`Runtime`(State/LastError/Generation/CreateEntered)是唯一运行态,
		// 旧的双轨加载标记已删除;"有活动实例"= `Runtime.State == Running`。
		//   - Running:ScriptEngine::ReloadScript(失败保留旧版本,诊断写进组件);
		//   - Faulted/Stopped/Pending:复位 Pending(清 Runtime.LastError,保留 Properties 与
		//     ScriptPath),交给 Scene 既有的 pending 机制在下一个安全点重新实例化 —— 也就是
		//     "把脚本写坏 → 改好 → Reload 救回来";
		//   - Creating/Destroying:拒绝(不打断生命周期)。


		// ---- P2 W8:Scripts 面板的宿主能力(EditorShell 作为 PanelHost 转发到这里)----
		// 重载指定实体的脚本:组件查找走 Entity 的组件指针入口(Play/Simulate 下也不触发
		// "活动场景禁止结构写"断言),重载本身仍复用上面的唯一入口。
		bool ScriptsReloadInstance(entt::entity handle, std::string* message = nullptr);
		// 用系统默认程序打开磁盘上的脚本(ResolveScriptDiskPath 解析;包内/非法路径 → false)。
		bool ScriptsOpenExternal(const std::string& logicalPath, std::string* message = nullptr);
		// ---- CPPT-7/PROJ-8:外部 Visual Studio 打开(内置编辑器不再编辑 C++ 源码)----
		// 定位 devenv.exe(`vswhere -latest -property productPath`,会话内缓存一次;找不到 = false +
		// 可读 message,不静默退回系统文件关联),再按文件归属选打开策略:
		//   2026-09-30 起**先试复用**:枚举 ROT 里正在运行的 VS 实例,若有实例打开着该文件所属的根
		//     (引擎根/项目根,最长前缀优先)⇒ 在那个实例里 OpenFile + 激活窗口(见 VisualStudioAutomation);
		//   文件在项目根内且 `<项目根>/CMakeLists.txt` 存在 ⇒ 打开该 CMakeLists.txt(VS 的 CMake 模式,
		//     IntelliSense/构建配置才准确);
		//   文件在 `<repo>/Engine/**`                        ⇒ 打开 `<repo>/<WLD_OUTPUT_DIR>World.slnx`;
		//   其它                                             ⇒ 直接打开该文件。
		// 复用路径:枚举/打开都限时(3s),失败或超时静默回落上面的启动路径。
		// 固定日志(探针断言点):
		// `[vsopen] file=<abs> devenv=<abs> mode=<dte|dte-match|cmake|solution|file|shell>`
		// (CreateProcessW 失败退 ShellExecuteW 时补一条 mode=shell);
		// 环境变量 `WLD_VS_DRYRUN=1` = 只打日志、不真启动 VS(探针钩子,不弹窗不抢焦点)。
		// 环境变量 `WLD_VSOPEN_PROBE=<abs path>` = 启动时走一次本函数(自动化断言用)。
		bool OpenInVisualStudio(const std::filesystem::path& absPath, std::string* message = nullptr);
		// 从 scripts/templates/WorldScript.lua 复制出 scripts/systems/script_<n>.luau(冲突递增、永不覆盖;落在这里才会被自动加载)。
		bool ScriptsCreateFromTemplate(std::string& outLogicalPath, std::string* message = nullptr);

		// ---- CPPT-3:Game 模块(`Game.dll`)热重载(编辑器入口;契约 = plan CPPT-2 §6.1 T5b)----
		//
		// 两段式(Windows 上 Editor 已映射 `Game.dll` 时链接器无法改写该文件,重编必须发生在
		// 模块卸载之后;见 plan §6.1 实现要点 5):
		//   File ▸ Reload C++ Module / AI `module.reload`:
		//     已加载 → 第一段:卸载(文件可重编)→ state = `reloading`;
		//     未加载 → 第二段:加载新构建(引擎内含 ABI 等值门 + 失败回滚)→ `loaded` / `rolled-back`。
		//   AI `module.unload`:显式卸载 → state = `unloaded`(再 `module.reload` 即加载)。
		// `reloading` 语义 = "重载进行中:模块已卸载,等待重建后再次触发加载" —— 该窗口与
		// `unloaded` 一样**未加载 Game 模块**,存根生成必须被拒绝(Layout-S6:缺 Game 组件块的
		// 存根会把入库存根改坏,World.ScriptWorkflow 门禁红)。
		enum class CppModuleState
		{
			Loaded,
			Unloaded,
			Reloading,
			RolledBack,
		};
		struct CppModuleStatus
		{
			CppModuleState State = CppModuleState::Unloaded;
			bool Ok = false;                 // 最近一次完成的动作是否成功
			bool RolledBack = false;         // 最近一次 Load 失败后回到了回滚副本
			uint32_t AbiVersion = 0;         // 新模块实际报告的 ABI(等值门证据)
			size_t InstancesDrained = 0;     // 收到 OnDestroy 的旧实例数
			size_t InstancesRestored = 0;    // 置回 Pending 的组件数
			std::string ModulePath;          // 最近一次重载目标 DLL
			std::string Message;             // 引擎给的可读消息(含阶段;英文 canonical)
			std::vector<std::string> Diagnostics;
			uint64_t Sequence = 0;           // 完成的动作数(反馈节点/探针判"发生过重载")
		};
		const CppModuleStatus& GetCppModuleStatus() const { return m_CppModuleStatus; }
		// 稳定字面量:`loaded` / `unloaded` / `reloading` / `rolled-back`(AI JSON 与 a11y 节点同源)。
		const char* CppModuleStateName() const;
		// AI `module.status` 的 result(扁平 JSON 文本)。
		std::string CppModuleStatusJson() const;
		// File 菜单与 AI `module.reload` 共用入口(两段式,见上方注释)。
		bool ReloadCppModule(std::string* message = nullptr);
		// AI `module.unload`:显式卸载(幂等;已卸载时仍返回 true 并把状态对齐成 unloaded)。
		bool UnloadCppModule(std::string* message = nullptr);
		// ---- HOTR-P3-T7(P3-a):File ▸ Build & Reload C++ Module / AI `module.build_reload` ----
		// 一次动作 = 卸载(释放 Game.dll 文件锁)→ 后台跑项目自带的 `<项目根>/build.cmd`
		// (ProjectBuildRunner;同一时刻只允许一个构建)→ 成功后自动走加载段。
		// 拒绝条件(不改状态、可读 message):没有项目根 / 项目里没有 `build.cmd` /
		// 已有构建在飞 / 模块不在安全点(卸载失败)。
		// 构建失败 = 保持 unloaded,输出尾部在 `[cppbuild]` 日志与 module.status 的
		// `buildOutput` 字段里可见;加载段的 ABI 等值门/回滚语义不变。
		bool BuildAndReloadCppModule(std::string* message = nullptr);
		// 引擎实况:当前是否真的加载着 Game 模块(存根生成门禁按它判定)。
		bool IsCppModuleLoaded() const;

		// ---- PLUG-T3:插件系统(引擎插件 `<repo>/plugins` + 项目插件 `<project>/plugins`)----
		// 挂载项目后实例化 PluginManager 并 Discover + 按本机禁用清单加载(`local/plugins.json`)。
		// 启动器形态 / 初始化失败 = nullptr(面板与 `plugin.*` 命令据此给"需要先打开项目")。
		Plugins::PluginManager* GetPluginManager() const { return m_PluginManager.get(); }
		// 本机禁用清单(引擎插件;写 `local/plugins.json`)当前是否包含该插件 id。
		bool IsPluginDisabled(const std::string& id) const;
		// 启动时那份清单 ≠ 现在的清单(改动的生效时机 = 重启编辑器)—— 面板"需重启"提示的判据。
		bool PluginRestartPending(const std::string& id) const;
		// 启用/禁用**引擎插件**(写 `local/plugins.json`,下次启动生效)。
		// 项目插件(随项目加载)与未知 id = false + 可读理由(面板据此禁用开关)。
		bool SetPluginEnabled(const std::string& id, bool enabled, std::string* message = nullptr);
		// 本次启动加载该插件时的失败原因(空 = 没有失败记录);与 PluginEntry::Diagnostic 并列。
		std::string PluginLoadError(const std::string& id) const;
		// ---- PLUG-T6:插件卸载 / 两段式热重载(AI plugin.unload / plugin.reload 的实现面)----
		// 卸载单个插件:T2c 语义不变(有活组件实例 = 干净拒绝 + 可读原因);成功后收掉它的面板。
		bool UnloadPlugin(const std::string& id, std::string* message = nullptr);
		// 两段式热重载(与 module.reload 同款):loaded → 第一段(快照 + 卸载,释放 DLL 锁);
		// unloaded(+pending) → 第二段(载入新 DLL + 写回快照;失败回滚 .rollback 副本)。
		// 返回 = 本次调用成功(第二段失败但已回滚 ⇒ false + result.RolledBack=true)。
		bool ReloadPlugin(const std::string& id, Plugins::PluginReloadResult* result = nullptr,
			std::string* message = nullptr);

		// ---- HOTR-P3-T8:插件"一键重载"(面板按钮 + AI `plugin.reload <id> build=1`)----
		// 一次动作 = 快照+卸载(仅已加载时;释放 DLL 文件锁)→ 后台构建该插件的 CMake 目标
		// (项目插件 = <项目根>/build/x64-<配置>,引擎插件 = <WLD_REPO_ROOT>/build/x64-<配置>;
		// 与 `module.build_reload` 共用 ProjectBuildRunner ⇒ 同一时刻一个构建)→ 构建成功后
		// 自动走 LoadForReload 第二段(失败回滚语义不变)。构建失败 = 插件保持 unloaded,
		// 输出尾部在 `[pluginbuild]` 日志与 plugin.info 的 buildOutput 里可读。
		// 拒绝(不改状态、可读 message):无项目 / 无该插件 / 已有构建在飞 / 卸载不在安全点。
		bool StartPluginBuildAndReload(const std::string& id, std::string* message = nullptr);

		// ---- P2 W5-L1:资产热重载(材质/贴图自动重载;文档场景提示 + 一键重开)----
		// 文档关卡(.wlevel)在磁盘上被外部改动 → 视口提示条;重开会走未保存确认(不静默丢弃修改)。
		// HOTR-P2-T5:文档**干净**且编辑态时改为自动重开(选择/相机恢复);dirty / Play / Simulate
		// 仍然只提示 —— 见 MaybeAutoReloadExternalScene。
		bool ExternalSceneChanged() const { return m_ExternalSceneChanged; }
		void ReopenExternalScene();

		// ---- P1b D5:模型资产(.wmodel)实例化 ----
		// 内容浏览器双击调用:把 .wmodel 的节点树实例化进当前文档场景(仅编辑态)。
		bool InstantiateModelFile(const std::string& logicalPath, std::string* message = nullptr);
		// P1b D5:导入 glTF(内容浏览器双击 .gltf / File 菜单 / AI 命令共用同一条路径)。
		// **只导入,不改场景**;outLogicalModel 回传写出的 .wmodel 逻辑路径(供打开预览)。
		// destinationLogicalDir:D10 —— 产物落在哪个**逻辑目录**(相对内容根,如 "models/props");
		// 空 = 内核默认(源所在目录;源在内容根外时退回 models/)。
		bool ImportModelFile(const std::string& sourcePath, std::string* message = nullptr,
			std::string* outLogicalModel = nullptr, const std::string& destinationLogicalDir = std::string());
		// File ▸ Import glTF...:原生文件对话框选文件后走 ImportModelFile。
		void ImportModelDialog();

		bool OnKeyPressed(KeyPressedEvent& e);
		bool OnWindowClose(WindowCloseEvent& e);

	private:
		enum class SceneState
		{
			Edit = 0, Play = 1, Simulate = 2
		};
	private:
		Entity GetEntityAtMousePosition(glm::vec2 viewportLocal);
		// M23:面板设计尺寸(WuiContext 视口单位)→ 面板**物理像素**(设计尺寸 × Wui::UiScale())。
		// `m_ViewportSize` / `m_ViewportBounds` 全程是设计单位(相机平移/拾取/gizmo 都按它),
		// 只有**交给 SceneRenderer 的请求尺寸**必须是物理像素:渲染目标按请求尺寸拉伸铺满面板,
		// 请求给设计尺寸会让目标小于显示面、画面被放大(偏软)。100% 内容缩放时 == 原值。
		glm::vec2 PhysicalViewportSize(glm::vec2 designSize) const;
		// 预览用相机:选中的相机实体(属于活动场景)优先,否则场景主相机;没有则无效实体。
		Entity GetPreviewCameraEntity() const;
		// 用预览相机渲染一份小尺寸画面(相机可视化 PiP)。
		void RenderCameraPreview();
		// 相机实体的世界矩阵(优先 WorldTransformComponent)。
		static glm::mat4 EntityWorldMatrix(Entity entity);

		// GameUI(M17):本帧视口场景渲染实际使用的那台相机 + 其世界矩阵。选法只有这一处,
		// `OnUpdate`(提交 SceneRenderer)与 `DrawPlayModeGameUi`(世界空间锚点)都读它,
		// 不再各写一套 —— 这是 Simulate / Play-暂停 下世界锚点会错位的根因修复。
		//   - Edit / Simulate / Play-暂停:编辑器视口相机(2D = `m_EditorCamera`;
		//     3D = `m_EditorCamera3D` 的投影 + `inverse(视图矩阵)`,与 OnUpdate 的 3D 档一致);
		//   - Play 运行中:Play 场景主相机实体(与 `GameHost::SubmitSceneRender` 同源)。
		// `CameraPtr == nullptr` = Play 运行中但没有有效主相机实体:调用方据此跳过本帧场景渲染
		// (OnUpdate 既有行为)或关闭世界空间(宁可不画,也不画错位)。
		struct ViewportSceneCamera
		{
			const Camera* CameraPtr = nullptr;
			glm::mat4 Transform { 1.0f };
		};
		ViewportSceneCamera ResolveViewportSceneCamera();

		void SetSceneState(SceneState state);
		void UpdateSceneContext(Ref<Scene> scene);
		// P2 W5b:每帧在帧边界轮询脚本文件监听(编辑态=文档场景,Play/Simulate=正在跑的场景),
		// 安全点不满足时把变化顺延到下一帧,不丢。
		void PollScriptHotReload(float deltaSeconds);
		// W5-L1:帧边界轮询资产外部改动(材质/贴图自动;文档场景置 externalSceneChanged)。
		void PollAssetHotReload(float deltaSeconds);
		// HOTR-P2-T6:当前**文档场景**里 prefab 实例引用的 `.wprefab` 外部改动 → 帧边界安全点
		// 逐实例跟随(150ms 消抖,仅编辑态;override 保留由 ApplyPrefabChanges 负责)。
		void PollPrefabHotReload(float deltaSeconds);
		// 未决 prefab 变化在安全点(CanApplyModuleReload)消费;不安全点顺延到下一帧,不丢。
		void ApplyPendingPrefabChanges();
		// 用当前文档路径重建场景监听基线(打开/保存/重开成功后调用;换路径时也清提示)。
		void RebaselineExternalSceneWatch();
		// HOTR-P2-T5:外部改动 + 文档干净 + 编辑态 → 走 RequestAction 自动重开(带选择/相机恢复);
		// dirty / Play / Simulate / 偏好关闭 → 保持现状(视口提示条 + 手动重开)。
		void MaybeAutoReloadExternalScene();
		// 自动重开前拍快照(选择实体的 UUID + 编辑器相机 + 视口 2D/3D 档),重开后恢复。
		void CaptureSceneReopenSnapshot();
		void RestoreSceneReopenSnapshot();
		// 自动重开开关:偏好 `scene_auto_reload`(默认开),`WLD_SCENE_AUTORELOAD=0` 覆盖(自动化用)。
		bool SceneAutoReloadEnabled() const;
		// 当前文档场景的逻辑路径(相对内容根;不在内容根内/无路径 → 空)。
		std::string CurrentDocumentLogicalPath() const;
		void DoNewScene();
		void DoOpenScene(const std::filesystem::path& path);
		void DoOpenPrefab(const std::string& logicalPath);
		bool TrySave();
		void RequestAction(std::function<void()> action);
		void ProcessPendingRendererChange();
		// 渲染后端切换:保存设置后自动重启编辑器进程(热切换会串资源)。
		void RestartForRendererChange();
		// RelaunchWithProject 的实际执行体(未保存确认之后才跑;会结束当前进程)。
		void DoRelaunchWithProject(const std::filesystem::path& projectRoot);
		void RegisterUiTextures();
		// 重载工具栏/AI 图标(旧式 GL 纹理):窗口或上下文重建后必须重新创建。
		void LoadIconTextures();
		void ShowError(const std::string& message);
		void StartCooking(const std::string& target);
		// CPPT-3:把一次模块热重载结果写进 `m_CppModuleStatus`(+ 同步 Layout-S6 的模块标记)。
		void PublishCppModuleResult(const Modules::GameModuleReloadResult& result,
			CppModuleState state, bool ok);
		// HOTR-P3-T7:帧边界消费 ProjectBuildRunner 的结果(成功 → 加载段;失败 → 保持
		// unloaded 并把输出尾部打进日志)。
		void PollCppModuleBuild();
		// HOTR-P3-T8:帧边界消费插件"一键重载"的构建结果(成功 → 第二段加载;失败 → 保持
		// unloaded 并把输出尾部写进 PluginManager 的构建进度 + 日志/通知)。
		void PollPluginBuild();
		// 开发验证:WLD_CAPTURE_FRAMES=N 后把场景渲染目标写 PPM(后端无关 RHI 读回)。
		void CaptureFrameIfRequested();
		// 开发验证:WLD_HIERARCHY_CLICK=<进入 Play 后的帧数> 触发层级面板首行的真实点击回调,
		// 再等 3 帧断言选择仍属于活动场景,输出 "[dev] hierarchy-click check: PASS|FAIL" 后退出。
		// 复现的是"Play 下点层级行 → 属性面板只有 No entity selected"这条路径。
		void RunHierarchyClickCheck();
		// 开发验证:WLD_PICK_AT="x,y;x,y;…"(视口局部坐标,左上角原点)在渲染稳定后逐点拾取,
		// 打印 [dev] pick 结果并退出。用于双后端拾取回归(D7-1c:GL 与 Vulkan 必须一致)。
		void RunPickCheck();
	private:
		Ref<SceneRenderer> m_SceneRenderer;
		// 相机预览:独立的小尺寸渲染目标,与主视口共用同一条提交路径(同一台相机=同一张图)。
		Ref<SceneRenderer> m_PreviewRenderer;
		uint64_t m_PreviewTextureId = 0;
		uint32_t m_PreviewTextureGeneration = 0;
		bool m_CameraPreviewEnabled = true;
		std::unique_ptr<Gameplay::SaveService> m_SaveService;
		SceneRendererOptions m_RendererOptions;
		// Layout-S6:Game 模块(模块加载成功 = Game 组件 schema 已注册)。自动存根生成要求它为真,
		// 否则渲染结果缺少 Game 组件块,写回入库文件即造成漂移门禁失败。
		bool m_GameModuleLoaded = false;
		// CPPT-3:Game 模块热重载状态(AI module.status / 状态栏节点 cppmodule.status 同一来源)。
		CppModuleStatus m_CppModuleStatus;
		// HOTR-P3-T7:项目 `build.cmd` 的后台执行器(构建在飞时 IsRunning()=true;
		// 结果由 OnUpdate 的 PollCppModuleBuild 消费)。m_CppBuildReloadPending 只在
		// "本次构建由 BuildAndReloadCppModule 发起"时为真,防止消费到无关结果。
		Editor::ProjectBuildRunner m_ProjectBuildRunner;
		bool m_CppBuildReloadPending = false;
		// HOTR-P3-T8:插件"一键重载"的在飞状态(构建器一次只跑一个构建,所以单个 id 足够);
		// 进度经 PluginManager::BeginPluginBuild/CompletePluginBuild 发布给面板与 plugin.info。
		bool m_PluginBuildPending = false;
		std::string m_PluginBuildPluginId;

		// ---- PLUG-T3:插件系统状态 ----
		// 管理器在项目形态的 OnAttach 里建立(Discover 两个根 + 按禁用清单加载);OnDetach 里
		// UnloadAll + 释放。m_DisabledPlugins 是 `local/plugins.json` 的内存副本(唯一写入口
		// 是 SetPluginEnabled);AtLoad 那份用于判定"改动是否需要重启才生效"。
		std::unique_ptr<Plugins::PluginManager> m_PluginManager;
		std::set<std::string> m_DisabledPlugins;
		std::set<std::string> m_DisabledPluginsAtLoad;
		std::filesystem::path m_PluginDisabledListPath;
		std::map<std::string, std::string> m_PluginLoadErrors;
		// 挂载项目后调用:发现两个根 → 读禁用清单 → 跳过被禁用的引擎插件逐个加载(失败只记日志,
		// 不阻断编辑器启动)。ShutdownPlugins:UnloadAll + 释放管理器。
		void InitPlugins();
		void ShutdownPlugins();
		void LoadDisabledPluginList();
		bool SaveDisabledPluginList(std::string* error) const;
		// PLUG-CLEAN-1:插件管理器面板「重新加载」按钮登记的请求 → 帧边界执行
		// (与 AI `plugin.reload` 同一个 ReloadPlugin 实现;面板绘制期间不卸载/装载 DLL)。
		void ProcessPluginReloadRequests();

		Ref<Scene> m_ActiveScene;
		Ref<Scene> m_RuntimeScene;
		// W1:Play 会话走 GameApp/GameHost(与 Runtime 同一条更新路径)。
		// P2 W4:Simulate 并入同一条会话路径 —— 事件/计时器/固定步长只在 GameApp::Tick 里推进,
		// 编辑器不再单独调用 OnUpdateSimulation(视图口仍按 m_SceneState 选择相机)。
		Gameplay::GameHost m_PlayHost;
		EditorDocument m_Document;

		EditorCamera m_EditorCamera;
		EditorCamera3D m_EditorCamera3D;
		// GameUI(M17):3D 档视口相机的临时 `Camera`(投影每帧从 `m_EditorCamera3D` 重建)。
		// `ResolveViewportSceneCamera` 返回的指针必须活到本帧提交渲染/喂世界相机。
		Camera m_ViewportCamera3D;
		bool m_Viewport3D = false;
		enum class Viewport3DDrag { None, Orbit, Pan };
		Viewport3DDrag m_Viewport3DDragging = Viewport3DDrag::None;
		float m_FlySpeedScale = 1.0f;
		float m_FlySpeedFeedbackTimer = 0.0f;
		glm::vec2 m_Viewport3DLastMouse { 0.0f, 0.0f };
		glm::vec2 m_FlyAnchorMousePos { 0.0f, 0.0f };
		double m_SavedCursorX = 0.0;
		double m_SavedCursorY = 0.0;
		bool m_CursorIsLocked = false;
		bool m_Viewport2DDragging = false;
		glm::vec2 m_Viewport2DLastMouse { 0.0f, 0.0f };
		bool m_ShowReferenceGrid = true;

		Entity m_SelectedEntity;

		glm::vec2 m_ViewportSize = { 0,0 };
		glm::vec2 m_ViewportBounds[2] = { {0,0}, {0,0} };

		bool m_ViewportFocused = false, m_ViewportHovered = false;
		// Play 启动那一帧是在按钮回调里改状态的：按钮随后会把 WUI 焦点写回自己。
		// 焦点转移必须延到下一帧的 OnUpdate（UI 绘制之前）才不会被覆盖。
		bool m_PendingViewportFocus = false;
		// Play 期间指针归编辑器所有：Esc 在"捕获(游戏操作) / 释放(点 UI)"之间切换。
		bool m_PlayPointerEscHeld = false;
		bool m_HasRenderedScene = false;
		// D5c-4a:最近一帧的秒数(渲染在面板绘制里发生,那里拿不到 Timestep)。
		float m_LastDeltaSeconds = 0.0f;

		// Gizmo operation type
		Wui::GizmoOperation m_CurrentGizmoOperation = Wui::GizmoOperation::None;
		EditorToolMode m_EditorToolMode = EditorToolMode::Select;
		// 进入 Play/Simulate 前的创作工具（植被/地貌）。运行期强制 Select，
		// 退出后恢复，避免“Play 里还停留在植被模式”导致笔刷/覆盖层继续工作。
		EditorToolMode m_ToolModeBeforePlay = EditorToolMode::Select;
		bool m_PixelSnapEnabled = false;
		float m_PixelSnapPpu = 16.0f;
		bool m_IsEditingCollider = false;


		Rhi::Handle<Rhi::Texture> m_IconPlay, m_IconStop;
		Rhi::Handle<Rhi::Texture> m_IconPause, m_IconContinue;


		SceneState m_SceneState = SceneState::Edit;
		bool m_ScenePaused = false;

		Rhi::Handle<Rhi::Texture> m_IconSimulate, m_IconSimulateStop;
		Rhi::Handle<Rhi::Texture> m_IconSimulatePause, m_IconSimulateContinue;

		bool m_ShowCookingProgress = false;    // Whether cooking progress modal is visible
		std::atomic<bool> m_CookingFinished = false; // Cooking completion flag
		std::thread m_CookingThread;
		// Published by m_CookingFinished; the UI reads these only after completion.
		bool m_CookingSucceeded = false;
		std::string m_CookingError;

		// Unsaved changes confirmation and error notices
		std::function<void()> m_PendingAction;
		bool m_ShowUnsavedModal = false;
		bool m_ShowErrorModal = false;
		std::string m_ErrorText;

		// Gizmo drag snapshot used for marking document dirty.
		bool m_GizmoDragging = false;
		TransformComponent m_GizmoDragBefore;

		CommandHistory m_CommandHistory;
		SelectionFilter m_SelectionFilter;
		Wui::WuiCommandRegistry m_Commands;
		EditorShell m_Shell;
		// GameUI(M7b):Play/Simulate 期间由它把 `.wui` 驱动的游戏 UI 画进视口面板的场景矩形,
		// 并把节点登记进编辑器同一份无障碍树(window 仍 "main",panel = 文档 Screen 名)。
		// 无障碍通道归编辑器(AI 控制)管理 —— 见 OnAttach 的 SharedChannel 设置。
		UiHost m_UiHost;
		// GameUI(M9):OnUpdate(Play/Simulate)里在 PlayHost::Tick 之前组最小输入态并路由。
		UiPlatformInputSampler m_UiInputSampler;
		// PROJ-2/T1:宿主是否给了显式项目(启动器/自动打开最近都要看它)。
		bool m_ProjectExplicit = false;
		// PROJ-3/T1:纯启动器模式(见 LauncherBootScope 与 OnAttach 的启动分支)。
		bool m_LauncherMode = false;
		// `[launcher] closed; exiting` 只写一次(退出按钮与窗口关闭事件可能同时到达)。
		bool m_LauncherExitLogged = false;
		// Launcher modal visibility (dismissed via DismissProjectLauncher).
		bool m_ShowProjectLauncher = false;
		// "自动打开上次项目一次":OnAttach 定,第一帧 OnUpdate 执行 RelaunchWithProject
		// (重启后的进程带 --project ⇒ 不会再触发,天然不循环)。
		bool m_PendingAutoOpenRecent = false;
		std::filesystem::path m_PendingAutoOpenProject;
		// AI 控制通道(默认关闭;EditorApp 解析 --ai-control=<port> 后开启)。
		std::unique_ptr<Editor::AiControlServer> m_AiServer;
		// Command dispatch: executes on main thread, returning text output or error.
		bool ExecuteAiCommand(const std::string& cmd, const std::map<std::string, std::string>& args,
			std::string& result, std::string& error);
		void EnsureAiCommandsRegistered();
		std::string DescribeAiScene() const;
		// 录制:把一次通道会话写成可回放的 JSON 行脚本(record.start/stop)。
		void StartAiRecording(const std::string& path);
		size_t StopAiRecording();
		void AiRecordCommand(const std::string& cmd, const std::map<std::string, std::string>& args);
		std::string m_AiRecordPath;
		size_t m_AiRecordCount = 0;
		// P2 W5b:脚本文件监听(轮询式,150ms debounce)与"不安全顺延"的未决变化集合。
		ScriptFileWatch m_ScriptWatch;
		// ScriptFileWatch 没有枚举接口,这里镜像"当前登记过的逻辑路径"以便换场景/改路径时 Unwatch。
		std::vector<std::string> m_WatchedScriptPaths;
		std::vector<std::string> m_PendingScriptReloads;
		// 监听目标场景:换场景(进入/退出 Play、开关文档)时必须重建基线,不能跨场景复用。
		Scene* m_ScriptWatchScene = nullptr;
		// W5-L1:文档关卡(.wlevel)外部改动监听(150ms)与提示状态。
		AssetFileWatch m_SceneWatch;
		// 当前监听的文档场景逻辑路径(空 = 未监听);镜像它以便换文档时重设基线。
		std::string m_WatchedSceneLogicalPath;
		// HOTR-P2-T6:场景内 prefab 实例引用的 `.wprefab` 监听(150ms)与未决变化。
		// 监听集合每帧与 PrefabInstances() 的来源路径同步(新引用 Watch、消失的 Unwatch);
		// 变化先进入未决集合,只在 CanApplyModuleReload() 的安全点消费(ApplyPrefabChanges
		// 会改实体组件,与脚本热重载同一安全点口径)。
		AssetFileWatch m_PrefabWatch;
		std::vector<std::string> m_PendingPrefabReloads;
		// P4-U13:prefab 编辑会话 —— 正在编辑的 prefab 逻辑路径(空 = 普通场景文档)
		// 与"进来之前那个场景"的绝对路径(返回时重新打开它)。
		std::string m_PrefabEditLogical;
		std::filesystem::path m_SceneBeforePrefab;
		bool m_HadSceneBeforePrefab = false;
		bool m_ExternalSceneChanged = false;
		// HOTR-P2-T5:自动重开的"重开前状态"快照(只在自动重开这一条路径上有效;
		// 普通打开/新建/启动场景不受影响 —— Pending=false 时 Restore 是 no-op)。
		struct SceneReopenSnapshot
		{
			bool Pending = false;
			bool HasSelection = false;
			UUID SelectionUUID {};
			bool Viewport3D = false;
			glm::vec3 CameraTarget { 0.0f };
			float CameraDistance = 0.0f;
			float CameraYaw = 0.0f;
			float CameraPitch = 0.0f;
			float Camera2DDistance = 0.0f;
		};
		SceneReopenSnapshot m_PendingSceneReopen;
		// HOTR-P3-T10:编辑器侧 4 个自包含热重载服务(材质 `.slang` T1 / 引擎内建 shader T3 /
		// `.wtex` 自动重烘 T5 / glTF 自动重导入 T9)收敛为一个宿主 —— 单一
		// Poll/Pump/Shutdown/EnqueueShader 入口;各服务的日志前缀、开关语义与执行顺序
		// 与收敛前逐条一致(实现见 Editor/src/HotReload/EditorHotReloadHost.*)。
		Editor::EditorHotReloadHost m_HotReloadHost;
		Wui::WuiContext m_WuiContext;
		bool m_RendererChangePending = false;
		std::string m_RendererChangeName;
		uint64_t m_SceneTextureId = 0;
		uint64_t m_IconIds[8] = {};
		uint32_t m_TextureEpoch = 0;
		uint32_t m_UiTextureGeneration = 0;
		// 视口目标延迟重建:拖拽分隔条时尺寸每帧变化,逐帧销毁/重建渲染目标
		// 会在 GPU 仍采样旧纹理时释放资源(Vulkan 下会卡死)。尺寸稳定后再重建。
		glm::vec2 m_PendingViewportSize { 0, 0 };
		float m_ViewportResizeDelay = 0.0f;
		// WLD_HIERARCHY_CLICK 自动化状态:-2 = 未启用。
		int m_DevClickFramesAfterPlay = -1;
		int m_DevClickPlayFrames = 0;
		int m_DevClickVerifyCountdown = -1;
		// WLD_PICK_AT 自动化状态:-2 = 未启用。
		int m_DevPickFrames = -1;
		int m_DevPickFrameCount = 0;
		bool m_DevPickSelfTest = false;
		std::vector<glm::vec2> m_DevPickPoints;
	};

}
