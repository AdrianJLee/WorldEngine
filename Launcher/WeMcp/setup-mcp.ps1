[CmdletBinding()]
param(
    [string]$ProjectDir = "",
    [ValidateSet("all", "cursor", "claude", "codex", "windsurf", "cline")]
    [string]$TargetClient = "all",
    [int]$Port = 8089,
    [string]$Role = "producer",
    [ValidateSet("configure", "remove")]
    [string]$Action = "configure",
    [switch]$OnlyInstalled
)

$ErrorActionPreference = "Stop"

$script:Failures = 0
$script:Changed = 0
$script:Skipped = 0

function Write-Step([string]$Level, [string]$Client, [string]$Message) {
    Write-Host ("[{0}] {1}: {2}" -f $Level, $Client, $Message)
}

function Fail([string]$Client, [string]$Message) {
    $script:Failures++
    Write-Step "FAIL" $Client $Message
}

function Write-Utf8NoBom([string]$Path, [string]$Text) {
    $parent = Split-Path -Parent $Path
    if ($parent -and -not (Test-Path $parent)) {
        New-Item -ItemType Directory -Path $parent -Force | Out-Null
    }
    $encoding = New-Object System.Text.UTF8Encoding($false)
    [System.IO.File]::WriteAllText($Path, $Text, $encoding)
}

function Read-TextFile([string]$Path) {
    if (-not (Test-Path $Path)) { return "" }
    return [System.IO.File]::ReadAllText($Path)
}

function Resolve-McpExecutable {
    $candidates = @(
        (Join-Path $PSScriptRoot "..\..\build\x64-Debug\Launcher\Debug\WeMcp.exe"),
        (Join-Path $PSScriptRoot "..\..\build\x64-Debug\Launcher\Debug\we-mcp.exe"),
        (Join-Path $PSScriptRoot "..\..\build\x64-Release\Launcher\Release\WeMcp.exe"),
        (Join-Path $PSScriptRoot "..\..\build\x64-Release\Launcher\Release\we-mcp.exe"),
        (Join-Path $PSScriptRoot "bin\WeMcp.exe"),
        (Join-Path $PSScriptRoot "bin\we-mcp.exe")
    )

    foreach ($candidate in $candidates) {
        if (Test-Path $candidate) {
            return (Resolve-Path $candidate).Path
        }
    }
    return $null
}

function Resolve-ProjectDirectory([string]$Requested) {
    if ([string]::IsNullOrWhiteSpace($Requested)) {
        return (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
    }
    if (Test-Path $Requested) {
        return (Resolve-Path $Requested).Path
    }
    return $Requested
}

function Get-ClientTargets([string]$Root) {
    $targets = New-Object System.Collections.ArrayList

    $targets.Add([pscustomobject]@{
        Id = "cursor"; Name = "Cursor (Workspace)"
        ConfigPath = (Join-Path $Root ".cursor\mcp.json"); Format = "json"
        Probes = @(
            (Join-Path $Root ".cursor"),
            (Join-Path $env:USERPROFILE ".cursor"),
            (Join-Path $env:LOCALAPPDATA "Programs\Cursor\Cursor.exe"),
            (Join-Path $env:LOCALAPPDATA "Programs\cursor\Cursor.exe")
        )
    }) | Out-Null

    if (-not [string]::IsNullOrWhiteSpace($env:USERPROFILE)) {
        $targets.Add([pscustomobject]@{
            Id = "cursor"; Name = "Cursor (Global)"
            ConfigPath = (Join-Path $env:USERPROFILE ".cursor\mcp.json"); Format = "json"
            Probes = @((Join-Path $env:USERPROFILE ".cursor"))
        }) | Out-Null
    }

    $targets.Add([pscustomobject]@{
        Id = "claude"; Name = "Claude Desktop"
        ConfigPath = (Join-Path $env:APPDATA "Claude\claude_desktop_config.json"); Format = "json"
        Probes = @(
            (Join-Path $env:APPDATA "Claude"),
            (Join-Path $env:LOCALAPPDATA "AnthropicClaude")
        )
    }) | Out-Null

    $targets.Add([pscustomobject]@{
        Id = "codex"; Name = "Codex"
        ConfigPath = (Join-Path $env:USERPROFILE ".codex\config.toml"); Format = "toml"
        Probes = @(
            (Join-Path $env:USERPROFILE ".codex"),
            (Join-Path $env:USERPROFILE ".codex\config.toml")
        )
    }) | Out-Null

    $targets.Add([pscustomobject]@{
        Id = "windsurf"; Name = "Windsurf"
        ConfigPath = (Join-Path $env:USERPROFILE ".codeium\windsurf\mcp_config.json"); Format = "json"
        Probes = @(
            (Join-Path $env:USERPROFILE ".codeium\windsurf"),
            (Join-Path $env:LOCALAPPDATA "Programs\Windsurf")
        )
    }) | Out-Null

    $targets.Add([pscustomobject]@{
        Id = "cline"; Name = "VS Code (Cline)"
        ConfigPath = (Join-Path $env:APPDATA "Code\User\globalStorage\saoudrizwan.claude-dev\settings\cline_mcp_settings.json"); Format = "json"
        Probes = @(
            (Join-Path $env:APPDATA "Code\User\globalStorage\saoudrizwan.claude-dev"),
            (Join-Path $env:USERPROFILE ".vscode\extensions")
        )
    }) | Out-Null

    return $targets
}

function Test-ClientInstalled($Target) {
    foreach ($probe in $Target.Probes) {
        if (-not [string]::IsNullOrWhiteSpace($probe) -and (Test-Path $probe)) { return $true }
    }
    return (Test-Path $Target.ConfigPath)
}

function Test-JsonServerEntry([string]$Path, [string]$ServerName) {
    if (-not (Test-Path $Path)) { return $false }
    try {
        $raw = Read-TextFile $Path
        if ([string]::IsNullOrWhiteSpace($raw)) { return $false }
        $parsed = $raw | ConvertFrom-Json
        if ($null -eq $parsed -or $null -eq $parsed.mcpServers) { return $false }
        return (@($parsed.mcpServers.PSObject.Properties.Name) -contains $ServerName)
    }
    catch {
        return $false
    }
}

function Update-JsonConfig([string]$Path, [string]$ClientName, [string]$ServerName, $ServerConfig) {
    $parsed = $null
    $raw = Read-TextFile $Path
    if (-not [string]::IsNullOrWhiteSpace($raw)) {
        try {
            $parsed = $raw | ConvertFrom-Json
        }
        catch {
            Fail $ClientName "existing JSON is invalid; file left untouched ($Path)"
            return
        }
    }
    if ($null -eq $parsed -or $parsed -isnot [System.Management.Automation.PSCustomObject]) {
        $parsed = [pscustomobject]@{}
    }

    $servers = $parsed.mcpServers
    if ($null -eq $servers -or $servers -isnot [System.Management.Automation.PSCustomObject]) {
        $parsed | Add-Member -NotePropertyName "mcpServers" -NotePropertyValue ([pscustomobject]@{}) -Force
        $servers = $parsed.mcpServers
    }

    if ($Action -eq "remove") {
        if (@($servers.PSObject.Properties.Name) -notcontains $ServerName) {
            $script:Skipped++
            Write-Step "SKIP" $ClientName "no $ServerName entry in $Path"
            return
        }
        $servers.PSObject.Properties.Remove($ServerName)
        Write-Utf8NoBom $Path ($parsed | ConvertTo-Json -Depth 20)
        $script:Changed++
        Write-Step "OK" $ClientName "removed $ServerName from $Path"
        return
    }

    $servers | Add-Member -NotePropertyName $ServerName -NotePropertyValue $ServerConfig -Force
    Write-Utf8NoBom $Path ($parsed | ConvertTo-Json -Depth 20)
    $script:Changed++
    Write-Step "OK" $ClientName "configured $ServerName -> $Path"
}

function Format-TomlString([string]$Value) {
    $escaped = $Value.Replace("\", "\\").Replace('"', '\"')
    return '"' + $escaped + '"'
}

function Remove-TomlServerTables([string]$Text, [string]$ServerName) {
    $escapedName = [regex]::Escape($ServerName)
    $markerPattern = "(?ms)^# >>> worldengine-mcp >>>\r?\n.*?^# <<< worldengine-mcp <<<\r?\n?"
    $Text = [regex]::Replace($Text, $markerPattern, "")

    $tablePattern = "(?ms)^\[mcp_servers\." + $escapedName + "(?:\.[^\]]*)?\]\r?\n.*?(?=^\[|\z)"
    for ($i = 0; $i -lt 8; $i++) {
        $updated = [regex]::Replace($Text, $tablePattern, "")
        if ($updated -eq $Text) { break }
        $Text = $updated
    }
    return [regex]::Replace($Text, "(\r?\n){3,}", "`r`n`r`n")
}

function Update-CodexToml([string]$Path, [string]$ClientName, [string]$ServerName, $ServerConfig) {
    $markerBegin = "# >>> worldengine-mcp >>>"
    $markerEnd = "# <<< worldengine-mcp <<<"
    $Text = Read-TextFile $Path

    if ($Action -eq "remove") {
        $hadEntry = ($Text -match [regex]::Escape("[mcp_servers." + $ServerName + "]")) -or ($Text -match ">>> worldengine-mcp >>>")
        $Text = Remove-TomlServerTables $Text $ServerName
        if (-not $hadEntry) {
            $script:Skipped++
            Write-Step "SKIP" $ClientName "no $ServerName entry in $Path"
            return
        }
        Write-Utf8NoBom $Path $Text.TrimEnd() + "`r`n"
        $script:Changed++
        Write-Step "OK" $ClientName "removed $ServerName from $Path"
        return
    }

    $Text = Remove-TomlServerTables $Text $ServerName
    $quotedArgs = @()
    foreach ($arg in $ServerConfig.args) { $quotedArgs += (Format-TomlString $arg) }

    $block = @(
        $markerBegin,
        "[mcp_servers.$ServerName]",
        ("command = " + (Format-TomlString $ServerConfig.command)),
        ("args = [" + ($quotedArgs -join ", ") + "]"),
        "enabled = true",
        $markerEnd
    ) -join "`r`n"

    $trimmed = $Text.TrimEnd()
    if ([string]::IsNullOrWhiteSpace($trimmed)) {
        $result = $block + "`r`n"
    } else {
        $result = $trimmed + "`r`n`r`n" + $block + "`r`n"
    }
    Write-Utf8NoBom $Path $result
    $script:Changed++
    Write-Step "OK" $ClientName "configured $ServerName -> $Path"
}

$ProjectDir = Resolve-ProjectDirectory $ProjectDir
$mcpExe = $null

if ($Action -eq "configure") {
    $mcpExe = Resolve-McpExecutable
    if (-not $mcpExe) {
        Write-Step "FAIL" "WeMcp" "cannot locate WeMcp.exe; build the Launcher target first"
        exit 2
    }
}

Write-Host "==========================================================" -ForegroundColor Cyan
Write-Host " WorldEngine MCP Client Setup" -ForegroundColor Green
Write-Host "==========================================================" -ForegroundColor Cyan
Write-Host "  Action      : $Action"
Write-Host "  Client      : $TargetClient"
Write-Host "  Project Dir : $ProjectDir"
if ($Action -eq "configure") {
    Write-Host "  MCP Binary  : $mcpExe"
    Write-Host "  Port        : $Port"
    Write-Host "  Role        : $Role"
}
Write-Host "----------------------------------------------------------"

$serverName = "worldengine"
$serverConfig = [pscustomobject]@{
    command = $mcpExe
    args = @(
        "--project=$ProjectDir",
        "--port=$Port",
        "--role=$Role"
    )
}

$targets = Get-ClientTargets $ProjectDir
foreach ($target in $targets) {
    if ($TargetClient -ne "all" -and $TargetClient -ne $target.Id) { continue }

    if ($OnlyInstalled -and -not (Test-ClientInstalled $target)) {
        $script:Skipped++
        Write-Step "SKIP" $target.Name "client not detected"
        continue
    }

    try {
        if ($target.Format -eq "toml") {
            Update-CodexToml $target.ConfigPath $target.Name $serverName $serverConfig
        } else {
            Update-JsonConfig $target.ConfigPath $target.Name $serverName $serverConfig
        }
    }
    catch {
        Fail $target.Name "$($_.Exception.Message)"
    }
}

Write-Host "----------------------------------------------------------"
Write-Host (" Summary: {0} changed, {1} skipped, {2} failed" -f $script:Changed, $script:Skipped, $script:Failures) -ForegroundColor Cyan
Write-Host "==========================================================" -ForegroundColor Cyan

if ($script:Failures -gt 0) { exit 1 }
exit 0
