# Native UI regression checks

Run from the repository root in PowerShell after building **ALL_BUILD** in
an x64 Debug tree. The scripts use native Windows processes, Python 3 and
the standard library. Keep the selected build and cook cache exclusive for
the duration of the run. Allow enough disk space for several copies of the
example project, binaries, captures and published packages.

The following commands use a fresh directory under this checkout's
`build/`. The workspace test relies on that location to exclude its
temporary projects from the launcher's recent list. It also checks that
the checkout's existing `local/` preference files stay unchanged. The editor scripts
work on copies of `templates/project-example`. Do not point the asset
editing or publishing tests at a working project.

```powershell
$build = (Resolve-Path 'build/x64-Debug').Path
$run = New-Item -ItemType Directory -Path ("build/ui-" + [guid]::NewGuid().ToString('N'))

function Invoke-WorldUiSmoke([string]$Name, [string]$Case, [string[]]$Options) {
    $dest = Join-Path $run.FullName $Case
    & python -B "tests/Ui/$Name.py" --out $dest @Options
    if ($LASTEXITCODE -ne 0) { throw "Failed $Case in $dest" }
}

$editor = @('--build', $build)
foreach ($name in @(
    'ContentBrowserMenuSmoke', 'EditorSceneInputSmoke', 'EditorViewportBrushSmoke',
    'EditorFoliageBrushSmoke', 'EditorPhysicsBrushSmoke', 'EditorImeSmoke',
    'EditorPanelInputSmoke', 'EditorWindowLifecycleSmoke', 'EditorWorkspaceSmoke',
    'EditorPluginPanelSmoke', 'EditorLocalizationSmoke',
    'UiDesignerWorkflowSmoke', 'UiDesignerSimulationSmoke', 'UiExternalImagesSmoke',
    'UiDesignerMoveSmoke', 'UiDesignerDropdownSmoke', 'AssetReferenceSmoke', 'AssetPreviewSmoke'
)) {
    Invoke-WorldUiSmoke $name $name $editor
}

$ui = Join-Path $run.FullName 'UiDesignerMoveSmoke/project/assets/ui'
foreach ($backend in 'opengl', 'vulkan') {
    $options = $editor + @('--backend', $backend)
    Invoke-WorldUiSmoke 'UiPlaySimulationSmoke' "play-$backend" $options
    Invoke-WorldUiSmoke 'GameUiSmoke' "runtime-$backend" ($options + @(
        '--moved-wui', "$ui/showcase_actions.wui",
        '--moved-luau', "$ui/showcase_actions.ui.luau"
    ))
}

Invoke-WorldUiSmoke 'UiPackageSmoke' 'roles' @('--server', "$build/Server/Debug/WorldServer.exe")
Invoke-WorldUiSmoke 'UiPackageSmoke' 'cook' @(
    '--editor', "$build/Editor/Debug/Editor.exe", '--strip-source-textures'
)
Invoke-WorldUiSmoke 'UiPackageSmoke' 'offline' @(
    '--package', (Join-Path $run.FullName 'cook/recooked'), '--strip-source-textures'
)
```

## What the evidence means

| Check | Evidence to inspect |
| --- | --- |
| Menu and document workflow | The intended new file exists exactly once. Cancel leaves the directory unchanged. An independent Editor reads the saved document. |
| Editor localization | Check Chinese and English document titles, toolbar labels, button hit rectangles at 100% and 150%, compact panel tabs, read-only theme atlases and pivot edits after reloading a project atlas. |
| Dropdown visibility | Compare the six painted state options and hover feedback in the main, narrow and detached windows. Selecting a state shows its actual colors and leaves the document unchanged. |
| Asset selection | Inspect the atlas and sprite after selection, undo, redo, save and reload. Check the model, material, audio waveform and sprite animation captures. The material field and scene component must agree after both Inspector and scene edits. |
| Scene and terrain | `scene-input.json` pairs real component values with inspector readings. `brush.json` and the saved terrain rasters show the changed footprint and exact undo/redo. |
| Foliage and physics | `foliage.json` checks instances against the saved terrain, reloads the layer, erases the stroke and checks that an empty erase leaves the file alone. `physics.json` tracks the spawned entities, their transforms and colliders across an independent reload. |
| Windows input | `ime.json` distinguishes directed Windows messages on a private desktop from any conversion observed from the installed IME. Check the recorded candidate and composition bounds, one UTF-16 commit, cancellation and keypad handling. |
| Windows and workspaces | Each reopened asset exposes interactive controls. `workspaces.json` tracks two project identities, one shared preset and independent browser state. |
| Project plugin | `plugin-panel.json` records the test DLL's controls and command counts during detach, scroll, reattach and reopen. A second project has no plugin installed. |
| External artwork | `UiExternalImagesSmoke` calls the external delivery checks in `UiGenerationSmoke` with local PNG and JPEG files. It also tests component overrides and reload. No generation service is required. |
| Simulation and Play | Each startup order records both HUDs, real health values and the dimensions of the two captured windows in `evidence.json`. Only Play may spend a flask. |
| Saved coordinates | Pass both paths from the move test. In each backend the old center must leave the switch enabled and the new center must activate it. |
| Packaging | Inspect all three role results, both packaged material backends and the independent HUD, attack, inventory and Luau launches. An archive listing alone does not verify runtime behavior. |

Run the registered CTest suite separately. In particular, `World.UiCompositing`
reads GPU pixels on both backends. The workspace test moves a native window
outside the available work areas and reopens it with a different UI scale.
Physical monitor disconnection, cross-monitor DPI changes and manual selection
from an IME candidate list still require a workstation with those devices.
