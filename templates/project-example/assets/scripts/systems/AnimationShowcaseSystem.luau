-- =============================================================================
-- WorldEngine — Animation Showcase System (Milestone 4)
-- =============================================================================
--
-- =============================================================================

local CHARACTER_TAG = "Mannequin Character"
local CAMERA_TAG = "Showcase Camera"
local SHOWCASE_TAG = "Showcase Terrain"
local RIGHT_HAND_TARGET_TAG = "Right Hand IK Target"
local RIGHT_HAND_IK_TAG = "Right Hand IK"

local SceneScope = nil
local okScope, scopeLib = pcall(function() return ecs:RequireLib("scene_scope") end)
if okScope and type(scopeLib) == "table" then
    SceneScope = scopeLib
end

local STAGE_TAG = "Animation Showcase Stage"
local function isStagePresent()
    if SceneScope and type(SceneScope.owns) == "function" then
        return SceneScope.owns(STAGE_TAG)
    end
    local found = false
    local q = ecs:Query({ "TagComponent" })
    if q and type(q.Each) == "function" then
        q:Each(function(_e, tag)
            if tag.Tag == STAGE_TAG then
                found = true
            end
        end)
    end
    return found
end

local inScope = isStagePresent()
if not inScope then
    return
end

local WALK_SPEED = 1.6          -- m/s
local RUN_SPEED = 4.5           -- m/s
local ACCELERATION = 12.0       -- 1/s, exponential approach
local JUMP_SPEED = 5.2          -- m/s
local GRAVITY = -18.0           -- m/s^2
local GROUND_SNAP_RATE = 18.0   -- 1/s
local CAMERA_DEFAULT_DISTANCE = 4.5
local CAMERA_MIN_DISTANCE = 2.6
local CAMERA_MAX_DISTANCE = 7.0
local CAMERA_INITIAL_PITCH_DEG = 12.0
local CAMERA_MIN_PITCH_DEG = -60.0
local CAMERA_MAX_PITCH_DEG = 70.0
local CAMERA_TARGET_HEIGHT = 1.55
local CAMERA_FOLLOW_RATE = 6.0    -- 1/s (dispatch: k ~= 6)
local CAMERA_DISTANCE_RATE = 10.0
local CAMERA_MOUSE_SENSITIVITY = 0.12
local CAMERA_KEY_YAW_RATE = 100.0
local CAMERA_KEY_PITCH_RATE = 70.0
local CAMERA_BUTTON_YAW_STEP = 15.0
local CAMERA_SCROLL_STEP = 0.45
local CAMERA_MIN_CLEARANCE = 0.8
local CHARACTER_TURN_RATE = 12.0
local MAX_STEP_UP = 0.45        -- m, higher than StepOffset blocks the move
local WORLD_MIN_X = -22.0       -- keep the character on the 48 m showcase slab/terrain
local WORLD_MAX_X = 38.0
local WORLD_MIN_Z = -22.0
local WORLD_MAX_Z = 38.0

local HAND_MOTION_RATE = 1.2          -- rad/s
local HAND_BASE_RIGHT = 0.55
local HAND_BASE_FORWARD = 0.45
local HAND_BASE_HEIGHT = 1.25
local HAND_SWAY_LATERAL = 0.07
local HAND_SWAY_FORWARD = 0.16
local HAND_SWAY_HEIGHT = 0.10

local TERRAIN_ORIGIN_X = -24.0
local TERRAIN_ORIGIN_Z = -24.0

local KEY_A = 65
local KEY_D = 68
local KEY_W = 87
local KEY_S = 83
local KEY_SPACE = 32
local KEY_LEFT_SHIFT = 340
local KEY_F = 70
local KEY_G = 71
local KEY_R = 82
local KEY_TAB = 258
local KEY_C = 67
local KEY_M = 77
local KEY_ESCAPE = 256
local KEY_RIGHT = 262
local KEY_LEFT = 263
local KEY_DOWN = 264
local KEY_UP = 265

local ORIENTATION_FOLLOW_CAMERA = 1
local ORIENTATION_MOVE_DIRECTION = 2
local ORIENTATION_FIXED = 3
local ORIENTATION_LABELS = {
    "Follow Camera",
    "Face Movement",
    "Fixed Facing",
}

local character = nil
local characterId = nil
local cameraEntity = nil
local charTransform = nil
local charAnim = nil
local charController = nil
local rightHandTargetEntity = nil
local rightHandIkEntity = nil

local bound = false
local foreignScene = false
local resolveTimer = 1.0
local warnedAnim = false
local warnedController = false
local animationServiceWarned = false
local startupPrinted = false
local warnedHandIk = false

local speed = 0.0
local dirX = 0.0
local dirZ = 1.0
local charYaw = 0.0
local charRotationApplied = nil
local verticalVelocity = 0.0
local grounded = true
local aim = false
local effectiveAim = false
local rootMotion = false
local footIkEnabled = false
local handIkEnabled = true
local handPhase = 0.0
local followCamera = true
local camYaw = 0.0
local camPitch = math.rad(CAMERA_INITIAL_PITCH_DEG)
local cameraDistance = CAMERA_DEFAULT_DISTANCE
local cameraDistanceTarget = CAMERA_DEFAULT_DISTANCE
local camX = 0.0
local camY = 0.0
local camZ = 0.0
local cameraSnapPending = true
local orientationMode = ORIENTATION_FOLLOW_CAMERA
local previousJumpHeld = false
local previousAimHeld = false
local previousRootMotionHeld = false
local previousHandIkHeld = false
local previousCameraHeld = false
local previousOrientationHeld = false
local lastEvent = "Ready"
local lastEventTimer = 0.0
local warnedQuat = false
local warnedMouseDelta = false

local demoMove = 0
local demoRun = false
local demoJump = false
local demoAimToggle = false
local demoRootToggle = false
local demoHandIkToggle = false
local demoCameraToggle = false
local demoOrientationToggle = false
local demoCameraLeft = false
local demoCameraRight = false
local demoCameraReset = false
local demoTeleport = nil       -- "slope" | "origin"

local cursorLocked = false
local cursorHidden = false
local engineOwnsPointer = false
local previousCursorToggleHeld = false
local suppressLookFrame = false

local function setCursorLocked(locked)
    if cursorLocked == locked then
        return
    end
    cursorLocked = locked
    if type(Input.SetCursorLocked) == "function" then
        pcall(Input.SetCursorLocked, locked)
    end
end

local function setCursorHidden(hidden)
    if cursorHidden == hidden then
        return
    end
    cursorHidden = hidden
    if type(Input.SetCursorVisible) == "function" then
        pcall(Input.SetCursorVisible, not hidden)
    end
end

local function captureCursor()
    setCursorHidden(true)
    setCursorLocked(true)
    suppressLookFrame = true
end

local function releaseCursor()
    setCursorLocked(false)
    setCursorHidden(false)
    suppressLookFrame = true
end

local function engineCursorLocked()
    if type(Input.CursorLocked) ~= "function" then
        return nil
    end
    local ok, value = pcall(Input.CursorLocked)
    if ok and type(value) == "boolean" then
        return value
    end
    return nil
end

local function approach(current, target, rate, dt)
    return current + (target - current) * (1.0 - math.exp(-rate * dt))
end

local function keyDown(name, code)
    local ok, value = pcall(Input.IsKeyPressed, name)
    if ok and value == true then
        return true
    end
    ok, value = pcall(Input.IsKeyPressed, code)
    return ok and value == true
end

local function actionDown(name)
    if type(Input.Down) ~= "function" then
        return false
    end
    local ok, value = pcall(Input.Down, name)
    return ok and value == true
end

local function actionPressed(name)
    if type(Input.Pressed) ~= "function" then
        return false
    end
    local ok, value = pcall(Input.Pressed, name)
    return ok and value == true
end

local function axisValue(name)
    if type(Input.Axis) ~= "function" then
        return 0.0
    end
    local ok, value = pcall(Input.Axis, name)
    if ok and type(value) == "number" then
        return value
    end
    return 0.0
end

local function mouseDelta()
    if type(Input.MouseDelta) ~= "function" then
        if not warnedMouseDelta then
            warnedMouseDelta = true
            print("[ANIM-SHOWCASE] Input.MouseDelta unavailable: mouse look is disabled until the engine binding lands.")
        end
        return 0.0, 0.0
    end
    local ok, value = pcall(Input.MouseDelta)
    if ok and value ~= nil then
        local dx = value.x
        local dy = value.y
        if type(dx) == "number" and type(dy) == "number" then
            return math.max(-200.0, math.min(200.0, dx)), math.max(-200.0, math.min(200.0, dy))
        end
    end
    return 0.0, 0.0
end

local function scrollValue()
    if type(Input.Scroll) ~= "function" then
        return 0.0
    end
    local ok, value = pcall(Input.Scroll)
    if ok and type(value) == "number" then
        return value
    end
    return 0.0
end

local function setRotation(transform, xDeg, yDeg, zDeg)
    if type(quat) == "nil" or type(quat.fromEuler) ~= "function" then
        if not warnedQuat then
            warnedQuat = true
            print("[ANIM-SHOWCASE] quat.fromEuler unavailable: character/camera rotation writes are skipped until the engine binding lands.")
        end
        return false
    end
    local ok, errorText = pcall(function()
        transform.Rotation = quat.fromEuler(xDeg, yDeg, zDeg)
    end)
    if not ok and not warnedQuat then
        warnedQuat = true
        print("[ANIM-SHOWCASE] Transform.Rotation write failed: " .. tostring(errorText))
    end
    return ok
end

local function wrapDegrees(degrees)
    local wrapped = math.fmod(degrees + 180.0, 360.0)
    if wrapped < 0.0 then
        wrapped = wrapped + 360.0
    end
    return wrapped - 180.0
end

local function shortestAngle(delta)
    return math.atan2(math.sin(delta), math.cos(delta))
end

local function clampCameraPitch(pitch)
    return math.max(math.rad(CAMERA_MIN_PITCH_DEG), math.min(math.rad(CAMERA_MAX_PITCH_DEG), pitch))
end

local function firstNonZero(...)
    local values = { ... }
    for i = 1, #values do
        if math.abs(values[i]) > 0.01 then
            return values[i]
        end
    end
    return 0.0
end

local function smoothstep(a, b, x)
    local t = math.max(0.0, math.min(1.0, (x - a) / (b - a)))
    return t * t * (3.0 - 2.0 * t)
end

local function profileGround(worldX, worldZ)
    local x = worldX - TERRAIN_ORIGIN_X
    local z = worldZ - TERRAIN_ORIGIN_Z
    local ramp = smoothstep(30.0, 44.0, x) * 2.35
    local plateauRoll = smoothstep(44.0, 64.0, x) * (0.10 * math.sin(z * 0.20))
    local dx = x - 12.0
    local dz = z - 40.0
    local basin = -0.42 * math.exp(-(dx * dx + dz * dz) / 60.0)
    local ripple = 0.055 * math.sin(x * 0.23) * math.cos(z * 0.19)
    return ramp + plateauRoll + basin + ripple
end

local function groundHeightAt(x, z)
    if Physics and type(Physics.Raycast) == "function" then
        local ok, hit = pcall(Physics.Raycast, x, 64.0, z, 0.0, -1.0, 0.0, 96.0, 4294967295)
        if ok and hit and hit.Hit == true then
            local point = hit.Point
            local py = point and point.y
            if type(py) == "number" and (characterId == nil or hit.Entity ~= characterId) then
                return py
            end
        end
    end
    return profileGround(x, z)
end

local function pushAimWeight(weight)
    if animationServiceWarned then
        return
    end
    if Animation == nil or type(Animation.SetParameter) ~= "function" then
        animationServiceWarned = true
        print("[ANIM-SHOWCASE] Animation.SetParameter unavailable: the AnimGraphSystem maps EnableUpperBodyLayer to AimWeight, so F still works.")
        return
    end
    local ok, errorText = pcall(Animation.SetParameter, character, "AimWeight", weight)
    if not ok then
        animationServiceWarned = true
        print("[ANIM-SHOWCASE] Animation.SetParameter failed: " .. tostring(errorText))
    end
end

local function stateLabel()
    if not grounded then
        if verticalVelocity > 0.05 then
            return "Jump"
        elseif verticalVelocity < -6.0 then
            return "Fast Fall"
        end
        return "Falling"
    end
    if speed <= 0.12 then
        return "Idle"
    end
    local cosYaw = math.cos(charYaw)
    local sinYaw = math.sin(charYaw)
    local localX = dirX * cosYaw - dirZ * sinYaw
    local localZ = dirX * sinYaw + dirZ * cosYaw
    local localRight = -localX
    if math.abs(localRight) > math.abs(localZ) then
        return localRight > 0.0 and "Strafe Right" or "Strafe Left"
    end
    if localZ < -0.3 then
        return "Backward"
    end
    if speed > (WALK_SPEED + 0.25) then
        return "Sprint"
    end
    return "Walk"
end

local function localDirectionAngleDeg()
    if speed <= 0.05 then
        return 0.0
    end
    local cosYaw = math.cos(charYaw)
    local sinYaw = math.sin(charYaw)
    local localX = dirX * cosYaw - dirZ * sinYaw
    local localZ = dirX * sinYaw + dirZ * cosYaw
    local localRight = -localX
    local rad = math.atan2(localRight, localZ)
    return wrapDegrees(math.deg(rad))
end

local function orientationLabel()
    return ORIENTATION_LABELS[orientationMode]
end

local function cameraModeLabel()
    return followCamera and "Follow" or "Free (locked)"
end

local function bind()
    local foundCharacter = nil
    local foundCamera = nil
    local foundShowcase = false
    local foundAnim = nil
    local foundController = nil
    local foundHandTarget = nil
    local foundHandIk = nil

    local characterQuery = ecs:Query({ "TagComponent", "TransformComponent", "AnimGraphComponent", "CharacterControllerComponent" })
    characterQuery:Each(function(entity, tag, transform, anim, controller)
        if tag.Tag == CHARACTER_TAG then
            foundCharacter = entity
            charTransform = transform
            foundAnim = anim
            foundController = controller
        elseif tag.Tag == CAMERA_TAG then
            foundCamera = entity
                local cameraLocation = transform.Location
                if cameraLocation ~= nil then
                    camX = cameraLocation.x
                    camY = cameraLocation.y
                    camZ = cameraLocation.z
                end
        elseif tag.Tag == SHOWCASE_TAG then
            foundShowcase = true
        end
    end)

    if foundCamera == nil then
        local cameraQuery = ecs:Query({ "TagComponent", "TransformComponent" })
        cameraQuery:Each(function(entity, tag, transform)
            if tag.Tag == CAMERA_TAG then
                foundCamera = entity
                local cameraLocation = transform.Location
                if cameraLocation ~= nil then
                    camX = cameraLocation.x
                    camY = cameraLocation.y
                    camZ = cameraLocation.z
                end
            elseif tag.Tag == SHOWCASE_TAG then
                foundShowcase = true
            end
        end)
    end

    local handTargetQuery = ecs:Query({ "TagComponent", "TransformComponent" })
    handTargetQuery:Each(function(entity, tag)
        if tag.Tag == RIGHT_HAND_TARGET_TAG then
            foundHandTarget = entity
        end
    end)

    local handIkQuery = ecs:Query({ "TagComponent", "TwoBoneIkComponent" })
    handIkQuery:Each(function(entity, tag, ik)
        if tag.Tag == RIGHT_HAND_IK_TAG then
            foundHandIk = entity
            handIkEnabled = ik.Enabled ~= 0
        end
    end)

    if foundCharacter == nil then
        if foundShowcase then
            print("[ANIM-SHOWCASE] Level is present but entity '" .. CHARACTER_TAG
                .. "' with AnimGraphComponent + CharacterControllerComponent was not found; showcase system idle.")
        else
            foreignScene = true
        end
        return false
    end

    character = foundCharacter
    characterId = character:GetID()
    cameraEntity = foundCamera
    charAnim = foundAnim
    charController = foundController
    rightHandTargetEntity = foundHandTarget
    rightHandIkEntity = foundHandIk
    if rightHandIkEntity == nil then
        handIkEnabled = false
    end

    if charTransform == nil then
        print("[ANIM-SHOWCASE] '" .. CHARACTER_TAG .. "' has no TransformComponent; showcase system idle.")
        foreignScene = true
        return false
    end


    if charAnim == nil and not warnedAnim then
        warnedAnim = true
        print("[ANIM-SHOWCASE] Missing AnimGraphComponent on '" .. CHARACTER_TAG .. "': movement still works, animation stays off.")
    end
    if charController == nil and not warnedController then
        warnedController = true
        print("[ANIM-SHOWCASE] Missing CharacterControllerComponent on '" .. CHARACTER_TAG .. "': AnimGraphSystem cannot derive Speed/Direction from velocity.")
    end
    if (rightHandTargetEntity == nil or rightHandIkEntity == nil) and not warnedHandIk then
        warnedHandIk = true
        print("[ANIM-SHOWCASE] Hand IK example is incomplete: expected '" .. RIGHT_HAND_TARGET_TAG
            .. "' (Transform) and '" .. RIGHT_HAND_IK_TAG .. "' (TwoBoneIkComponent); G toggle is idle.")
    end
    if Animation == nil and not animationServiceWarned then
        animationServiceWarned = true
        print("[ANIM-SHOWCASE] Animation.SetParameter unavailable: the AnimGraphSystem maps EnableUpperBodyLayer to AimWeight, so F still works.")
    end

    bound = true
    charRotationApplied = nil
    if not startupPrinted then
        startupPrinted = true
        print("[ANIM-SHOWCASE] ============================================================")
        print("[ANIM-SHOWCASE] Animation graph showcase ready - third-person camera + facing modes + foot IK")
        print("[ANIM-SHOWCASE]   WASD / left stick : Move        Shift : Sprint")
        print("[ANIM-SHOWCASE]   Space         : Jump        F     : Upper-body aim layer")
        print("[ANIM-SHOWCASE]   R             : Root Motion  Tab   : Follow / Free camera")
        print("[ANIM-SHOWCASE]   Mouse / arrow keys: Orbit camera (push up = look up)  Wheel : Zoom")
        print("[ANIM-SHOWCASE]   C             : Facing mode (follow camera / face movement / fixed)")
        print("[ANIM-SHOWCASE]   G             : Hand IK on/off (right hand follows the cyan target)")
        print("[ANIM-SHOWCASE]   Esc / M       : Release / recapture pointer (click HUD after release)")
        print("[ANIM-SHOWCASE] Pointer owner: " .. (engineOwnsPointer and "Editor Play (engine-owned)" or "script-owned"))
        print("[ANIM-SHOWCASE]   Tip: the slope rises toward +X; from the start press A to go uphill (left) or turn and press W.")
        print("[ANIM-SHOWCASE] ============================================================")
    end
    return true
end
local function unbind(skipCursorRelease)
    bound = false
    if not skipCursorRelease and not engineOwnsPointer then
        releaseCursor()
    end
    character = nil
    characterId = nil
    cameraEntity = nil
    charTransform = nil
    charAnim = nil
    charController = nil
    rightHandTargetEntity = nil
    rightHandIkEntity = nil
    resolveTimer = 1.0
end

ecs:AddStartupSystem("AnimationShowcaseStartup", function()
    inScope = isStagePresent()
    if not inScope then
        unbind(true)
        foreignScene = true
        return
    end
    local engineAlreadyCaptured = engineCursorLocked() == true
    unbind(engineAlreadyCaptured)
    foreignScene = false
    speed = 0.0
    dirX = 0.0
    dirZ = 1.0
    charYaw = 0.0
    charRotationApplied = nil
    verticalVelocity = 0.0
    grounded = true
    camYaw = 0.0
    camPitch = math.rad(CAMERA_INITIAL_PITCH_DEG)
    cameraDistance = CAMERA_DEFAULT_DISTANCE
    cameraDistanceTarget = CAMERA_DEFAULT_DISTANCE
    cameraSnapPending = true
    orientationMode = ORIENTATION_FOLLOW_CAMERA
    followCamera = true
    footIkEnabled = false
    handIkEnabled = true
    handPhase = 0.0
    previousHandIkHeld = false
    demoHandIkToggle = false
    engineOwnsPointer = engineAlreadyCaptured
    if engineOwnsPointer then
        cursorLocked = true
        cursorHidden = true
    else
        captureCursor()
    end
    bind()
end)

ecs:AddTeardownSystem("AnimationShowcaseTeardown", function()
    unbind()
end)

ecs:AddSystem("AnimationShowcaseSystem", "Update", function(dt)
    if not inScope or foreignScene then
        return
    end
    dt = math.min(math.max(dt, 0.0), 0.05)
    if not bound then
        resolveTimer = resolveTimer + dt
        if resolveTimer >= 0.5 then
            resolveTimer = 0.0
            bind()
        end
        if not bound then
            return
        end
    end

    local refresh = ecs:Query({ "TagComponent", "TransformComponent", "AnimGraphComponent", "CharacterControllerComponent" })
    local matchedCharacters = 0
    refresh:Each(function(entity, tag, transform, anim, controller)
        if tag.Tag == CHARACTER_TAG then
            matchedCharacters = matchedCharacters + 1
            character = entity
            charTransform = transform
            charAnim = anim
            charController = controller
        end
    end)
    if matchedCharacters == 0 then
        unbind()
        return
    end

    local footFound = false
    local footQuery = ecs:Query({ "TagComponent", "FootIkComponent" })
    footQuery:Each(function(entity, tag, foot)
        if tag.Tag == CHARACTER_TAG then
            footFound = true
            footIkEnabled = foot.Enabled ~= 0
        end
    end)
    if not footFound then
        footIkEnabled = false
    end

    local location = charTransform.Location
    if location == nil then
        return
    end

    local oldX = location.x
    local oldY = location.y
    local oldZ = location.z
    local x = oldX
    local y = oldY
    local z = oldZ

    if demoTeleport ~= nil then
        x = demoTeleport == "slope" and 18.0 or 0.0
        z = demoTeleport == "slope" and -3.0 or 0.0
        y = groundHeightAt(x, z)
        grounded = true
        verticalVelocity = 0.0
        speed = 0.0
        dirX = 0.0
        dirZ = 1.0
        cameraSnapPending = true
        demoTeleport = nil
    end

    -- ---- 1. Input (keyboard + gamepad) -------------------------------------
    local horizontalKey = (keyDown("D", KEY_D) and 1.0 or 0.0) - (keyDown("A", KEY_A) and 1.0 or 0.0)
    local forwardKey = (keyDown("W", KEY_W) and 1.0 or 0.0) - (keyDown("S", KEY_S) and 1.0 or 0.0)
    local gamepadX = axisValue("Move")
    local gamepadZ = firstNonZero(axisValue("MoveVertical"), axisValue("MoveForward"), axisValue("MoveY"), axisValue("Vertical"))
    local inputX = horizontalKey ~= 0.0 and horizontalKey or gamepadX
    local inputZ = forwardKey ~= 0.0 and forwardKey or gamepadZ

    local inputLength = math.sqrt(inputX * inputX + inputZ * inputZ)
    if inputLength > 1.0 then
        inputX = inputX / inputLength
        inputZ = inputZ / inputLength
        inputLength = 1.0
    end

    if demoMove ~= 0 then
        inputX = 0.0
        inputZ = demoMove
        inputLength = 1.0
    end

    -- ---- 1.5 Third-person orbit camera input -------------------------------
    local yawDeltaDeg = 0.0
    local pitchDeltaDeg = 0.0
    if keyDown("Left", KEY_LEFT) then
        yawDeltaDeg = yawDeltaDeg + CAMERA_KEY_YAW_RATE * dt
    end
    if keyDown("Right", KEY_RIGHT) then
        yawDeltaDeg = yawDeltaDeg - CAMERA_KEY_YAW_RATE * dt
    end
    if keyDown("Up", KEY_UP) then
        pitchDeltaDeg = pitchDeltaDeg - CAMERA_KEY_PITCH_RATE * dt
    end
    if keyDown("Down", KEY_DOWN) then
        pitchDeltaDeg = pitchDeltaDeg + CAMERA_KEY_PITCH_RATE * dt
    end

    local engineLocked = engineCursorLocked()
    if engineLocked ~= nil then
        cursorLocked = engineLocked
    end
    if not engineOwnsPointer then
        local cursorToggleHeld = keyDown("Escape", KEY_ESCAPE) or keyDown("M", KEY_M)
        if cursorToggleHeld and not previousCursorToggleHeld then
            if cursorLocked then
                releaseCursor()
                lastEvent = "Pointer released (Esc / M to recapture; HUD clickable)"
            else
                captureCursor()
                lastEvent = "Pointer captured (Esc / M to release)"
            end
            lastEventTimer = 1.8
        end
        previousCursorToggleHeld = cursorToggleHeld
    end

    if cursorLocked and not suppressLookFrame then
        local dx, dy = mouseDelta()
        yawDeltaDeg = yawDeltaDeg - dx * CAMERA_MOUSE_SENSITIVITY
        pitchDeltaDeg = pitchDeltaDeg + dy * CAMERA_MOUSE_SENSITIVITY
    end
    suppressLookFrame = false
    if demoCameraLeft then
        demoCameraLeft = false
        yawDeltaDeg = yawDeltaDeg + CAMERA_BUTTON_YAW_STEP
    end
    if demoCameraRight then
        demoCameraRight = false
        yawDeltaDeg = yawDeltaDeg - CAMERA_BUTTON_YAW_STEP
    end

    camYaw = camYaw + math.rad(yawDeltaDeg)
    camPitch = clampCameraPitch(camPitch + math.rad(pitchDeltaDeg))

    local wheel = scrollValue()
    if wheel ~= 0.0 then
        cameraDistanceTarget = math.max(CAMERA_MIN_DISTANCE, math.min(CAMERA_MAX_DISTANCE,
            cameraDistanceTarget - wheel * CAMERA_SCROLL_STEP))
    end
    cameraDistance = approach(cameraDistance, cameraDistanceTarget, CAMERA_DISTANCE_RATE, dt)

    if demoCameraReset then
        demoCameraReset = false
        camYaw = 0.0
        camPitch = math.rad(CAMERA_INITIAL_PITCH_DEG)
        cameraDistanceTarget = CAMERA_DEFAULT_DISTANCE
        cameraDistance = CAMERA_DEFAULT_DISTANCE
        followCamera = true
        cameraSnapPending = true
        lastEvent = "Control bar: Reset camera"
        lastEventTimer = 1.5
    end

    local forwardX = math.sin(camYaw)
    local forwardZ = math.cos(camYaw)
    local rightX = -math.cos(camYaw)
    local rightZ = math.sin(camYaw)

    if inputLength > 0.05 then
        local targetX = forwardX * inputZ + rightX * inputX
        local targetZ = forwardZ * inputZ + rightZ * inputX
        local targetLength = math.sqrt(targetX * targetX + targetZ * targetZ)
        if targetLength > 0.0001 then
            targetX = targetX / targetLength
            targetZ = targetZ / targetLength
            local turnBlend = 1.0 - math.exp(-16.0 * dt)
            dirX = dirX + (targetX - dirX) * turnBlend
            dirZ = dirZ + (targetZ - dirZ) * turnBlend
            local dirLength = math.sqrt(dirX * dirX + dirZ * dirZ)
            if dirLength > 0.0001 then
                dirX = dirX / dirLength
                dirZ = dirZ / dirLength
            end
        end
    end

    local sprint = keyDown("LeftShift", KEY_LEFT_SHIFT) or actionDown("Sprint") or demoRun
    local targetSpeed = 0.0
    if inputLength > 0.05 then
        targetSpeed = (sprint and RUN_SPEED or WALK_SPEED) * math.min(inputLength, 1.0)
    end
    speed = approach(speed, targetSpeed, ACCELERATION, dt)
    if speed < 0.02 then
        speed = 0.0
    end

    -- ---- 2. Edge-triggered actions -----------------------------------------
    local jumpHeld = keyDown("Space", KEY_SPACE) or actionDown("Jump")
    local jumpPressed = jumpHeld and not previousJumpHeld
    previousJumpHeld = jumpHeld
    if demoJump then
        demoJump = false
        jumpPressed = true
    end
    if jumpPressed and grounded then
        verticalVelocity = JUMP_SPEED
        grounded = false
        lastEvent = "Jump"
        lastEventTimer = 1.4
    end

    local rmbDown = false
    if type(Input.MouseButton) == "function" then
        local ok, down = pcall(Input.MouseButton, 1)
        if ok and down == true then
            rmbDown = true
        end
    end

    local aimHeld = keyDown("F", KEY_F) or actionPressed("Interact")
    local aimPressed = aimHeld and not previousAimHeld
    previousAimHeld = aimHeld
    if demoAimToggle then
        demoAimToggle = false
        aimPressed = true
    end
    if aimPressed then
        aim = not aim
        lastEvent = aim and "Aim layer on (F)" or "Aim layer off (F)"
        lastEventTimer = 2.0
        print("[ANIM-SHOWCASE] Upper-body aim layer " .. (aim and "ON" or "OFF") .. " (F).")
    end

    local currentEffectiveAim = aim or rmbDown
    if currentEffectiveAim ~= effectiveAim then
        effectiveAim = currentEffectiveAim
        if rmbDown and not aim then
            lastEvent = "RMB aim"
            lastEventTimer = 1.0
        end
        if charAnim ~= nil then
            pcall(function() charAnim.EnableUpperBodyLayer = effectiveAim and 1 or 0 end)
        end
        pushAimWeight(effectiveAim and 1.0 or 0.0)
    end

    local rootMotionHeld = keyDown("R", KEY_R)
    local rootMotionPressed = rootMotionHeld and not previousRootMotionHeld
    previousRootMotionHeld = rootMotionHeld
    if demoRootToggle then
        demoRootToggle = false
        rootMotionPressed = true
    end
    if rootMotionPressed then
        rootMotion = not rootMotion
        if charAnim ~= nil then
            charAnim.EnableRootMotion = rootMotion and 1 or 0
        end
        lastEvent = rootMotion and "Root motion: animation" or "Root motion: script"
        lastEventTimer = 2.0
        if rootMotion then
            print("[ANIM-SHOWCASE] Root Motion ON: translation now comes from the clip; if the clip has no root displacement the character stays put (expected).")
        else
            print("[ANIM-SHOWCASE] Root Motion OFF: character translation is driven by input again.")
        end
    end

    local cameraHeld = keyDown("Tab", KEY_TAB)
    local cameraPressed = cameraHeld and not previousCameraHeld
    previousCameraHeld = cameraHeld
    if demoCameraToggle then
        demoCameraToggle = false
        cameraPressed = true
    end
    if cameraPressed then
        followCamera = not followCamera
        lastEvent = followCamera and "Camera: follow" or "Camera: free (locked)"
        lastEventTimer = 2.0
        print("[ANIM-SHOWCASE] Camera " .. (followCamera and "follow" or "free (locked)") .. " (Tab).")
    end

    local orientationHeld = keyDown("C", KEY_C)
    local orientationPressed = orientationHeld and not previousOrientationHeld
    previousOrientationHeld = orientationHeld
    if demoOrientationToggle then
        demoOrientationToggle = false
        orientationPressed = true
    end
    if orientationPressed then
        orientationMode = orientationMode % #ORIENTATION_LABELS + 1
        lastEvent = "Facing: " .. orientationLabel()
        lastEventTimer = 2.0
        print("[ANIM-SHOWCASE] Orientation mode: " .. orientationLabel() .. " (C).")
    end

    local handIkHeld = keyDown("G", KEY_G)
    local handIkPressed = handIkHeld and not previousHandIkHeld
    previousHandIkHeld = handIkHeld
    if demoHandIkToggle then
        demoHandIkToggle = false
        handIkPressed = true
    end
    if handIkPressed then
        local handToggleApplied = false
        local handIkQuery = ecs:Query({ "TagComponent", "TwoBoneIkComponent" })
        handIkQuery:Each(function(entity, tag, ik)
            if tag.Tag == RIGHT_HAND_IK_TAG then
                handIkEnabled = not handIkEnabled
                ik.Enabled = handIkEnabled and 1 or 0
                handToggleApplied = true
            end
        end)
        if handToggleApplied then
            lastEvent = handIkEnabled and "Hand IK: on" or "Hand IK: off"
            lastEventTimer = 2.0
            print("[ANIM-SHOWCASE] Hand IK " .. (handIkEnabled and "ON" or "OFF") .. " (G).")
        else
            lastEvent = "Hand IK entity not found"
            lastEventTimer = 2.0
            if not warnedHandIk then
                warnedHandIk = true
                print("[ANIM-SHOWCASE] Cannot toggle hand IK: entity '" .. RIGHT_HAND_IK_TAG
                    .. "' with TwoBoneIkComponent was not found.")
            end
        end
    end

    -- ---- 3. Horizontal motion ----------------------------------------------
    if not rootMotion then
        local stepX = dirX * speed * dt
        local stepZ = dirZ * speed * dt
        if stepX ~= 0.0 or stepZ ~= 0.0 then
            local nextX = x + stepX
            local nextZ = z + stepZ
            local moveLen = math.sqrt(stepX * stepX + stepZ * stepZ)
            local blocked = false
            if Physics and type(Physics.Raycast) == "function" and moveLen > 0.0001 then
                local ok, hit = pcall(Physics.Raycast, x, y + 0.8, z, dirX, 0.0, dirZ, moveLen + 0.35, 4294967295)
                if ok and hit and hit.Hit and (characterId == nil or hit.Entity ~= characterId) then
                    local ny = hit.Normal and (hit.Normal.y or (hit.normal and hit.normal.y)) or 0.0
                    if ny < 0.6 then
                        blocked = true
                    end
                end
            end
            local aheadGround = groundHeightAt(nextX, nextZ)
            if blocked then
            elseif grounded and (aheadGround - y) > MAX_STEP_UP then
                lastEvent = "Step too high"
                lastEventTimer = 0.9
            else
                x = nextX
                z = nextZ
            end
        end
    end

    -- ---- 4. Vertical motion + ground follow --------------------------------
    x = math.max(WORLD_MIN_X, math.min(WORLD_MAX_X, x))
    z = math.max(WORLD_MIN_Z, math.min(WORLD_MAX_Z, z))

    if not grounded then
        verticalVelocity = verticalVelocity + GRAVITY * dt
        y = y + verticalVelocity * dt
    end

    local groundY = groundHeightAt(x, z)
    if grounded then
        if groundY < y - 0.5 then
            grounded = false
            verticalVelocity = 0.0
        else
            y = approach(y, groundY, GROUND_SNAP_RATE, dt)
            verticalVelocity = 0.0
        end
    elseif y <= groundY and verticalVelocity <= 0.0 then
        y = groundY
        verticalVelocity = 0.0
        grounded = true
        lastEvent = "Landed"
        lastEventTimer = 1.0
    end

    -- ---- 4.5 Character facing modes ----------------------------------------
    local targetCharYaw = charYaw
    if orientationMode == ORIENTATION_FOLLOW_CAMERA then
        targetCharYaw = camYaw
    elseif orientationMode == ORIENTATION_MOVE_DIRECTION then
        if inputLength > 0.05 then
            targetCharYaw = math.atan2(dirX, dirZ)
        end
    else
        targetCharYaw = 0.0
    end

    local yawBlend = 1.0 - math.exp(-CHARACTER_TURN_RATE * dt)
    charYaw = charYaw + shortestAngle(targetCharYaw - charYaw) * yawBlend
    if charRotationApplied == nil or
        math.abs(shortestAngle(charYaw - charRotationApplied)) > 0.0001 then
        if setRotation(charTransform, 0.0, math.deg(charYaw), 0.0) then
            charRotationApplied = charYaw
        end
    end

    if charController ~= nil then
        charController.Velocity = vec3.new(dirX * speed, verticalVelocity, dirZ * speed)
        charController.Grounded = grounded
    end

    if math.abs(x - oldX) + math.abs(y - oldY) + math.abs(z - oldZ) > 0.000001 then
        charTransform.Location = vec3.new(x, y, z)
    end

    -- ---- 4.6 Hand IK target motion -----------------------------------------
    handPhase = handPhase + dt * HAND_MOTION_RATE
    if handPhase > math.pi * 2.0 then
        handPhase = handPhase - math.pi * 2.0
    end
    local handLateral = HAND_BASE_RIGHT + HAND_SWAY_LATERAL * math.sin(handPhase)
    local handForward = HAND_BASE_FORWARD + HAND_SWAY_FORWARD * math.sin(handPhase * 2.0)
    local handHeight = y + HAND_BASE_HEIGHT + HAND_SWAY_HEIGHT * (0.5 - 0.5 * math.cos(handPhase * 2.0))
    local charRightX = -math.cos(charYaw)
    local charRightZ = math.sin(charYaw)
    local charForwardX = math.sin(charYaw)
    local charForwardZ = math.cos(charYaw)
    local handTargetX = x + charRightX * handLateral + charForwardX * handForward
    local handTargetZ = z + charRightZ * handLateral + charForwardZ * handForward
    local handTargetQuery = ecs:Query({ "TagComponent", "TransformComponent" })
    handTargetQuery:Each(function(entity, tag, transform)
        if tag.Tag == RIGHT_HAND_TARGET_TAG then
            transform.Location = vec3.new(handTargetX, handHeight, handTargetZ)
        end
    end)

    if effectiveAim then
        pushAimWeight(1.0)
    end

    -- ---- 5. Third-person orbit camera --------------------------------------
    local orbitHorizontal = cameraDistance * math.cos(camPitch)
    local orbitVertical = cameraDistance * math.sin(camPitch)
    local desiredX = x - math.sin(camYaw) * orbitHorizontal
    local desiredY = y + CAMERA_TARGET_HEIGHT + orbitVertical
    local desiredZ = z - math.cos(camYaw) * orbitHorizontal

    local groundAtCamera = groundHeightAt(desiredX, desiredZ)
    if desiredY < groundAtCamera + CAMERA_MIN_CLEARANCE then
        desiredY = groundAtCamera + CAMERA_MIN_CLEARANCE
    end

    if followCamera then
        if cameraSnapPending then
            camX = desiredX
            camY = desiredY
            camZ = desiredZ
            cameraSnapPending = false
        else
            local blend = 1.0 - math.exp(-CAMERA_FOLLOW_RATE * dt)
            camX = camX + (desiredX - camX) * blend
            camY = camY + (desiredY - camY) * blend
            camZ = camZ + (desiredZ - camZ) * blend
        end

        local cameraGround = groundHeightAt(camX, camZ)
        if camY < cameraGround + CAMERA_MIN_CLEARANCE then
            camY = cameraGround + CAMERA_MIN_CLEARANCE
        end

        local cameraQuery = ecs:Query({ "TagComponent", "TransformComponent" })
        cameraQuery:Each(function(entity, tag, transform)
            if tag.Tag == CAMERA_TAG then
                transform.Location = vec3.new(camX, camY, camZ)
                setRotation(transform, -math.deg(camPitch), math.deg(camYaw) + 180.0, 0.0)
            end
        end)
    end

    if lastEventTimer > 0.0 then
        lastEventTimer = math.max(0.0, lastEventTimer - dt)
        if lastEventTimer == 0.0 then
            lastEvent = "Ready"
        end
    end
end)

ui.onDraw(function()
    if not inScope or not bound then
        return
    end

    ui.panel(24, 24, 436, 560, "Animation Graph and AnimationPlayer Showcase")
    ui.text(40, 58, "Animation state   " .. stateLabel() .. (effectiveAim and "  [upper-body Aimoverlay]" or ""), 16)
    ui.text(40, 82, string.format("Blend space   Speed: %.2f m/s (0..4.5)   Direction: %d° (-180..180°)", speed, math.floor(localDirectionAngleDeg() + 0.5)), 12)
    ui.text(40, 102, "Phase sync   [On] normalized gait phase alignment (no foot sliding)", 12)
    ui.text(40, 122, "Simple playback   [demo entity: 910000000000000016] AnimationPlayerComponent", 12)
    ui.text(40, 142, "Aim pose   " .. (effectiveAim and "on (RMB/F triggers Spine1 recursive mask)" or "off"), 13)
    ui.text(40, 162, "Root motion     " .. (rootMotion and "animation root displacement (loop wrap and stripping)" or "script input driven"), 13)
    ui.text(40, 182, string.format("Third-person camera   %s  Yaw %d deg  Pitch %d deg  Distance %.1f m",
        cameraModeLabel(), math.floor(wrapDegrees(math.deg(camYaw)) + 0.5),
        math.floor(math.deg(camPitch) + 0.5), cameraDistance), 12)
    ui.text(40, 202, "Facing mode   " .. orientationLabel(), 13)
    ui.text(40, 222, string.format("IK solve     Foot ground contact[%s]   Right-hand two-bone IK[%s]",
        footIkEnabled and "on" or "off", handIkEnabled and "on" or "off"), 13)
    ui.text(40, 244, "Controls: WASD move   Shift sprint   RMB / F aim   Space jump", 12)
    ui.text(40, 264, "Shortcuts: mouse/arrows orbit   wheel zoom   G hand IK   R root motion   C facing", 11)
    ui.text(40, 284, "Last action: " .. lastEvent, 12)

    if ui.button("demo_walk", 40, 310, 104, 26, (demoMove == 1 and not demoRun) and "Walk (on)" or "Walk") then
        demoMove = (demoMove == 1) and 0 or 1
        lastEvent = demoMove == 1 and "Control bar: Walk" or "Control bar: Stop"
        lastEventTimer = 1.4
    end
    if ui.button("demo_run", 152, 310, 104, 26, demoRun and "Sprint (on)" or "Sprint") then
        demoRun = not demoRun
        if demoRun then demoMove = 1 end
        lastEvent = demoRun and "Control bar: Sprint" or "Control bar: Restore walk speed"
        lastEventTimer = 1.4
    end
    if ui.button("demo_stop", 264, 310, 104, 26, "Stop") then
        demoMove = 0
        demoRun = false
        lastEvent = "Control bar: Stop"
        lastEventTimer = 1.0
    end
    if ui.button("demo_jump", 40, 344, 120, 26, "Jump") then
        demoJump = true
        lastEvent = "Control bar: Jump"
        lastEventTimer = 1.0
    end
    if ui.button("demo_aim", 168, 344, 120, 26, effectiveAim and "Aim (on)" or "Aim") then
        demoAimToggle = true
        lastEvent = "Control bar: Aim"
        lastEventTimer = 1.0
    end
    if ui.button("demo_root", 40, 378, 156, 26, rootMotion and "Root Motion (on)" or "Root Motion") then
        demoRootToggle = true
        lastEvent = "Control bar: Root motion"
        lastEventTimer = 1.0
    end
    if ui.button("demo_camera", 204, 378, 156, 26, followCamera and "Camera [Follow]" or "Camera [Free]") then
        demoCameraToggle = true
        lastEvent = "Control bar: Camera follow/free"
        lastEventTimer = 1.0
    end
    if ui.button("demo_slope", 40, 412, 156, 26, "Slope Demo (Foot IK)") then
        demoTeleport = "slope"
        demoMove = 0
        demoRun = false
        lastEvent = "Control bar: Slope foot IK demo"
        lastEventTimer = 2.0
    end
    if ui.button("demo_reset", 204, 412, 156, 26, "Reset Position") then
        demoTeleport = "origin"
        demoMove = 0
        demoRun = false
        lastEvent = "Control bar: Reset to start"
        lastEventTimer = 2.0
    end
    if ui.button("demo_cam_left", 40, 446, 104, 26, "Camera Left") then
        demoCameraLeft = true
        lastEvent = "Control bar: Camera left"
        lastEventTimer = 1.0
    end
    if ui.button("demo_cam_right", 152, 446, 104, 26, "Camera Right") then
        demoCameraRight = true
        lastEvent = "Control bar: Camera right"
        lastEventTimer = 1.0
    end
    if ui.button("demo_orientation", 264, 446, 104, 26, "Facing Mode") then
        demoOrientationToggle = true
        lastEvent = "Control bar: Cycle facing mode"
        lastEventTimer = 1.0
    end
    if ui.button("demo_cam_reset", 40, 480, 156, 26, "Reset Camera") then
        demoCameraReset = true
        lastEvent = "Control bar: Reset camera"
        lastEventTimer = 1.0
    end
    if ui.button("demo_hand_ik", 40, 514, 320, 26, handIkEnabled and "Hand IK (on)" or "Hand IK (off)") then
        demoHandIkToggle = true
        lastEvent = "Control bar: Hand IK"
        lastEventTimer = 1.0
    end
    ui.text(40, 548, "Click a button, or use the keyboard shortcuts above (G toggles hand IK).", 11)
end)





















