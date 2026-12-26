"""Compile WorldEngine @net declarations without executing project code."""

import argparse
import json
from pathlib import Path
import re
import tempfile

OUTPUT = "network.generated.json"
PANEL = "network.protocol.json"
CPP = {".h", ".hpp", ".hh", ".hxx", ".cpp", ".cc", ".cxx"}
KINDS = {"request", "event", "field"}
WIDTHS = {"bool": 1, "i8": 1, "u8": 1, "i16": 2, "u16": 2, "i32": 4, "u32": 4,
          "i64": 8, "u64": 8, "float": 4, "double": 8, "vec2": 8, "vec3": 12, "vec4": 16}
POLICY_KEYS = {"rate", "bandwidth", "priority"}
BINDING_KEYS = {"bind", "visibility", "valueType"}
IDENTIFIER = r"[a-zA-Z_][a-zA-Z_0-9]*"
RESERVED = {"World::" + name + "Component" for name in ("NetworkIdentity", "Transform", "Hierarchy", "Tag", "UUID")}


def require(condition, message):
    if not condition:
        raise ValueError(message)


def decode(pairs):
    result = {}
    for key, value in pairs:
        require(key not in result, f"Duplicate property {key!r}")
        result[key] = value
    return result


def canonical_number(value):
    # WUI and the runtime parse JSON numbers as doubles, then validate
    # integrality and range. Preserve booleans and reject fractional inputs.
    return int(value) if type(value) is float and value.is_integer() else value


def rule(item, location):
    require(isinstance(item, dict) and {"id","kind","name","limit","realtime"} <= item.keys(),
            f"{location}: incomplete network rule")
    number, kind, name, size, fast = (item[key] for key in ("id", "kind", "name", "limit", "realtime"))
    require(type(number) is int and 1 <= number <= 65534, f"{location}: expected ID 1..65534")
    require(isinstance(name, str) and re.fullmatch(r"[A-Za-z0-9_.]{1,64}", name),
            f"{location}: invalid name")
    require(isinstance(kind, str) and kind in KINDS and type(fast) is bool and not (fast and kind == "field"),
            f"{location}: invalid direction or reliability")
    require(type(size) is int and 1 <= size <= (1100 if fast else 60000), f"{location}: invalid size")
    result = dict(id=number, name=name, kind=kind, limit=size, realtime=fast)
    if item.keys() & POLICY_KEYS:
        require(POLICY_KEYS <= item.keys() and kind != "field", f"{location}: invalid message policy")
        rate, budget, priority = item["rate"], item["bandwidth"], item["priority"]
        require(all(type(v) is int for v in (rate, budget, priority)) and 0 <= rate <= 10000 and
                (budget == 0 or size + 25 <= budget <= 16777216) and 0 <= priority <= 2,
                f"{location}: invalid message budget, frequency or priority")
        if (rate, budget, priority) != (0, 0, 1):
            result.update(rate=rate, bandwidth=budget, priority=priority)
    if item.keys() & BINDING_KEYS:
        require(BINDING_KEYS <= item.keys() and kind == "field", f"{location}: invalid field binding")
        path, tag, scope = item["bind"], item["valueType"], item["visibility"]
        require(isinstance(path, str) and len(path) <= 161 and
                re.fullmatch(rf"(?:{IDENTIFIER}::)+{IDENTIFIER}\.{IDENTIFIER}", path),
                f"{location}: expected Namespace::Component.Property")
        component, prop = path.split(".")
        require(component not in RESERVED and len(component) <= 96 and len(prop) <= 64,
                f"{location}: invalid bound component")
        require(isinstance(tag, str) and tag in WIDTHS and WIDTHS[tag] <= size,
                f"{location}: invalid field type or byte limit")
        require(scope in ("relevant", "owner"), f"{location}: invalid field visibility")
        result.update(bind=path, valueType=tag, visibility=scope)
    if "optional" in item:
        require("bind" in result and type(item["optional"]) is bool,
                f"{location}: optional must be a boolean on an automatic field binding")
        if item["optional"]:
            result["optional"] = True
    return result


def document(path):
    if not path.exists():
        return [], set()
    require(path.stat().st_size <= 1048576, f"{path}: protocol exceeds 1 MiB")
    doc = json.loads(path.read_text(encoding="utf-8-sig"), object_pairs_hook=decode,
                     parse_float=lambda text: canonical_number(float(text)))
    require(isinstance(doc, dict) and type(doc.get("version")) is int and doc["version"] == 1
            and isinstance(doc.get("rules"), list), f"{path}: unsupported format")
    retired = doc.get("retired", [])
    require(isinstance(retired, list) and all(type(v) is int and 0 < v < 65535 for v in retired)
            and len(set(retired)) == len(retired), f"{path}: invalid retirement list")
    rows = [rule(item, f"{path}:rules[{i}]") for i, item in enumerate(doc["rules"])]
    return rows, set(retired)


def annotations(path, cpp):
    # Only standalone line comments count. Skip long bracket literals, block
    # comments and C++ raw strings, including those containing quote characters.
    require(path.stat().st_size <= 16 * 1024 * 1024, f"{path}: source exceeds 16 MiB")
    closing, quote, continuation = "", "", False
    prefix = "//" if cpp else "--"
    for number, line in enumerate(path.read_text(encoding="utf-8-sig").splitlines(), 1):
        if continuation:
            continuation = line.endswith("\\")
            continue
        pos = 0
        while pos < len(line):
            if closing:
                end = line.find(closing, pos)
                if end < 0:
                    break
                pos, closing = end + len(closing), ""
                continue
            if quote:
                if line[pos] == "\\":
                    pos += 2
                    continue
                if line[pos] == quote:
                    quote = ""
                pos += 1
                continue
            if line.startswith(prefix, pos):
                if not cpp and (begin := re.match(r"--\[(=*)\[", line[pos:])):
                    closing = "]" + begin[1] + "]"
                    pos += len(begin[0])
                    continue
                body = line[pos+2:].strip()
                if not line[:pos].strip() and re.match(r"@net(?:\s|$)", body):
                    where = f"{path}:{number}"
                    parts = body.split()
                    optional = len(parts) == 10 and parts[2] == "field" and parts[9] == "optional"
                    require((len(parts) in (6, 9) or optional) and parts[1].isascii() and parts[1].isdigit()
                            and parts[4].isascii() and parts[4].isdigit()
                            and parts[5] in ("reliable", "realtime"),
                            f"{where}: expected @net ID KIND NAME BYTES reliable|realtime "
                            "[PATH TYPE VISIBILITY [optional] | RATE BANDWIDTH PRIORITY]")
                    binding = {}
                    if len(parts) >= 9:
                        if parts[2] == "field":
                            binding = dict(bind=parts[6], valueType=parts[7], visibility=parts[8], optional=optional)
                        else:
                            require(all(v.isascii() and v.isdigit() for v in parts[6:]),
                                    f"{where}: expected messages/s, bytes/s and priority")
                            binding = dict(rate=int(parts[6]), bandwidth=int(parts[7]), priority=int(parts[8]))
                    yield rule(dict(id=int(parts[1]), kind=parts[2], name=parts[3],
                                    limit=int(parts[4]), realtime=parts[5]=="realtime", **binding), where), where
                continuation = cpp and line.endswith("\\")
                break
            if cpp and line.startswith("/*", pos):
                closing = "*/"
                pos += 2
                continue
            if cpp and line.startswith('R"', pos) and (begin := re.match(r'R"([^\s()\\]{0,16})\(', line[pos:])):
                closing = ")" + begin[1] + '"'
                pos += len(begin[0])
                continue
            if not cpp and line[pos] == "[" and (begin := re.match(r"\[(=*)\[", line[pos:])):
                closing = "]" + begin[1] + "]"
                pos += len(begin[0])
                continue
            if line[pos] in ("'", '"') or (not cpp and ord(line[pos]) == 96):
                if not (cpp and line[pos] == "'" and pos and line[pos-1].isdigit()
                        and pos+1 < len(line) and line[pos+1].isalnum()):
                    quote = line[pos]
            pos += 1
        if quote and ord(quote) != 96 and not line.endswith("\\"):
            quote = ""


def compile_protocol(project):
    project = Path(project).resolve(strict=True)
    require((project / "project.we.yaml").is_file(), f"Missing project manifest: {project}")
    visible, panel_retired = document(project / PANEL)
    old, retired = document(project / OUTPUT)
    entries = []
    for directory, extensions in (("src", CPP), ("assets/scripts", {".lua", ".luau"})):
        base = project / directory
        for path in sorted(base.rglob("*")):
            if path.suffix.lower() not in extensions or not path.is_file():
                continue
            if "intermediate" in path.relative_to(base).parts:
                continue
            require(path.resolve().is_relative_to(project), f"Source outside project: {path}")
            entries.extend(annotations(path, directory == "src"))
    ids, names, bindings = {}, {}, {}
    used = panel_retired | retired
    all_rules = [(r, f"{PANEL}:rules[{i}]") for i, r in enumerate(visible)] + entries
    require(len(all_rules) <= 256, "More than 256 network rules")
    for row, where in all_rules:
        number, name = row["id"], row["name"]
        require(number not in used, f"{where}: retired ID {number}")
        require(number not in ids, f"{where}: ID {number} already declared at {ids.get(number)}")
        require(name not in names, f"{where}: {name} already declared at {names.get(name)}")
        if "bind" in row:
            path = row["bind"]
            require(path not in bindings, f"{where}: duplicate field {path}, first bound at {bindings.get(path)}")
            require(len(bindings) < 64, f"{where}: more than 64 automatic field bindings")
            bindings[path] = where
        ids[number], names[name] = where, where
    for row in old:
        if row["id"] not in ids and row["id"] not in panel_retired:
            retired.add(row["id"])
    ordered = sorted((r for r, _ in entries), key=lambda r:r["id"])
    payload = {"version": 1, "rules": ordered, "retired": sorted(retired)}
    return payload, sorted((r for r, _ in all_rules), key=lambda r:r["id"])


def update(path, content, check):
    encoded = content.encode("utf-8")
    if path.is_file() and path.read_bytes() == encoded:
        return
    require(not check, f"Stale or missing {path}. Run CompileProtocol.py --project <project>.")
    path.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(dir=path.parent, delete=False) as target:
        tmp = Path(target.name)
        target.write(encoded)
    try:
        tmp.replace(path)
    finally:
        tmp.unlink(missing_ok=True)


def generate(project, check=False, header=None, luau=None):
    project = Path(project)
    payload, rows = compile_protocol(project)
    protocol = project / OUTPUT
    if payload["rules"] or payload["retired"] or protocol.exists():
        update(protocol, json.dumps(payload, indent=2) + "\n", check)
    if header:
        lines = ["#pragma once", "#include <cstdint>", "namespace WorldNetRules {"]
        for r in rows:
            key = "Rule_" + r["name"].replace(".", "_") + "_" + str(r["id"])
            lines.extend([f"struct {key} {{", f'    static constexpr std::uint32_t Id = {r["id"]};',
                          f'    static constexpr std::uint32_t MaxBytes = {r["limit"]};',
                          f'    static constexpr const char* Kind = "{r["kind"]}";',
                          f'    static constexpr bool Realtime = {str(r["realtime"]).lower()};', "};"])
            if "rate" in r:
                lines[-1:] = [f'    static constexpr std::uint32_t Rate = {r["rate"]};',
                              f'    static constexpr std::uint32_t Bandwidth = {r["bandwidth"]};',
                              f'    static constexpr std::uint32_t Priority = {r["priority"]};', "};"]
            if "bind" in r:
                lines[-1:] = [f'    static constexpr const char* Property = "{r["bind"]}";',
                              f'    static constexpr const char* ValueType = "{r["valueType"]}";',
                              f'    static constexpr bool OwnerOnly = {str(r["visibility"] == "owner").lower()};',
                              f'    static constexpr bool Optional = {str(r.get("optional", False)).lower()};', "};"]
        update(Path(header), "\n".join(lines + ["}", ""]), check)
    if luau:
        lines = ["--!strict", "return table.freeze({"]
        for r in rows:
            if "rate" in r:
                lines.append(f'    -- {r["rate"]} messages/s, {r["bandwidth"]} B/s, priority {r["priority"]}')
            if "bind" in r:
                suffix = ", optional" if r.get("optional") else ""
                lines.append(f'    -- {r["bind"]} ({r["valueType"]}, {r["visibility"]}{suffix})')
            lines.extend([f'    -- {r["kind"]}, {r["limit"]} bytes, ' + ("realtime" if r["realtime"] else "reliable"),
                          f'    ["{r["name"]}"] = {r["id"]},'])
        update(Path(luau), "\n".join(lines + ["})", ""]), check)
    return len(rows)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--project", type=Path, required=True)
    parser.add_argument("--header", type=Path)
    parser.add_argument("--luau", type=Path)
    parser.add_argument("--check", action="store_true")
    args = parser.parse_args()
    try:
        print("Network rules:", generate(args.project, args.check, args.header, args.luau))
    except (OSError, ValueError, RecursionError) as exc:
        parser.error(str(exc))
