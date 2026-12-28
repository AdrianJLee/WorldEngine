"""Exercise a real project plugin in attached, floating and scrolled Editor panels.

python -B tests/Ui/EditorPluginPanelSmoke.py --build build/x64-Debug --out build/plugin-panel-smoke
"""
import argparse
import json
from pathlib import Path
import shutil

from ContentBrowserMenuSmoke import check, wait, widget
from EditorWindowLifecycleSmoke import state
from EditorWorkspaceSmoke import editor
from GameUiSmoke import ROOT, project_copy, stage


PLUGIN = "test.editorui"
PANEL = f"plugin.panel.{PLUGIN}.{PLUGIN}.panel"
PING, SECOND = PLUGIN + ".ping", PLUGIN + ".second"


def data(send, command, **params):
    result = send(command, **params)
    return json.loads(result) if isinstance(result, str) else result


def commands(send):
    return {item["id"]: item for item in data(send, "plugin.commands")["commands"] if item["plugin"] == PLUGIN}


def panel_nodes(send):
    # The main dock's attach-tag remains visible while the document floats.
    # It describes the window, not a second instance of the plugin controls.
    return [n for n in send("ui.tree") if n["panel"] == PANEL and n["visible"] and n["kind"] != "attach-tag"]


def panel(send, mode, enabled):
    def read():
        nodes = panel_nodes(send)
        if not nodes or state(send, PANEL) != mode:
            return None
        windows = {n["window"] for n in nodes}
        if len(windows) != 1 or ("main" in windows) != (mode == "attached"):
            return None
        found = {}
        for key, kind in (("", "panel"), (".enabled", "checkbox"), (".ping", "button")):
            matches = [n for n in nodes if n["kind"] == kind and n["id"] == widget(PANEL + key)]
            if len(matches) != 1:
                return None
            item = matches[0]
            if key and not (item["enabled"] and item["interactive"]):
                return None
            found[kind] = item
        if found["panel"]["value"] != PLUGIN or found["checkbox"]["value"] != str(enabled).lower():
            return None
        return found

    return wait(f"{mode} plugin panel with Enabled={enabled}", read, 12)


def invoke(send, node):
    send("ui.invoke", **{k: node[k] for k in ("window", "panel", "kind", "id")})


def ping(send, button, expected):
    invoke(send, button)
    wait("plugin command invoked exactly once", lambda: commands(send)[PING]["invokes"] == expected)
    counters = commands(send)
    check(counters[PING]["invokes"] == expected and counters[SECOND]["invokes"] == 0, counters)
    return counters


def scroll_float(send, current, record):
    # At 150% UI scale the smallest supported physical window clips the last row.
    window = current["panel"]["window"]
    send("ui.resize", panel=PANEL, width=540, height=160)

    def clipped():
        nodes = panel_nodes(send)
        root = next((n for n in nodes if n["kind"] == "panel" and n["window"] == window), None)
        if root and root["rect"][3] < 100 and not any(n["id"] == widget(PANEL + ".ping") for n in nodes):
            return root
        return None

    root = record["clipped"] = wait("small floating panel clips Ping", clipped)
    x, y, w, h = root["rect"]
    point = dict(window=window, x=round(x + w / 2), y=round(y + h * .75))
    send("ui.wheel", delta=-2, **point)
    button = record["scrolled"] = wait("Ping reachable after scrolling", lambda: next(
        (n for n in panel_nodes(send) if n["window"] == window and n["id"] == widget(PANEL + ".ping")
         and n["interactive"] and n["hitRect"][3] >= n["rect"][3] - .1), None))
    check(button["rect"][1] < current["button"]["rect"][1], button)
    record["floatingCommand"] = ping(send, button, 2)
    send("ui.wheel", delta=2, **point)
    wait("scroll back to start", clipped)
    send("ui.resize", panel=PANEL, width=640, height=480)
    return panel(send, "floating", False)


def exercise(send, package, record):
    info = record["info"] = data(send, "plugin.info", id=PLUGIN)
    entry = info["plugin"]
    check(entry["state"] == "loaded" and entry["scope"] == "project" and
          Path(entry["root"]).resolve() == package and Path(info["manifest"]).resolve() == package / "plugin.we.yaml",
          info)
    check(info["ledgers"]["editor_commands"] == 2 and info["ledgers"]["editor_panels"] == 1, info)
    before = record["before"] = commands(send)
    check(set(before) == {PING, SECOND} and all(c["invokes"] == 0 for c in before.values()), before)
    send("ui.open", panel=PANEL)
    attached = record["attached"] = panel(send, "attached", True)
    invoke(send, attached["checkbox"])
    changed = record["disabled"] = panel(send, "attached", False)
    record["attachedCommand"] = ping(send, changed["button"], 1)
    send("ui.detach", panel=PANEL)
    floating = record["floating"] = panel(send, "floating", False)
    check(floating["panel"]["window"] != attached["panel"]["window"], floating)
    # The plugin owns the bool. A newly mounted host must read the changed
    # value back from the DLL after switching WUI contexts.
    expanded = record["expanded"] = scroll_float(send, floating, record)
    invoke(send, expanded["checkbox"])
    record["reenabled"] = panel(send, "floating", True)
    send("ui.attach", panel=PANEL)
    reattached = record["reattached"] = panel(send, "attached", True)
    invoke(send, reattached["checkbox"])
    panel(send, "attached", False)
    send("ui.close", panel=PANEL)
    wait("plugin surface removed", lambda: state(send, PANEL) == "hidden" and not panel_nodes(send))
    send("ui.open", panel=PANEL)
    reopened = record["reopened"] = panel(send, "attached", False)
    record["reopenedCommand"] = ping(send, reopened["button"], 3)
    send("plugin.command.run", id=before[SECOND]["name"])
    final = record["final"] = commands(send)
    check(final[PING]["invokes"] == 3 and final[SECOND]["invokes"] == 1, final)
    send("ui.detach", panel=PANEL)
    record["beforeRestart"] = panel(send, "floating", False)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    build, out = args.build.resolve(), args.out.resolve()
    binary = build / "tests/Debug/WePluginTestEditorUi.dll"
    check(binary.is_file(), ("Missing Debug test plugin", binary))
    check((ROOT / "build").resolve() == ROOT / "build" and ROOT / "build" in out.parents,
          "Use a fresh --out under this checkout's build directory to exclude recent-project writes")
    out.mkdir(parents=True, exist_ok=False)
    for folder in ("AppData/Local", "AppData/Roaming", "Temp"):
        (out / "profile" / folder).mkdir(parents=True)
    exe = stage(build, out, "Editor")
    project = project_copy(out)
    package = project / "plugins" / PLUGIN
    (package / "bin").mkdir(parents=True, exist_ok=False)
    shutil.copy2(binary, package / "bin" / (PLUGIN + ".dll"))
    (package / "plugin.we.yaml").write_text(
        f"id: {PLUGIN}\nname: Test Editor UI\nversion: 1.0.0\nscope: project\nship: never\n", encoding="utf-8")
    report = {"first": {}, "restart": {}, "clean": {}}
    try:
        with editor(exe, project, out, "first", report["first"], ui_scale=1.5) as send:
            exercise(send, package, report["first"])
        # The host also accounts for commands that throw. Check the plugin's
        # own callback log and the button's InvokeCommand result separately.
        log = (out / "first.log").read_text(encoding="utf-8", errors="replace")
        callbacks = [line for line in log.splitlines() if "test.editorui: command: plugin command invoked" in line]
        report["first"]["dllCallbacks"] = callbacks
        check(len(callbacks) == 4 and all(f"count={i}" in line for i, line in enumerate(callbacks, 1)), callbacks)
        check(log.count("test.editorui: panel button invoked the command") == 3 and
              "test.editorui: panel button could not invoke" not in log, "Plugin button callback did not complete")
        # The workspace reopens the floating panel, while a fresh DLL instance
        # supplies its own default value and zero command counts.
        with editor(exe, project, out, "restart", report["restart"]) as send:
            report["restart"]["panel"] = panel(send, "floating", True)
            reset = report["restart"]["commands"] = commands(send)
            check(set(reset) == {PING, SECOND} and all(c["invokes"] == 0 for c in reset.values()), reset)
            send("ui.close", panel=PANEL)
            wait("floating plugin closed", lambda: state(send, PANEL) == "hidden" and not panel_nodes(send))
        clean = project_copy(out / "without-plugin")
        with editor(exe, clean, out, "clean", report["clean"]) as send:
            plugins = data(send, "plugin.list")["plugins"]
            check(all(p["id"] != PLUGIN for p in plugins) and not commands(send) and not panel_nodes(send), plugins)
            try:
                send("ui.open", panel=PANEL)
            except AssertionError as error:
                check("unavailable" in str(error), error)
                report["clean"]["rejected"] = str(error)
            else:
                raise AssertionError("An unrelated project was able to open the test plugin")
    finally:
        (out / "plugin-panel.json").write_text(json.dumps(report, ensure_ascii=False, indent=2), encoding="utf-8")
    print("PASS: project plugin callbacks, checkbox readback, floating scroll, reattach, reopen and isolation")


if __name__ == "__main__":
    main()
