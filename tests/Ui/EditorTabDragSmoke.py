"""Exercise real Win32 tab and caption messages on a private non-input desktop.

python -B tests/Ui/EditorTabDragSmoke.py --build build/x64-Release --out build/tab-drag-gl
Use --backend vulkan --validate-vulkan with a fresh output directory for Vulkan.
"""
import argparse
from contextlib import contextmanager
import ctypes as ct
from ctypes import wintypes as wt
from pathlib import Path
import re
import shutil
import time

from AssetPreviewSmoke import ppm, write
from ContentBrowserMenuSmoke import check, wait, widget
from EditorImeSmoke import kernel, private_desktop, user
from EditorLocalizationSmoke import stage
import EditorMultiWindowSmoke as multi
from EditorPanelInputSmoke import CHROME, GOLD, SLIDER, ui_node
from EditorRestorePromptSmoke import ATTACHED, SCRIPT
from EditorWindowLifecycleSmoke import top_pages
from GameUiSmoke import ROOT, project_copy
from MaterialFloatingSmoke import visible


MAIN = "main"
MOVE, DOWN, UP = 0x200, 0x201, 0x202
CTRL, ESC = 0x11, 0x1B
user.WindowFromPoint.restype = wt.HWND


def bounds(hwnd):
    rect = wt.RECT()
    check(user.GetWindowRect(hwnd, ct.byref(rect)), "GetWindowRect")
    return [rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top]


def point(node, fraction=.33):
    x, y, w, h = node["hitRect"]
    check(node["visible"] and node["enabled"] and node["interactive"] and min(w, h) > 1, node)
    return round(x + fraction * w), round(y + h * .5)


def screen(hwnd, xy):
    pos = wt.POINT(*xy)
    check(user.ClientToScreen(hwnd, ct.byref(pos)), "ClientToScreen")
    return pos.x, pos.y


def packed(hwnd, xy):
    # The source moves under the cursor during a caption drag. Resolve the
    # current origin for every message, including a release outside its client.
    pos = wt.POINT(*xy)
    check(user.ScreenToClient(hwnd, ct.byref(pos)), "ScreenToClient")
    check(-32768 <= pos.x < 32768 and -32768 <= pos.y < 32768, xy)
    return ((pos.y & 0xffff) << 16) | (pos.x & 0xffff)


class GuiInfo(ct.Structure):
    _fields_ = [("size", wt.DWORD), ("flags", wt.DWORD)] + [
        (field, wt.HWND) for field in ("active", "focus", "capture", "menu", "move", "caret")
    ] + [("rect", wt.RECT)]


def thread_state(hwnd):
    info = GuiInfo(size=ct.sizeof(GuiInfo))
    tid = user.GetWindowThreadProcessId(hwnd, None)
    check(tid and user.GetGUIThreadInfo(tid, ct.byref(info)), "private GUI thread")
    return {key: getattr(info, key) for key in ("active", "focus", "capture", "move")}


@contextmanager
def move_events(hwnd, pid, events):
    """A tab must not enter a system move loop even if it ends where it began."""
    callback = ct.WINFUNCTYPE(None, wt.HANDLE, wt.DWORD, wt.HWND, wt.LONG, wt.LONG, wt.DWORD, wt.DWORD)

    @callback
    def receive(hook, event, handle, obj, child, thread, timestamp):
        if handle == hwnd.value:
            events.append(dict(event=event, time=timestamp, thread=thread))

    user.SetWinEventHook.restype = wt.HANDLE
    hook = user.SetWinEventHook(10, 11, None, receive, pid, user.GetWindowThreadProcessId(hwnd, None), 0)
    check(hook, "observe EVENT_SYSTEM_MOVESIZESTART/END")
    try:
        yield
    finally:
        msg = wt.MSG()
        while user.PeekMessageW(ct.byref(msg), None, 0, 0, 1):
            user.TranslateMessage(ct.byref(msg))
            user.DispatchMessageW(ct.byref(msg))
        check(user.UnhookWinEvent(wt.HANDLE(hook)), "remove test event hook")


def drag_hints(desktop, pid):
    """The normal frame loop is suspended while tracking a native caption."""
    found = []

    @ct.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)
    def visit(handle, _):
        owner, hwnd = wt.DWORD(), wt.HWND(handle)
        user.GetWindowThreadProcessId(hwnd, ct.byref(owner))
        if owner.value == pid and user.IsWindowVisible(hwnd):
            name = ct.create_unicode_buffer(96)
            user.GetClassNameW(hwnd, name, len(name))
            if name.value == "WorldEngine.WorkspaceDragHint":
                label = ct.create_unicode_buffer(512)
                user.GetWindowTextW(hwnd, label, len(label))
                found.append(dict(hwnd=handle, rect=bounds(hwnd), style=user.GetWindowLongW(hwnd, -20),
                                  label=label.value))
        return True

    check(user.EnumDesktopWindows(desktop, visit, 0), "enumerate private drag hints")
    return found


def ownership(rows):
    locations = {}
    for key, row in rows.items():
        groups = [(group["id"], group["pages"]) for group in row["groups"]]
        for group, pages in [*groups, ("top:" + key, row["top_tabs"])]:
            for page in pages:
                check(page not in locations, ("duplicate page", page, key, group))
                locations[page] = (key, group)
    return locations


def structure(rows):
    return {key: (row["top_tabs"], [(g["id"], g["pages"]) for g in row["groups"]])
            for key, row in rows.items()}


class Gestures:
    def __init__(self, send, desktop, out, result):
        self.send, self.desktop, self.out, self.result = send, desktop, out, result
        self.pid = result["first"]["pid"]
        self.handles = {}
        self.events = result["messages"] = []
        self.steps = result["steps"] = {}

    def hwnd(self, key):
        return multi.checked_window(self.handles[key], self.pid)

    def setup(self):
        # Only the initial fixture uses workspace commands. Every subsequent
        # transfer, activation, cancellation and close is driven by Win32.
        main, = visible(self.desktop, self.pid)
        self.handles[MAIN] = main["hwnd"]
        for page in (ATTACHED, SCRIPT):
            self.send("ui.attach", panel=page)
        self.send("ui.detach", panel=multi.OTHER)
        self.send("ui.attach", panel=multi.PANEL)
        self.send("ui.workspace", op="move", panel=multi.PANEL, target=multi.OTHER)
        other, = [key for key in multi.windows(self.send) if key != MAIN]
        auxiliary, = [w for w in visible(self.desktop, self.pid) if w["hwnd"] != main["hwnd"]]
        self.handles[other] = auxiliary["hwnd"]
        areas = multi.monitor_work_areas(user)
        self.result["workAreas"] = areas
        left, top, right, bottom = max(areas, key=lambda area: area[2] - area[0])
        width = min(1220, (right - left - 48) // 2)
        height = min(920, bottom - top - 112)
        check(width >= 720 and height >= 520, ("two unobscured workspaces required", areas))
        for key, x, y in ((MAIN, left + 16, top + 24), (other, right - width - 16, top + 80)):
            hwnd = self.hwnd(key)
            check(user.SetWindowPos(hwnd, None, x, y, width, height, 0x14), "position private window")
            check(user.GetDpiForWindow(hwnd) == 96, "this physical pixel fixture requires 100% DPI")
            wait("native placement", lambda: bounds(hwnd) == [x, y, width, height])
        self.tab(MAIN, ATTACHED)
        self.tab(other, multi.PANEL)
        rows = self.snapshot("initial")
        check(rows[MAIN]["top_tabs"] == [ATTACHED, SCRIPT], rows)
        check(all(ownership(rows)[p][0] == other for p in (multi.PANEL, multi.OTHER)), rows)
        return other

    def snapshot(self, name):
        rows = multi.windows(self.send)
        current = ownership(rows)
        state = self.steps.setdefault(name, {})
        state.update(windows=rows, owners=current, native=visible(self.desktop, self.pid),
                     focus=thread_state(self.hwnd(MAIN)))
        write(self.out / "result.json", self.result)
        write(self.out / (name + "-tree.json"), self.send("ui.tree"))
        disk = multi.snapshot(self.out)
        write(self.out / (name + "-disk.json"), disk)
        saved = {MAIN: disk["main"], **{w["key"]: w["layout"] for w in disk["windows"]}}
        check(multi.groups(disk) == current and set(saved) == set(rows), (name, current, saved))
        for key, layout in saved.items():
            check(top_pages(layout, key) == rows[key]["top_tabs"], (name, key, rows[key]))
        print(name, {k: row["top_tabs"] for k, row in rows.items()}, flush=True)
        return rows

    def node(self, key, *ids):
        matches = {widget(i) for i in ids}
        return wait(str(ids), lambda: next((n for n in self.send("ui.tree") if n["window"] == key
                    and n["visible"] and n["interactive"] and int(n["id"]) in matches), None), 12)

    def tab(self, key, page):
        return self.node(key, "shell.attach." + page, "float.tab." + page, "tab." + page)

    def caption(self, key):
        return self.node(key, "shell.window.move" if key == MAIN else "float.window.move")

    def hint(self, key, copy):
        node = ui_node(self.send, key, "workspace.drag.hint")
        check(node["window"] == key and node["kind"] == "status" and bool(node["label"])
              and node["label"].startswith("+") == copy, ("wrong drag intent", key, node))
        return node

    def no_preview(self):
        ids = {widget("workspace.drag.detach"), widget("workspace.drag.hint")}
        wait("drag overlays dismissed", lambda: not any(n["visible"] and int(n["id"]) in ids
                                                        for n in self.send("ui.tree")))

    def mouse(self, hwnd, message, xy, flags=0, pause=.09):
        value = packed(hwnd, xy)
        check(user.PostMessageW(hwnd, message, wt.WPARAM(flags), wt.LPARAM(value)), ("pointer", message, xy))
        self.events.append(dict(time=time.monotonic(), hwnd=hwnd.value, message=message, screen=xy,
                                buttons=flags, lParam=value))
        if pause:
            time.sleep(pause)

    def key(self, hwnd, vk, down):
        code = (user.MapVirtualKeyW(vk, 0) << 16) | 1
        if 0x25 <= vk <= 0x28:
            code |= 0x01000000  # Extended arrow cluster, not a numeric keypad key.
        if not down:
            code |= 0xc0000000
        message = 0x100 if down else 0x101
        check(user.PostMessageW(hwnd, message, wt.WPARAM(vk), wt.LPARAM(code)), ("keyboard", vk, down))
        self.events.append(dict(time=time.monotonic(), hwnd=hwnd.value, message=message, key=vk))

    def click(self, node, fraction=.33, button="left"):
        key = node["window"]
        multi.focus(self.handles[key], self.pid)
        hwnd = self.hwnd(key)
        xy = screen(hwnd, point(node, fraction))
        down, up, flag = {"left": (DOWN, UP, 1), "middle": (0x207, 0x208, 16),
                          "right": (0x204, 0x205, 2)}[button]
        self.mouse(hwnd, MOVE, xy)
        self.mouse(hwnd, down, xy, flag)
        self.mouse(hwnd, up, xy)

    def open_keyboard_menu(self, page):
        hwnd = self.hwnd(MAIN)
        self.click(self.tab(MAIN, page))
        # Keep Shift down in the private queue as well as sending its edge.
        # GLFW explicitly repairs unpaired Shift edges after polling messages.
        own = kernel.GetCurrentThreadId()
        tid = user.GetWindowThreadProcessId(hwnd, None)
        check(user.AttachThreadInput(own, tid, True), "attach private Shift state")
        try:
            original = (ct.c_ubyte * 256)()
            check(user.GetKeyboardState(original), "read keyboard state")
            keys = type(original).from_buffer_copy(original)
            keys[0x10] = keys[0xa0] = 0x80
            try:
                check(user.SetKeyboardState(keys), "hold private Shift")
                self.key(hwnd, 0x10, True)
                self.key(hwnd, 0x79, True)  # Shift+F10
                time.sleep(.12)
            finally:
                self.key(hwnd, 0x79, False)
                self.key(hwnd, 0x10, False)
                check(user.SetKeyboardState(original), "restore private Shift state")
        finally:
            check(user.AttachThreadInput(own, tid, False), "detach private Shift state")

    def keyboard_menu(self, page):
        hwnd = self.hwnd(MAIN)
        before = structure(multi.windows(self.send))
        menu = self.result["keyboardMenu"] = []

        def press(expected, vk):
            item = self.node(MAIN, expected)
            check(item["panel"] == page and item["focused"], ("wrong keyboard menu owner", item))
            menu.append(item)
            self.key(hwnd, vk, True)
            self.key(hwnd, vk, False)
            time.sleep(.1)

        self.open_keyboard_menu(page)
        press("workspace.list.move", 0x27)
        press("workspace.destination.new", 0x08)
        press("workspace.list.move", ESC)
        check(not any(n["visible"] and n["kind"] == "menu-item" for n in self.send("ui.tree")),
              "Escape left a workspace popup open")
        check(structure(multi.windows(self.send)) == before, "cancelled keyboard navigation changed a view")

        self.open_keyboard_menu(page)
        press("workspace.list.move", 0x0d)
        press("workspace.destination.new", 0x28)  # Down to the main window's strip.
        press("workspace.destination.top:main", 0x0d)
        press("workspace.before." + ATTACHED, 0x0d)
        rows = self.snapshot("keyboard-submit")
        check(rows[MAIN]["active"] == page and rows[MAIN]["top_tabs"] == [page, ATTACHED, SCRIPT]
              and ownership(rows)[page] == (MAIN, "top:main"), ("Enter missed its selected slot", rows))
        check(not any(n["visible"] and n["kind"] == "menu-item" for n in self.send("ui.tree")),
              "Enter left a workspace popup open")
        rows = self.drag("keyboard-return", self.tab(MAIN, page), self.tab(MAIN, SCRIPT), preview=True)
        check(structure(rows) == before, ("return drag did not restore pre-menu positions", rows))

    def inactive_copy(self, other, clone):
        # On a non-input desktop user32 does not synthesize mouse activation or
        # update the hardware queue. Share only our private Editor's queue and
        # hold Ctrl there before activation. Do not dispatch a Ctrl key-down to
        # the source. This exercises the dequeued button edge, not a latched key.
        source = self.hwnd(other)
        target = self.hwnd(MAIN)
        multi.focus(target.value, self.pid)
        start = screen(source, point(self.tab(other, clone)))
        end = screen(target, point(self.tab(MAIN, ATTACHED), .25))
        before = multi.windows(self.send)
        observation = self.steps["inactive-copy"] = dict(before=thread_state(source))
        check(observation["before"]["focus"] == target.value, observation)
        own = kernel.GetCurrentThreadId()
        tid = user.GetWindowThreadProcessId(source, None)
        check(user.AttachThreadInput(own, tid, True), "attach private event queue")
        try:
            original = (ct.c_ubyte * 256)()
            check(user.GetKeyboardState(original), "read private key state")
            keys = type(original).from_buffer_copy(original)
            try:
                keys[CTRL] = keys[0xa2] = 0x80
                check(user.SetKeyboardState(keys), "hold Ctrl before activation")
                user.SetActiveWindow(source)
                user.SetFocus(source)
                observation["activated"] = thread_state(source)
                check(observation["activated"]["focus"] == source.value, observation)
                # The desktop has no hardware report. Send the complete burst
                # before a later frame can correctly cancel an unpaired down.
                keys[1] = 0x80
                check(user.SetKeyboardState(keys), "mark private left button edge")
                self.mouse(source, MOVE, start, 8, 0)
                self.mouse(source, DOWN, start, 9, 0)
                self.mouse(source, MOVE, end, 9, 0)
                self.mouse(source, UP, end, 8, .15)
            finally:
                check(user.SetKeyboardState(original), "restore private key state")
        finally:
            check(user.AttachThreadInput(own, tid, False), "detach private event queue")
        rows = self.snapshot("inactive-copy")
        created, = ownership(rows).keys() - ownership(before).keys()
        expected = list(before[MAIN]["top_tabs"])
        expected.insert(expected.index(ATTACHED), created)
        check(created.startswith("docview#") and rows[MAIN]["active"] == created
              and rows[MAIN]["top_tabs"] == expected and rows[other]["top_tabs"] == before[other]["top_tabs"],
              (created, rows))
        self.click(self.tab(MAIN, created), button="middle")
        wait("middle close copied view", lambda: created not in ownership(multi.windows(self.send)))
        check(structure(self.snapshot("middle-close")) == structure(before), "middle click changed other pages")

    def maximized_copy(self, page):
        main = self.hwnd(MAIN)
        multi.focus(main.value, self.pid)
        original = bounds(main)
        before = multi.windows(self.send)
        check(user.ShowWindowAsync(main, 3), "maximize private main window")
        try:
            wait("maximized", lambda: user.IsZoomed(main) and multi.windows(self.send)[MAIN]["w"] > original[2])
            start = screen(main, point(self.tab(MAIN, page)))
            self.no_preview()
            self.mouse(main, MOVE, start)
            self.key(main, CTRL, True)
            self.mouse(main, DOWN, start, 9)
            end = start
            try:
                self.mouse(main, MOVE, (start[0] + 12, start[1]), 9)
                marker = ui_node(self.send, MAIN, "workspace.drag.detach")
                check(marker["window"] == MAIN and marker["kind"] == "drop-target", marker)
                x, y, w, h = marker["rect"]
                end = screen(main, (round(x + w / 2), round(y + h / 2)))
                check(user.WindowFromPoint(wt.POINT(*end)) == main.value, ("obscured new-window target", end))
                self.mouse(main, MOVE, end, 9)
                self.steps["maximized"] = dict(marker=marker, hint=self.hint(MAIN, True), bounds=bounds(main))
                check(structure(multi.windows(self.send)) == structure(before), "created a view before release")
                self.capture("maximized-target", MAIN, page)
            finally:
                self.mouse(main, UP, end, 8)
                self.key(main, CTRL, False)
            wait("Ctrl+drag new window", lambda: len(multi.windows(self.send)) == len(before) + 1, 20)
            self.no_preview()
            rows = self.snapshot("maximized")
            key, = rows.keys() - before.keys()
            clone, = ownership(rows).keys() - ownership(before).keys()
            check(clone.startswith("docview#") and rows[key]["active"] == clone and user.IsZoomed(main)
                  and rows[MAIN]["top_tabs"] == before[MAIN]["top_tabs"], (key, clone, rows))
            hwnd, = [w["hwnd"] for w in visible(self.desktop, self.pid) if w["hwnd"] not in self.handles.values()]
            check(user.PostMessageW(multi.checked_window(hwnd, self.pid), 0x10, 0, 0), "close new view window")
            wait("new view window closed", lambda: structure(multi.windows(self.send)) == structure(before))
        finally:
            check(user.ShowWindowAsync(main, 9), "restore private main window")
            wait("native normal bounds", lambda: not user.IsZoomed(main) and bounds(main) == original)

    def capture(self, name, key, panel):
        path = self.out / "host" / (name + ".ppm")
        if key == MAIN:
            self.send("capture.screen", path=path.as_posix())
        else:
            self.send("capture.float", panel=panel, path=path.as_posix())
        return wait("capture " + name, lambda: ppm(path), 20)

    def drag(self, name, start_node, destination, *, ctrl=False, change_ctrl=False, escape=False,
             fraction=.25, burst=False, preview=False, client=None, no_target=False, group=False):
        source, target = start_node["window"], destination["window"]
        multi.focus(self.handles[source], self.pid)
        hwnd, dest = self.hwnd(source), self.hwnd(target)
        start = screen(hwnd, point(start_node))
        finish = screen(dest, client if client is not None else point(destination, fraction))
        for handle, xy in ((hwnd, start), (dest, finish)):
            check(user.WindowFromPoint(wt.POINT(*xy)) == handle.value, ("obscured landing", name, xy))
        before = multi.windows(self.send)
        original = bounds(hwnd)
        observation = self.steps[name] = dict(source=start_node, destination=destination, events=[],
                                               fromScreen=start, toScreen=finish, original=original)
        self.mouse(hwnd, MOVE, start)
        active = before[target]["active"]
        if preview or group:
            baseline = self.capture(name + "-before", target, active)
        if ctrl:
            self.key(hwnd, CTRL, True)
        modifier = 8 if ctrl else 0
        pause = 0 if burst else .11
        with move_events(hwnd, self.pid, observation["events"]):
            self.mouse(hwnd, DOWN, start, 1 | modifier, pause)
            try:
                if not burst:
                    observation["pressed"] = thread_state(hwnd)
                    check(observation["pressed"]["capture"] == hwnd.value, (name, observation))
                if change_ctrl:
                    self.key(hwnd, CTRL, not ctrl)
                    modifier ^= 8
                self.mouse(hwnd, MOVE, (start[0] + 12, start[1]), 1 | modifier, pause)
                self.mouse(hwnd, MOVE, finish, 1 | modifier, pause)
                if not burst:
                    observation["held"] = thread_state(hwnd)
                    check(not observation["held"]["move"] and bounds(hwnd) == original, (name, observation))
                    check(structure(multi.windows(self.send)) == structure(before), ("committed before up", name))
                    if no_target:
                        observation["detach"] = ui_node(self.send, source, "workspace.drag.detach")
                        check(not any(n["visible"] and int(n["id"]) == widget("workspace.drag.hint")
                                      for n in self.send("ui.tree")), ("invalid seam advertised", name))
                    elif not group:
                        rejected = name == "singleton"
                        observation["hint"] = self.hint(source if rejected else target, ctrl and not rejected)
                if preview or group:
                    image = self.capture(name + "-held", target, active)
                    if client is not None:
                        observation["preview"] = pane_changes(baseline, image, right=client[0] > image[0] * .75)
                    else:
                        observation["preview"] = strip_changes(destination, baseline, image, fraction)
                if escape:
                    self.key(hwnd, ESC, True)
                    time.sleep(.1)
                    self.key(hwnd, ESC, False)
            finally:
                self.mouse(hwnd, UP, finish, modifier, .2)
                if modifier:
                    self.key(hwnd, CTRL, False)
        check(not observation["events"] and bounds(hwnd) == original, ("tab moved its window", name, observation))
        self.no_preview()
        observation["released"] = thread_state(hwnd)
        check(not observation["released"]["capture"], ("stale capture", name))
        rows = self.snapshot(name)
        if escape or no_target:
            check(structure(rows) == structure(before), ("cancelled drop changed pages", name))
        elif not ctrl:
            check(ownership(rows).keys() == ownership(before).keys(), ("move lost or duplicated a view", name))
        return rows

    def split_selected(self, other):
        """Split the active document out of a real compact two-tab window."""
        gold, chrome = multi.OTHER, multi.PANEL
        rect = wt.RECT()
        check(user.GetClientRect(self.hwnd(other), ct.byref(rect)), "secondary client")
        middle = (rect.right // 2, rect.bottom // 2)
        rows = self.drag("compact-pair", self.tab(MAIN, chrome), self.tab(other, gold), client=middle, group=True)
        group, = rows[other]["groups"]
        check(group["pages"] == [gold, chrome] and group["active"] == chrome and not rows[other]["top_tabs"],
              ("inactive split fixture", rows[other]))
        tab = self.tab(other, chrome)
        rows = self.drag("split-active", tab, tab, client=(round(.9 * rect.right), middle[1]), group=True)
        left, right = rows[other]["groups"]
        check(left["pages"] == [gold] and right["pages"] == [chrome] and left["id"] == group["id"],
              ("wrong split ownership", rows[other]))
        lhs, rhs = [self.tab(other, page) for page in (gold, chrome)]
        check(point(lhs)[0] < middle[0] <= point(rhs)[0] and point(lhs)[1] == point(rhs)[1],
              ("split not visible on opposite sides of the window", lhs, rhs))
        self.capture("split-active", other, chrome)
        rows = self.drag("split-to-main", rhs, self.tab(MAIN, SCRIPT), preview=True)
        check(rows[MAIN]["top_tabs"] == [ATTACHED, chrome, SCRIPT] and rows[other]["groups"] == [left],
              ("moving one split pane lost its sibling", rows))

    def narrow_strip(self, active):
        """A lone visible tab in the middle of the order has no resolvable peer."""
        hwnd = self.hwnd(MAIN)
        self.click(self.tab(MAIN, active))
        before = multi.windows(self.send)[MAIN]
        top = before["top_tabs"]
        check(top[1:-1] == [active], ("both hidden neighbours required", top))
        # Derive the available chrome width from the actual, localized strip.
        first = self.tab(MAIN, top[0])["rect"]
        last = self.tab(MAIN, top[-1])["rect"]
        narrowed = before["w"] - round(last[0] + last[2] - first[0]) - round(self.caption(MAIN)["rect"][2])
        narrowed += round(self.tab(MAIN, active)["rect"][2]) + 96

        def resize(width):
            check(user.SetWindowPos(hwnd, None, 0, 0, width, before["h"], 0x16), "resize main strip")
            wait("layout sees resize", lambda: multi.windows(self.send)[MAIN]["w"] == width)

        try:
            resize(narrowed)
            tree = self.send("ui.tree")
            tags = {n["panel"]: n for n in tree if n["window"] == MAIN and n["kind"] == "attach-tag"
                    and n["panel"] in top}
            check([tags[p]["value"] for p in top] == ["overflow", "attached", "overflow"], tags)
            self.capture("overflow-one", MAIN, active)
            rows = self.drag("overflow-one", tags[active], self.caption(MAIN), no_target=True)
            check(rows[MAIN]["active"] == active and rows[MAIN]["top_tabs"] == top, rows[MAIN])
        finally:
            resize(before["w"])
        self.tab(MAIN, top[0])
        self.tab(MAIN, top[-1])

    def workspace_controls(self):
        self.click(self.tab(MAIN, MAIN), button="right")
        self.node(MAIN, "workspace.list.tools")
        rows = [n for n in self.send("ui.tree") if n["visible"] and n["kind"] == "menu-item"]
        self.result["workspaceMenu"] = rows
        expected = ("list.tools", "new-window", "list.merge", "restore", "exit")
        check({int(n["id"]) for n in rows} == {widget("workspace." + key) for key in expected}
              and all(n["window"] == MAIN and n["panel"] == MAIN for n in rows), rows)
        self.key(self.hwnd(MAIN), ESC, True)
        self.key(self.hwnd(MAIN), ESC, False)
        wait("dismiss workspace menu", lambda: not any(n["visible"] and n["kind"] == "menu-item"
                                                       for n in self.send("ui.tree")))
        self.click(self.tab(MAIN, MAIN))
        before = multi.windows(self.send)
        group_id = ownership(before)["hierarchy"][1]

        def pages(windows):
            return next(g["pages"] for g in windows[MAIN]["groups"] if g["id"] == group_id)

        expected = pages(before).copy()
        expected.remove("hierarchy")
        expected.insert(expected.index("levels") + 1, "hierarchy")
        rows = self.drag("reorder-group", self.tab(MAIN, "hierarchy"), self.tab(MAIN, "levels"), fraction=.77, group=True)
        check(pages(rows) == expected, ("wrong internal tab gap", pages(rows), expected))
        rows = self.drag("restore-group", self.tab(MAIN, "hierarchy"), self.tab(MAIN, "levels"), group=True)
        check(structure(rows) == structure(before), ("reorder changed other groups", rows))

    def caption_drop(self, source, anchor, mode):
        """Only a queued up over a visible, current seam may merge the window."""
        name = "caption-" + mode
        node = self.caption(source)
        dst = self.tab(MAIN, anchor)
        hwnd = self.hwnd(source)
        multi.focus(self.handles[source], self.pid)
        start = screen(hwnd, point(node, .5))
        finish = screen(self.hwnd(MAIN), point(dst, .25))
        original = bounds(hwnd)
        before = multi.windows(self.send)
        observation = self.steps[name] = dict(source=node, destination=dst, original=original,
                                               fromScreen=start, toScreen=finish, events=[])

        def hints():
            return drag_hints(self.desktop, self.pid)

        with move_events(hwnd, self.pid, observation["events"]):
            self.mouse(hwnd, MOVE, start)
            self.mouse(hwnd, DOWN, start, 1)
            released = False
            try:
                self.mouse(hwnd, MOVE, finish, 1)
                hint, = wait("native insertion and caption preview", hints, 3)
                observation.update(held=thread_state(hwnd), moved=bounds(hwnd), hint=hint)
                check((hint["style"] & 0x08000080) == 0x08000080 and re.findall(r"\d+", hint["label"]) == ["3", "1"],
                      ("activating hint or wrong document and tool counts", hint))
                check(observation["held"]["capture"] == observation["held"]["focus"] == hwnd.value,
                      ("preview stole capture or focus", observation))
                check(observation["moved"][:2] == [original[i] + finish[i] - start[i] for i in range(2)],
                      ("caption did not track the message point", observation))
                x, y, width, height = hint["rect"]
                seam = screen(self.hwnd(MAIN), (round(dst["hitRect"][0]), 0))
                check(x <= seam[0] <= x + width and y <= finish[1] < y + height, ("misplaced hint", observation))
                if mode == "escape":
                    self.key(hwnd, ESC, True)
                    self.key(hwnd, ESC, False)
                elif mode == "focus-loss":
                    multi.focus(self.handles[MAIN], self.pid)
                elif mode == "sent-up":
                    # A synchronous repair message is not a release taken from
                    # the queue. It must withdraw the preview without merging.
                    check(user.SendMessageTimeoutW(hwnd, UP, 0, wt.LPARAM(packed(hwnd, finish)),
                                                   0x02, 2000, None), "sent repair release")
                    released = True
                else:
                    if mode == "away":
                        finish = (start[0] - 24, start[1] + 12)
                        self.mouse(hwnd, MOVE, finish, 1)
                        wait("hint withdrawn after leaving destination", lambda: not hints())
                    self.mouse(hwnd, UP, finish)
                    released = True
                wait("caption preview retired", lambda: not hints(), 3)
            finally:
                if not released and user.IsWindow(hwnd):
                    self.mouse(hwnd, UP, finish)
        time.sleep(.2)
        rows = self.snapshot(name)
        check([e["event"] for e in observation["events"]] == [10, 11], observation)
        if mode == "merge":
            check(set(rows) == {MAIN} and not user.IsWindowVisible(hwnd), ("source not retired", rows))
            check(ownership(rows).keys() == ownership(before).keys(), ("merge changed page count", rows))
        else:
            check(structure(before) == structure(rows), ("unexpected merge", name, rows))
            expected = [original[0] - 24, original[1] + 12, *original[2:]] if mode == "away" else original
            check(bounds(hwnd) == expected, ("cancel or move geometry", name, bounds(hwnd), expected))
        return rows

    def check_shared_edit(self, clone):
        original = self.send("material.get", path=CHROME, source="draft")["metallic"]
        slider = ui_node(self.send, multi.PANEL, SLIDER)
        hwnd = self.hwnd(MAIN)
        multi.focus(self.handles[MAIN], self.pid)
        start, end = (screen(hwnd, point(slider, f)) for f in (.20, .34))
        self.mouse(hwnd, MOVE, start)
        self.mouse(hwnd, DOWN, start, 1)
        self.mouse(hwnd, MOVE, end, 1)
        self.mouse(hwnd, UP, end)
        changed = self.send("material.get", path=CHROME, source="draft")["metallic"]
        check(0 < changed < original, ("unchanged metallic field", original, changed))
        pages = [multi.PANEL, clone]
        self.result["sharedDraft"] = multi.values(self.send, pages, changed, True)
        self.click(ui_node(self.send, clone, "material.undo"), .5)
        self.result["sharedUndo"] = multi.values(self.send, pages, original, False)

    def search_copy(self, other, browser):
        original = ui_node(self.send, "content_browser", "browser.search")
        field = browser + ".browser.search"
        copied = ui_node(self.send, browser, field)
        check(copied["window"] == other and original["window"] == MAIN, (original, copied))
        self.click(copied, .5)
        query = Path(CHROME).stem
        hwnd = self.hwnd(other)
        for character in query:
            check(user.PostMessageW(hwnd, 0x102, ord(character), 1), "WM_CHAR")
        wait("search private tool instance", lambda: ui_node(self.send, browser, field)["value"] == query)
        self.key(hwnd, 0x0d, True)
        self.key(hwnd, 0x0d, False)
        wait("commit search", lambda: not ui_node(self.send, browser, field)["focused"])
        controls = [ui_node(self.send, "content_browser", "browser.search"), ui_node(self.send, browser, field)]
        self.result["browserFields"] = controls
        check([n["value"] for n in controls] == [original["value"], query], controls)

    def exercise(self):
        other = self.setup()
        gold, chrome = multi.OTHER, multi.PANEL
        # Verify the exact gap, the page left in the secondary window and the
        # absence of any internal-dock mutation after dropping on the strip.
        initial = self.steps["initial"]["windows"]
        self.drag("escape", self.tab(other, chrome), self.tab(MAIN, SCRIPT), escape=True, preview=True)
        rows = self.drag("to-main", self.tab(other, chrome), self.tab(MAIN, SCRIPT), preview=True)
        check(rows[MAIN]["top_tabs"] == [ATTACHED, chrome, SCRIPT], rows)
        check(rows[MAIN]["groups"] == initial[MAIN]["groups"], rows[MAIN])
        check([p for p, loc in ownership(rows).items() if loc[0] == other] == [gold], rows[other])
        self.split_selected(other)
        self.narrow_strip(chrome)
        self.click(self.tab(MAIN, chrome), button="right")
        check(not any(n["visible"] and n["kind"] == "menu-item" for n in self.send("ui.tree")),
              "plain document unexpectedly opened a menu")
        self.keyboard_menu(chrome)
        rows = self.drag("slide", self.tab(MAIN, ATTACHED), self.caption(MAIN), fraction=.7)
        check(rows[MAIN]["top_tabs"] == [chrome, SCRIPT, ATTACHED], rows[MAIN])
        rows = self.drag("burst", self.tab(MAIN, ATTACHED), self.tab(MAIN, SCRIPT), burst=True)
        check(rows[MAIN]["top_tabs"] == [chrome, ATTACHED, SCRIPT], rows[MAIN])
        self.click(self.tab(MAIN, chrome))
        self.maximized_copy(chrome)
        self.drag("copy-cancel", self.tab(MAIN, chrome), self.caption(other), ctrl=True, escape=True)
        before = multi.windows(self.send)
        rows = self.drag("copy", self.tab(MAIN, chrome), self.caption(other), ctrl=True, change_ctrl=True)
        clone, = ownership(rows).keys() - ownership(before).keys()
        check(clone.startswith("docview#") and ownership(rows)[clone] == (other, "top:" + other)
              and ownership(rows)[chrome] == (MAIN, "top:main"), (clone, rows))
        check(rows[MAIN]["top_tabs"] == before[MAIN]["top_tabs"] and rows[other]["active"] == clone, rows)
        self.check_shared_edit(clone)
        self.inactive_copy(other, clone)
        # Ctrl pressed after the mouse edge must not change a move into a copy.
        expected = list(rows[other]["top_tabs"])
        expected.insert(expected.index(clone), SCRIPT)
        rows = self.drag("to-secondary", self.tab(MAIN, SCRIPT), self.tab(other, clone),
                         change_ctrl=True, preview=True)
        check(rows[other]["top_tabs"] == expected and rows[MAIN]["top_tabs"] == [chrome, ATTACHED],
              ("wrong secondary order", rows))
        self.workspace_controls()
        before = multi.windows(self.send)
        self.click(self.tab(MAIN, "content_browser"), button="right")
        self.node(MAIN, "workspace.list.target")
        menu = [n for n in self.send("ui.tree") if n["kind"] == "menu-item" and n["visible"]]
        check([int(n["id"]) for n in menu] == [widget("workspace.list.target")], menu)
        self.key(self.hwnd(MAIN), ESC, True)
        self.key(self.hwnd(MAIN), ESC, False)
        wait("dismiss browser menu", lambda: not any(n["kind"] == "menu-item" and n["visible"]
                                                      for n in self.send("ui.tree")))
        rows = self.drag("singleton", self.tab(MAIN, "levels"), self.caption(other), ctrl=True)
        check(structure(rows) == structure(before), ("singleton was copied or moved", rows))
        rows = self.drag("tool-copy", self.tab(MAIN, "content_browser"), self.caption(other), ctrl=True)
        browser, = ownership(rows).keys() - ownership(before).keys()
        check(browser.startswith("content_browser#") and ownership(rows)[browser][0] == other
              and browser not in rows[other]["top_tabs"] and ownership(rows)["content_browser"][0] == MAIN, rows)
        self.search_copy(other, browser)
        self.click(self.tab(MAIN, chrome))
        for mode in ("escape", "focus-loss", "sent-up", "away"):
            self.caption_drop(other, ATTACHED, mode)
        rows = self.caption_drop(other, ATTACHED, "merge")
        top = rows[MAIN]["top_tabs"]
        check(top[0] == chrome and top[-1] == ATTACHED and set(top[1:-1]) == {gold, SCRIPT, clone}
              and top.index(SCRIPT) < top.index(clone), ("whole-window insertion", top))
        check(browser not in top and "content_browser" not in top, ("tools on document strip", top))
        return structure(rows)


def pane_changes(plain, preview, right):
    width, height, baseline = plain
    check(preview[:2] == (width, height), "preview resized target")
    # Sample away from the title, the central detach icon and the divider.
    counts = [0, 0]
    samples = [0, 0]
    for y in range(height // 6, height * 5 // 6, 8):
        for side, start in enumerate((width // 10, width * 6 // 10)):
            for x in range(start, start + width * 3 // 10, 8):
                i = (y * width + x) * 3
                samples[side] += 1
                if max(abs(baseline[k] - preview[2][k]) for k in range(i, i + 3)) > 15:
                    counts[side] += 1
    left, rhs = [n / total for n, total in zip(counts, samples)]
    check(rhs > .5 and (left < .1 if right else left > .5), ("wrong dock preview", left, rhs))
    return [left, rhs]


def strip_changes(destination, plain, preview, fraction):
    width, height, baseline = plain
    check(preview[:2] == (width, height), "preview resized destination")
    x, y, w, h = destination["rect"]
    if fraction >= .5:
        x += w
    columns = []
    # Changes to text, the adjacent tab or the hint below are insufficient.
    for column in range(max(0, round(x) - 4), min(width, round(x) + 5)):
        changed = 0
        for row in range(max(0, int(y)), min(height, int(y + h))):
            offset = 3 * (row * width + column)
            if max(abs(baseline[i] - preview[2][i]) for i in range(offset, offset + 3)) > 18:
                changed += 1
        if changed >= h * .5:
            columns.append(column)
    check(columns, ("no insertion preview on destination", destination))
    return columns


def verify_images(records):
    # A close may release its material texture while an earlier window's
    # draw list still refers to it. A later clean frame would hide this.
    for run in records:
        log = Path(run["log"])
        failures = [line for line in log.read_text("utf-8", errors="replace").splitlines()
                    if "[wui-img] unresolved image" in line]
        check(not failures, ("unresolved image in a submitted frame", log, failures[:5]))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--build", type=Path)
    source.add_argument("--staged-host", type=Path)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--config", choices=("Debug", "Release"), default="Release")
    parser.add_argument("--backend", choices=("opengl", "vulkan"), default="opengl")
    parser.add_argument("--validate-vulkan", action="store_true")
    parser.add_argument("--lang", default="en")
    args = parser.parse_args()
    args.width, args.height = 1200, 860
    check(not args.validate_vulkan or args.backend == "vulkan", "--validate-vulkan requires Vulkan")
    out = args.out.resolve()
    check(ROOT / "build" in out.parents, "use a new directory under build/")
    out.mkdir(parents=True, exist_ok=False)
    if args.build:
        exe = stage(args.build.resolve(), out, args.config)
    else:
        exe = out / "host/Editor.exe"
        (exe.parent / "bin").mkdir(parents=True)
        for file in multi.BINARIES:
            src = args.staged_host.resolve() / file
            shutil.copy2(src, exe.parent / file)
            check(multi.digest(src) == multi.digest(exe.parent / file), file)
    project = project_copy(out)
    manifest = project / "project.we.yaml"
    text, count = re.subn(r"(?m)^renderer:.*", "renderer: " + args.backend, manifest.read_text("utf-8"))
    check(count == 1, "renderer setting")
    manifest.write_text(text, "utf-8")
    before = multi.checkout_state()
    assets = {name: multi.digest(project / "assets" / name) for name in (CHROME, GOLD)}
    result = dict(first={}, restart={}, assets=assets, project=str(project),
                  binaryHashes={name: multi.digest(exe.parent / name) for name in multi.BINARIES})
    try:
        with private_desktop() as (desk, desktop):
            with multi.editor(exe, project, out, desk, result["first"], args, "first") as send:
                expected = Gestures(send, desktop, out, result).exercise()
            with multi.editor(exe, project, out, desk, result["restart"], args, "restart") as send:
                resumed = multi.windows(send)
                result["resumed"] = resumed
                check(structure(resumed) == expected, ("restart lost merged pages", resumed, expected))
                check(ownership(resumed) == multi.groups(multi.snapshot(out)), "persisted ownership changed")
                check(len(visible(desktop, result["restart"]["pid"])) == 1, "retired HWND reopened")
        verify_images((result["first"], result["restart"]))
        check(all(multi.digest(project / "assets" / path) == digest for path, digest in assets.items()),
              "dragging changed source materials")
        result["passed"] = True
        print("PASS native workspace tab and caption gestures", flush=True)
    finally:
        write(out / "result.json", result)
        check(multi.checkout_state() == before, "checkout settings changed")


if __name__ == "__main__":
    main()
