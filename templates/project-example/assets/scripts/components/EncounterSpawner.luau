--!strict
---@component EncounterSpawner Category("Gameplay/Encounters") Doc("遭遇战控制组件：关联巡逻锚点与医疗站实体")
---@field PatrolAnchor Entity 守护者巡逻中心锚点实体
---@field HealStation Entity 守护者受伤撤退的目标医疗站实体
---@field WaveCount integer 2 @range(1, 5) 遭遇战波次数量
---@field PatrolSpeed number 3.5 @range(0.5, 12.0) @step(0.1) @unit(m/s) 守护者巡逻移动速度
---@field EncounterActive boolean false 遭遇战是否已激活
---@field BannerText string "Dual Switches Cleared - Guardians Awake" 遭遇战激活横幅提示文本

-- Declarative script data component (32B <= 64B cache-line POD).
local EncounterSpawner = {}
return EncounterSpawner
