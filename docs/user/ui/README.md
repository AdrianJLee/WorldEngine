# 游戏 UI 文档参考

新建项目建议先看[游戏 UI 制作与发布](../game-ui.md)，了解双向编辑、主题、模拟运行和外部图片交付。下文保留 v1 兼容示例。

HUD、菜单、背包和对话框都能用文档描述，在设计器里编辑。游戏 UI 与编辑器共用 WUI 的渲染和无障碍接口。
页面能保存选中项等局部状态，使用可视化步骤或独立 UI Luau 处理交互。玩法数据通过 `Bind` 显示在界面上，消费道具等请求交给游戏逻辑验证和执行。

## 30 秒上手

1. 在项目内容根建 `assets/ui/hud.wui`(最小示例见下)。
2. 在关卡或系统脚本中调用 `ui.open("ui/hud.wui")`。临时验证可设置 `WLD_UI_DOC=ui/hud.wui`。给出目录或由宿主明确启用默认页时，从该目录按名称选取兼容布局。
3. 在 UI 设计器打开 `.wui` 或 `.ui.luau`，选中节点修改属性，再保存。运行时的 `ui.set` 覆盖只属于本次打开的页面。
4. AI/自动化:`ui.tree` 读节点树(每行有 `path`/`kind`/`role`/`actions`),`ui.invoke` 点它,
   `ui.type` 输入;`ctrl`/`shift` 可选(`ui.invoke` 的 `ctrl=1` = 按住 Ctrl 点,用于**多选**)。
   注入走的是和真人鼠标/键盘**同一条**输入路径,游戏 UI 真的会收到。

```yaml
FormatVersion: 1
Screen: Hud
Design: { Resolution: [1920, 1080], ScaleMode: MatchWidthOrHeight, Match: 0.5 }
SafeArea: { Left: 0, Top: 0, Right: 0, Bottom: 0 }
Nodes:
  - Id: root
    Type: Panel
    Anchor: { Min: [0, 0], Max: [1, 1], Pivot: [0, 0], Size: [0, 0] }
    Children:
      - Id: hpBar
        Type: Progress
        Props: { value: 0.62, bg: "#20242B", fill: "#E5484D" }
        Anchor: { Min: [0, 0], Max: [1, 0], Pivot: [0, 0], Offset: [32, 32], Size: [-64, 18] }
        Bind: { value: "ecs:Hero/Health/Ratio" }
      - Id: pauseBtn
        Type: Button
        Props: { label: "@hud.pause|暂停" }
        Anchor: { Min: [1, 0], Max: [1, 0], Pivot: [1, 0], Offset: [-32, 32], Size: [120, 44] }
        On: { Click: ui.close }
```

## 文档要点(逐条都有契约)

| 键 | 说明 |
| --- | --- |
| `FormatVersion` | 支持 `1`、`2`。v2 保存 `DocumentKey` 和各控件的 `NodeKey`。未知版本拒绝写回。 |
| `Screen` | 屏幕名。无障碍节点的 `panel` 归属、日志里的界面名都用它 |
| `Design` | 设计分辨率 + 缩放策略(`ConstantPixelSize` / `MatchWidthOrHeight` / `Expand` / `Shrink`)+ DPI 口径 |
| `SafeArea` | 刘海/圆角/电视过扫描;根节点相对**内容矩形**(已扣安全区)布局;子节点可 `RelativeToSafeArea: true` |
| `Nodes[].Id` | 脚本与路径使用的别名。v2 通过稳定键匹配身份，修改别名仍需同步修改按名字访问它的脚本。 |
| `Anchor` | 矩形锚定口径:`Min==Max` = 点锚定(`Size` 即尺寸,`Offset` 是枢轴相对锚点);`Min!=Max` = 拉伸(`Size` 是尺寸增量)。四边贴边靠拉伸 + `Size: [0,0]` |
| `Layout.Kind` | 容器行为只看它:`Absolute` / `Column` / `Row` / `Grid` / `Flex`(与 `Children` 顺序配合) |
| `Props` | 控件属性(每种控件有登记表;`text`/`label`/`bg`/`fontSize`/`padding`/…)。**属性名拼错会报未知属性** |
| `Bind` | 数据源 → 属性,单向只读:`const:` / `ecs:<实体|组件>/<组件>/<字段>` / `script:<路径>.<字段>` / `service:<名字>` |
| `On` | 事件对应动作名。使用 `ui.onAction` 注册脚本处理程序。未被接管的自定义动作沿用旧命令事件路径。 |
| `World` | 世界锚点:`{ Target: "Mesh:Cube", Offset: [...] }` 让节点跟住场景里的实体;目标解析不到 ⇒ 整棵子树隐藏(不画在角落) |

### 本地化

- `Props` 里的文本属性写 `@key`(`@hud.pause`),语言包放 `assets/localization/<语言>/*.json`。
- 写 `@key|兜底文案`:语言包里**没有**这个键时显示兜底文案(星号、`==` 之类的标记都按字面处理);
  两侧都空 = 原样显示(设计器里也能看到兜底文案,所见即所得)。
- 语言用 `WLD_LANG` 或项目设置指定;缺键会在日志里记一条 warning(不再静默)。

### 页面栈 / 模态(商业级导航)

编辑器与运行时共享同一个导航器(四层:`Page` < `Modal` < `Overlay` < `Debug`):

- 层序绘制:先画栈底,后画栈顶;模态浮在页面上;**栈非空时不画"单屏"文档**。
  ⇒ 常驻 HUD 的写法是把它作为**栈底 Page** 压栈,背包/设置压在其上,模态浮在最上。
- `ui.close` = **有模态先关模态,否则出栈**;`ui.back` = 返回。
- C++ 宿主可直接用 `UiHost::Navigator()` 做 `Push/Pop/Replace`;**脚本侧的项目 API 还没导出**
  （见下文的预览与脚本边界）。
- 开发/验证开关(不改项目就有栈可跑):`WLD_UI_PAGE=a.wui;b.wui`、`WLD_UI_MODAL=m.wui`。

### 热重载

开发工程会检查磁盘上的布局文件。重载同一文档时，v2 用节点键和类型匹配滚动、焦点和脚本覆盖，v1 依赖显式别名。未完成的按压会取消，解析失败则保留上一份可用布局。发布包从归档读取布局，更新时重新发布。

## 设计器提示

- 选中节点后,右侧分两块:**Type: <类型> (N)** 是该类型**独有**属性,下面 `Common` 是公共段
  (Anchor / Layout / World / Bind / On)。类型登记了多个状态(Button 有 `default/hover/pressed/...`)时
  会出现**状态选择器**:`bg.hover` 这类"按状态分槽"的属性只在选中对应状态时列出。
- 按住 **Ctrl** 点击大纲或画布中的多个控件。右侧只显示可共同编辑的属性，值不同时标为“多个值”。修改后撤销一次，每个控件都会恢复自己的原值。
- 取色器:点颜色行 ⇒ 弹层里有色板/色相/Alpha/hex/RGBA 滑杆/预设色块(全部进无障碍树,可 `n` 驱动)。
- 快捷键:滚轮缩放、中键/空格拖动平移、`F` 复位、方向键微调(Shift ×10)、`Alt` 关吸附、
  `Delete` 删、`Ctrl+D` 复制、`Ctrl+S` 保存、`Ctrl+Z/Y` 撤销重做。

## 预览与脚本边界

- 在选中控件的属性里切换外观状态，检查悬停、按压、焦点和禁用样式。
- 选择 **模拟运行** 验证草稿中的交互和界面脚本。模拟只记录玩法请求。需要验证实际游戏结果时启动 Play。可以将 Play 的展示值捕获到模拟中，操作方法见[模拟当前草稿](../game-ui.md#模拟当前草稿)。
- `ui.open` 打开主文档，宿主可用 `UiHost::Navigator()` 管理页面栈。用 `ui.getPage` 和 `ui.setPage` 按实例访问重复页面。
- 新增控件类型时，同时注册控件及其绘制方法，并运行 `check-ui-components.ps1`。

## 排查顺序(用户报"UI 不对"时)

1. **有没有加载**:日志 `[ui] game UI opened from '<路径>' (screen '…', N nodes)`;没有 ⇒ 路径/内容根不对,
   或文档被拒(下一行就是可读原因)。
2. **改属性没变化**:① 运行时是否重载(日志 `[ui] document reloaded:`);② 设计器画布有没有反馈;
   ③ 输入后**不按回车**直接点 Save 是否落盘。
3. **点不到**:`ui.tree` 里有没有该节点(`path`/`interactive`);`visible=false` 的节点按契约不可点。
4. **Type 拼错**:整份文档被拒 + 可读原因(含未登记 Type 的节点路径)。
