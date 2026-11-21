# WorldEngine MCP Suite (WeMcp)

WeMcp is the Model Context Protocol (MCP) server for WorldEngine. It lets external AI clients inspect and author a project through a stable command surface: scenes, entities, components, assets, Luau scripts, playtests, VFX, audio, navigation, UI, and profiling.

## Source Layout

```text
Launcher/WeMcp/
├── CMakeLists.txt          # Builds WeMcp.exe and the we-mcp.exe alias
├── README.md               # This document
├── setup-mcp.ps1           # Client auto-configurator (configure / remove)
├── templates/              # Reference client snippets
├── src/                    # Native C++17 server
│   ├── main.cpp            # stdio JSON-RPC entry point
│   ├── EngineBridge.h/.cpp # Loopback bridge and headless host lifecycle
│   ├── McpServer.h/.cpp    # Tool groups, batch execution, MCP resources
│   └── McpProtocol.h       # JSON-RPC types
└── skills/
    └── SKILL.md            # Agent-facing usage guide
```

## Client Setup

### From the editor

Open `Tools > AI Assistant (MCP)`. The submenu shows whether this editor instance is reachable on its AI control port and lists every supported client with its current state:

- Cursor
- Claude Desktop
- Codex
- Windsurf
- VS Code (Cline)

Click a client to add or remove the `worldengine` server entry. `Apply to Detected Clients` configures every client found on the machine; `Remove from All Clients` deletes only the `worldengine` entry and preserves other MCP servers.

### From PowerShell

```powershell
# Configure every supported client
.\Launcher\WeMcp\setup-mcp.ps1

# Configure only clients detected on this machine
.\Launcher\WeMcp\setup-mcp.ps1 -OnlyInstalled

# Configure one client
.\Launcher\WeMcp\setup-mcp.ps1 -TargetClient cursor

# Remove the worldengine entry from all clients
.\Launcher\WeMcp\setup-mcp.ps1 -Action remove
```

Configuration locations:

| Client | File | Format |
| --- | --- | --- |
| Cursor (workspace) | `<project>/.cursor/mcp.json` | JSON |
| Cursor (global) | `%USERPROFILE%/.cursor/mcp.json` | JSON |
| Claude Desktop | `%APPDATA%/Claude/claude_desktop_config.json` | JSON |
| Codex | `%USERPROFILE%/.codex/config.toml` | TOML (`[mcp_servers.worldengine]`) |
| Windsurf | `%USERPROFILE%/.codeium/windsurf/mcp_config.json` | JSON |
| VS Code (Cline) | `%APPDATA%/Code/User/globalStorage/saoudrizwan.claude-dev/settings/cline_mcp_settings.json` | JSON |

Restart the AI client after changing its configuration. The setup script writes a managed block for Codex and leaves unrelated tables untouched; `-Action remove` restores the file without the block.

## Does the Editor Need to Be Running?

No. WeMcp connects lazily on the first tool call:

1. If `Editor.exe` is listening on the configured port (default `8089`), WeMcp attaches to that live session.
2. Otherwise it launches `Editor.exe --headless --ai-control=8089` inside a Windows Job Object (`KILL_ON_JOB_CLOSE`), so the hidden host is reclaimed when WeMcp exits.
3. If no host binary can be found, it falls back to an embedded read-only registry (`core` commands only).

The interactive editor only opens the control port when `Editor > Preferences > Automation > AI Control Port` is non-zero, or when it is started with `--ai-control=8089`. With the default value of `0`, an AI client connects to a hidden editor instead of the window on screen. Use `Tools > AI Assistant (MCP) > Enable AI Control on This Editor` and restart the editor to attach clients to the visible session.

Progress and failures are written to `<project>/.we/ai/mcp-setup.log` (configuration) and `<project>/.we/ai/mcp-boot.log` (host connection).

## Core Features

### 1. High-Throughput Batch Execution (`batch_execute`)

```json
{
  "tool": "batch_execute",
  "arguments": {
    "commands": [
      { "tool": "scene.create_entity", "params": { "name": "Player", "location": "0,0,0" } },
      { "tool": "scene.add_component", "params": { "name": "Player", "component": "CameraComponent" } },
      { "tool": "scene.add_component", "params": { "name": "Player", "component": "CharacterControllerComponent" } }
    ],
    "fail_fast": true
  }
}
```

### 2. Dynamic Tool Groups (`manage_tools`)

Tools are divided into groups to keep the advertised surface small. Default active groups: `core`, `scene`, `asset`, `playtest`.

- `manage_tools(action="list_groups")`
- `manage_tools(action="activate", group="vfx")`
- `manage_tools(action="deactivate", group="vfx")`

Available groups: `core`, `scene`, `asset`, `playtest`, `vfx`, `audio`, `navmesh`, `ui`, `profiling`.

### 3. Native MCP Resources

- `worldengine://project/info`: engine version, project root, host mode.
- `worldengine://schemas`: registered ECS component schemas.
- `worldengine://api/stubs`: complete `WorldEngineAPI.luau` scripting stubs.
- `worldengine://tool-groups`: active and available tool groups.

### 4. Lifecycle

- Native C++17, no Python, Node.js, or npm dependency.
- Self-locating binary and project paths.
- Loopback-only control channel.

### 5. High-Level 2D/3D Scene Authoring (`scene.spawn_*`)

- `scene.spawn_whitebox`: Transform, MeshRenderer, material color, and collider for cube/sphere/cylinder/capsule/plane.
- `scene.spawn_sprite2d`: sprite, sorting order, and optional Box2D collider.
- `scene.spawn_tilemap2d`: tilemap chunk with atlas mapping and synthesized collision.
- `scene.spawn_light`: Next-gen 3D and 2D lights/environment: `directional`, `point`, `spot` (cone angles & PCSS), `area` (Rect/Disk/Tube softbox), `reflection_probe` (PMREM box projection), `gi_probe` (DDGI irradiance volume), `volumetric_fog` (3D Froxel media & god rays), `lighting_settings` (HDR AgX/ACES, GTAO, TAA), `point2d`, and `global2d`.
