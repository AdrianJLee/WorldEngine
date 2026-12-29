"""Stage matching Editor, Server and Runtime binaries and exercise four native network workflows.

python -B tests/Network/EditorSafetySuite.py --build build/x64-Release --out build/network-safety
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys


CASES = ("EditorTemplates", "EditorRules", "EditorPublish", "EditorTrace")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--config", choices=("Debug", "Release"), default="Release")
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--case", choices=CASES, action="append")
    args = parser.parse_args()
    output = args.out.resolve()
    output.mkdir(parents=True, exist_ok=False)
    build = args.build.resolve()
    staged = output / "hosts"
    config = args.config
    for name, programs in (("Editor", ["Editor.exe"]), ("Runtime", ["Runtime.exe"]),
                           ("Server", ["WorldServer.exe", "Game.source", "Game.requested", "bin/Game.dll"])):
        for program in ["WorldRuntime.dll", *programs]:
            path = Path(name) / config / program
            dest = staged / path
            dest.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(build / path, dest)
        if name != "Server":
            target = staged / name / config / "bin"
            target.mkdir()
            shutil.copy2(build / "Server" / config / "bin/Game.dll", target)
    env = {k: v for k, v in os.environ.items() if not k.upper().startswith("WLD_")}
    env.update(WLD_HEADLESS="1", WLD_MCP_AUTO_LAUNCH="0", WLD_WINDOW_HIDDEN="1")
    failures = []
    for case in args.case or CASES:
        script = Path(__file__).resolve().with_name(case + ".py")
        command = [sys.executable, "-B", "-X", "utf8", str(script), "--editor",
                   str(staged / "Editor" / config / "Editor.exe"), "--artifacts", str(output)]
        with (output / (case + ".log")).open("wb") as log:
            result = subprocess.run(command, cwd=staged, env=env, creationflags=subprocess.CREATE_NO_WINDOW,
                                    stdout=log, stderr=subprocess.STDOUT)
        print(case, "exit", result.returncode, flush=True)
        if result.returncode:
            failures.append(case)
    if failures:
        raise SystemExit("Failed: " + ", ".join(failures))


if __name__ == "__main__":
    main()
