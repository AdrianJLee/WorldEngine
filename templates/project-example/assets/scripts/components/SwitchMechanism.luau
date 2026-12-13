--!strict
---@component SwitchMechanism Category("Gameplay/Mechanisms") Doc("机关踏板组件：通过持久化 Entity 引用驱动目标闸门与协程演出")
---@field TargetDoor Entity 关联的目标闸门实体（持久化 UUID 引用）
---@field SwitchIndex integer 1 @range(1, 4) 踏板序号
---@field OpenHeight number 4.2 @range(0.5, 12.0) @step(0.1) @unit(m) 闸门开启抬升高度
---@field TriggerDelay number 0.25 @range(0.0, 5.0) @step(0.05) @unit(s) 双踏板触发后的延迟启动时间
---@field LiftDuration number 0.60 @range(0.1, 5.0) @step(0.05) @unit(s) 闸门平滑抬升耗时
---@field IsActivated boolean false 当前踏板是否已激活
---@field ActiveColor vec3 vec3(0.15, 0.92, 0.55) @color 踏板激活后的发光提示色

-- Declarative script data component (40B <= 64B cache-line POD).
local SwitchMechanism = {}
return SwitchMechanism
