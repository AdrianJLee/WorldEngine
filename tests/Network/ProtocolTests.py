"""Project compiler checks against the real NetworkCoop schema and level."""
import json
from pathlib import Path
import shutil
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/network"))
from CompileProtocol import generate, OUTPUT, PANEL


def verify(condition):
    if not condition:
        raise RuntimeError("Protocol invariant failed")


def check_rejection(target, message, check=False):
    output = target / OUTPUT
    before = output.read_bytes()
    try:
        generate(target, check=check)
    except ValueError as exc:
        verify(message in str(exc))
    else:
        raise RuntimeError(f"Expected rejection: {message}")
    verify(output.read_bytes() == before)


with tempfile.TemporaryDirectory(prefix="net-schema-") as scratch:
    project = Path(scratch)
    scripts = project / "assets/scripts/levels"
    scripts.mkdir(parents=True)
    (project / "src").mkdir()
    example = ROOT / "templates/project-example"
    shutil.copyfile(example / "project.we.yaml", project / "project.we.yaml")
    script = scripts / "NetworkCoop.luau"
    original = (example / "assets/scripts/levels" / script.name).read_text(encoding="utf-8-sig")
    original = "\n".join(line for line in original.splitlines() if not line.startswith("assert(Net:Define("))
    panel = json.loads((ROOT / "templates/network/native" / PANEL).read_text(encoding="utf-8-sig"))
    first, second = panel["rules"][:2]
    panel["rules"] = panel["rules"][2:]
    (project / PANEL).write_text(json.dumps(panel), encoding="utf-8")
    source = project / "src/Vault.cpp"
    header, luau = project / "src/Generated/Rules.h", project / "assets/scripts/lib/Rules.luau"
    src = ('/*\n// @net 4101 invalid\n*/\nauto raw = R"x(\n// @net 4102 invalid\n)x";\n'
           '// @net 4101 request Vault.Action 16 reliable\n')
    source.write_text(src, encoding="utf-8")
    script.write_text('--[=[\n-- @net 4101 invalid\n]=]\n-- @net 4102 event Vault.Result 64 reliable\n' + original,
                      encoding="utf-8")
    verify(generate(project, header=header, luau=luau) == 4)
    verify(generate(project, check=True, header=header, luau=luau) == 4)
    verify("Id = 4101;" in header.read_text() and '["Vault.State"] = 4103' in luau.read_text())
    verify(json.loads((project / OUTPUT).read_bytes())["rules"] == [first, second])
    for line, failure in [("4103 field Other 1 reliable", "network.protocol.json"),
                          ("100 field Vault.Result 1 reliable", "NetworkCoop.luau:4"),
                          ("100 field Hidden 1 realtime", "reliability"),
                          ("100 event Test 1101 realtime", "invalid size")]:
        source.write_text(src + "// @net " + line + "\n", encoding="utf-8")
        check_rejection(project, failure)
    source.write_text("", encoding="utf-8")
    check_rejection(project, "Stale", True)
    verify(generate(project) == 3)
    verify(json.loads((project / OUTPUT).read_bytes())["retired"] == [4101])
    source.write_text(src, encoding="utf-8")
    check_rejection(project, "retired ID 4101")
    print("PASS: mixed declarations, stable output, collision diagnostics, last-good preservation and retirement")
