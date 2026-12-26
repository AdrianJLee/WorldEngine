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
    health = "// @net 5010 field Pawn.Health 4 reliable World::HealthComponent.CurrentHealth float relevant"
    secret = "-- @net 5011 field Pawn.Secret 1 reliable Script::Player.HasKey bool owner"
    source.write_text(health + "\n", encoding="utf-8")
    script.write_text(secret + "\n", encoding="utf-8")
    generate(project, header=header, luau=luau)
    specs = json.loads((project / OUTPUT).read_bytes())["rules"]
    verify(specs[0]["bind"] == "World::HealthComponent.CurrentHealth" and specs[1]["visibility"] == "owner")
    verify('ValueType = "float";' in header.read_text() and "Script::Player.HasKey" in luau.read_text())
    verify(all("optional" not in row for row in specs) and header.read_text().count("Optional = false;") == 2)
    for suffix, expected in [
        ("Script::Player.HasKey bool relevant", "duplicate field"),
        ("World::NetworkIdentityComponent.Owner u32 owner", "invalid bound component"),
        ("World::HealthComponent.CurrentHealth vec3 owner", "invalid field type"),
        ("Script::Player.HasKey bool public", "invalid field visibility"),
        ("Foo.Bar float relevant", "expected Namespace")]:
        source.write_text("// @net 5010 field Pawn.Health 4 reliable " + suffix + "\n", encoding="utf-8")
        check_rejection(project, expected)
    print("PASS: typed bindings, owner policy, cross-language duplicates, protected schema and width checks")

    tint = json.loads((ROOT / "templates/network/bound" / PANEL).read_bytes())["rules"][0]
    panel["rules"].append(dict(tint, optional=False))
    (project / PANEL).write_text(json.dumps(panel), encoding="utf-8")
    source.write_text(health + " optional\n", encoding="utf-8")
    script.write_text(secret + " optional\n", encoding="utf-8")
    check_rejection(project, "Stale", True)
    verify(generate(project, header=header, luau=luau) == 5)
    verify(generate(project, check=True, header=header, luau=luau) == 5)
    optional_specs = json.loads((project / OUTPUT).read_bytes())["rules"]
    verify(optional_specs == [dict(row, optional=True) for row in specs]
           and all(row["optional"] is True for row in optional_specs))
    verify(header.read_text().count("Optional = true;") == 2 and header.read_text().count("Optional = false;") == 1)
    verify("CurrentHealth (float, relevant, optional)" in luau.read_text()
           and "HasKey (bool, owner, optional)" in luau.read_text())
    panel["rules"][-1]["optional"] = True
    (project / PANEL).write_text(json.dumps(panel), encoding="utf-8")
    generate(project, header=header, luau=luau)
    verify(header.read_text().count("Optional = true;") == 3
           and "Color (vec4, relevant, optional)" in luau.read_text()
           and '["Vault.Tint"] = 4180' in luau.read_text())
    for declaration in (health + " true", health + " optional optional",
                        "// @net 5010 field Pawn.Health 4 reliable optional",
                        "// @net 5010 request Pawn.Health 4 reliable 10 256 1 optional",
                        "// @net 5010 event Pawn.Health 4 reliable optional"):
        source.write_text(declaration + "\n", encoding="utf-8")
        check_rejection(project, "expected @net")
    source.write_text(health + " optional\n", encoding="utf-8")
    for invalid in (1, 0, "true", None):
        panel["rules"][-1] = dict(tint, optional=invalid)
        (project / PANEL).write_text(json.dumps(panel), encoding="utf-8")
        check_rejection(project, "optional must be a boolean")
    for unbound in (first, second, panel["rules"][0]):
        for flag in (True, False):
            panel["rules"][-1] = dict(unbound, id=5012, name="Test.Unbound", optional=flag)
            (project / PANEL).write_text(json.dumps(panel), encoding="utf-8")
            check_rejection(project, "optional must be a boolean")
    panel["rules"].pop()
    (project / PANEL).write_text(json.dumps(panel), encoding="utf-8")
    source.write_text(health + "\n", encoding="utf-8")
    script.write_text(secret + "\n", encoding="utf-8")
    check_rejection(project, "Stale", True)
    generate(project, header=header, luau=luau)
    verify(json.loads((project / OUTPUT).read_bytes())["rules"] == specs
           and "Optional = true;" not in header.read_text() and ", optional" not in luau.read_text())
    print("PASS: optional bindings in C++, Luau and panel JSON, strict flags and generated hints")

    rate_rule = "// @net 5012 request Vault.Use 16 reliable "
    source.write_text(rate_rule + "10 256 2\n", encoding="utf-8")
    generate(project, header=header, luau=luau)
    verify("Bandwidth = 256;" in header.read_text() and "priority 2" in luau.read_text())
    for invalid in ("10001 0 2", "1 40 0", "0 0 3"):
        source.write_text(rate_rule + invalid + "\n", encoding="utf-8")
        check_rejection(project, "invalid message budget")
    print("PASS: request policies and budget limits")
    source.write_text(rate_rule + "10 256 2\n", encoding="utf-8")
    panel["rules"].append(dict(id=5511, name="Vault.Budget", kind="request", limit=4.0,
                               realtime=False, rate=1.0, bandwidth=29.0, priority=2.0))
    (project / PANEL).write_text(json.dumps(panel), encoding="utf-8")
    generate(project)
    panel["rules"][-1]["rate"] = 1.5
    (project / PANEL).write_text(json.dumps(panel), encoding="utf-8")
    check_rejection(project, "invalid message budget")
