"""Create a fresh external WorldEngine project from versioned, local assets.

This is a measured control for character physics. It deliberately does not
claim soft tissue, balance, active crowd responses or structural cutting.
"""
import argparse
import hashlib
import json
import math
from pathlib import Path
import re
import shutil
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
EMPTY = ROOT / "templates/project-empty"
EXAMPLE = ROOT / "templates/project-example/assets"
STUDIO = EXAMPLE / "levels/ClothShowcase/entities"
BASE = 986150000000000000
SCENES = {"GarmentPair": 0, "CrowdControl": 50, "VolumeControl": 0, "CushionControl": 0,
          "MotionControl": 0, "LocalLab": 0}
VOLUME_SCENES = ("VolumeControl", "CushionControl")
LOCAL_SCENES = (*VOLUME_SCENES, "MotionControl", "LocalLab")
ACTOR_SEPARATION = .92
CAMERA_Z = 2.16
ACTOR = 981251000000000000


def read(path):
    return path.read_text(encoding="utf-8-sig")


def write(path, text):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding="utf-8", newline="\n")


def replace_field(text, name, value):
    """Only replace a unique scalar field. Never round-trip 64-bit IDs as floats."""
    text, count = re.subn(rf"(?m)^([ ]*{name}: )[^\n]*$", lambda m: m[1]+str(value), text)
    if count != 1:
        raise ValueError(f"Expected one {name} field, found {count}")
    return text


def source(index):
    return read(STUDIO / f"{BASE+index}.entity")


def make_lining():
    """Tailor a shorter silk lining inside the twill cape, in chest space."""
    lines = read(EXAMPLE / "cloth/cape.wcloth").splitlines()
    def set_value(key, value):
        (ix,) = [i for i, s in enumerate(lines) if s.startswith(key + ": ")]
        lines[ix] = f"{key}: {value}"
    set_value("AssetId", "0xEC107A0B16C0F121")
    set_value("Material", '"materials/cloth/midnight_silk.wmat"')
    silk = read(EXAMPLE / "cloth/skirt.wcloth").splitlines()
    set_value("Fabric", next(s.split(": ", 1)[1] for s in silk if s.startswith("Fabric: ")))
    first = lines.index("Vertices: 825") + 1
    if lines[first+825] != "Triangles: 1536":
        raise ValueError("Review garment topology and cut paths")
    for ix in range(first, first+825):
        v = lines[ix].split()
        x, y, z = map(float, v[:3])
        # Preserve painted attachment and UVs. The gap is in metres.
        v[:3] = [f"{a:.9g}" for a in (x*.93, .105+(y-.105)*.88, z+.024)]
        lines[ix] = " ".join(v)
    return "\n".join(lines)+"\n"


def actor(uid, name, x, z, yaw, layer):
    text = replace_field(source(4), "m_UUID", uid)
    text = replace_field(text, "Tag", json.dumps(name))
    text = replace_field(text, "Location", f"[{x:.4f}, 0.035, {z:.4f}]")
    a = math.radians(yaw) * .5
    text = replace_field(text, "Rotation", f"[0, {math.sin(a):.9f}, 0, {math.cos(a):.9f}]")
    return replace_field(text, "DataLayerMask", layer)


def garment(uid, wearer, lining, group):
    text = replace_field(source(5), "m_UUID", uid)
    text = replace_field(text, "Tag", json.dumps(("Silk lining " if lining else "Twill cape ")+str(group)))
    text = replace_field(text, "TargetEntityUuid", wearer)
    if lining:
        text = replace_field(text, "Fabric", '"cloth/lining.wcloth"')
    return replace_field(text, "CollisionGroup", group)


def build_scene(assets, name, crowd):
    volume = name in LOCAL_SCENES
    cushion = name == "CushionControl"
    script = name if volume else "CharacterControl"
    level = f"""Id: {name}
Name: Character Physics - {name}
GridCellSize: 64
World:
  level_script: scripts/levels/{script}.luau
DataLayers:
  - Mask: 1
    Name: Stage
    DefaultActive: true
  - Mask: 2
    Name: {'Samples' if volume else 'Garment pairs'}
    DefaultActive: true
  - Mask: 4
    Name: Crowd
    DefaultActive: true
"""
    write(assets / f"scenes/{name}.wlevel", level)
    folder = assets / "levels" / name / "entities"
    def emit(doc):
        (uid,) = re.findall(r"(?m)^\s*m_UUID: (\d+)$", doc)
        path = folder / (uid+".entity")
        if path.exists():
            raise ValueError(f"Duplicate entity {uid}")
        write(path, doc)
    for index in (1, 2, 3, 11, 12, 13, 14, 15, 16):
        doc = source(index)
        if volume and index == 3:
            doc = replace_field(doc, "Location", "[0, 0.94, 1.58]" if cushion else f"[0, 1.42, {CAMERA_Z}]")
            doc = replace_field(doc, "Rotation", "[-0.258819, 0, 0, 0.9659258]" if cushion else "[0, 0, 0, 1]")
            if name == "LocalLab":
                doc = replace_field(doc, "Location", "[0, 1.39, 1.58]")
        if index == 11:
            doc = replace_field(doc, "DataLayerMask", 2)
        if crowd and index == 1:
            doc = replace_field(doc, "Scale", "[10, 0.06, 15]")
        if crowd and index == 2:
            doc = replace_field(doc, "Location", "[0, 2, -12]")
            doc = replace_field(doc, "Scale", "[10, 2, 0.06]")
        if crowd and index == 3:
            doc = replace_field(doc, "Location", "[0, 3.5, 5.25]")
            doc = replace_field(doc, "Rotation", "[-0.146, 0, 0, 0.989284]")
        emit(doc)
    for i, side in enumerate((-1, 1)):
        target = ACTOR + i*10
        if cushion:
            # A textile-covered elliptic pad from the shipped indexed sphere.
            # Local Y is only 14 cm in world space. Check physical load scaling.
            doc = source(1).split("  World::RigidBody3DComponent:")[0]
            doc = replace_field(doc, "m_UUID", target)
            doc = replace_field(doc, "Tag", json.dumps(("Seat pad", "Reference pad")[i]))
            doc = replace_field(doc, "Location", f"[{side*.5}, 0.14, 0.14]")
            doc = replace_field(doc, "Scale", "[0.41, 0.14, 0.39]")
            doc = replace_field(doc, "Primitive", 1)
            doc = replace_field(doc, "Mesh", '"engine/models/primitives/sphere.wmodel"')
            doc = replace_field(doc, "Material", '"materials/cloth/garnet_twill.wmat"')
            doc += "  World::LevelEntityComponent:\n    DataLayerMask: 2\n"
            if i == 0:
                doc += """  World::DeformableComponent:
    Enabled: 1
    Center: [0, 0.45, 0]
    HalfExtents: [0.82, 0.8, 0.82]
    Falloff: 0.4
    GravityScale: 0
    Damping: 24
    Density: 450
    BulkModulus: 30000
    ShearModulus: 4000
    AnchorFace: 2
    Pressure: 0
"""
            emit(doc)
            continue
        if volume:
            # Same source mesh, material, pose and orientation on both sides.
            if name == "LocalLab" and i:
                continue
            x = -.28 if name == "LocalLab" else ACTOR_SEPARATION*side
            doc = actor(target, ("Pressure sample", "Unmodified sample")[i], x, .22, 24, 2)
            if name != "MotionControl":
                doc = doc[:doc.index("  World::AnimGraphComponent:")] + doc[doc.index("  World::LevelEntityComponent:"):]
            if i == 0:
                doc = doc.rstrip() + """
  World::DeformableComponent:
    Enabled: 1
    Center: [0.1, 1.4, 0.11]
    HalfExtents: [0.1, 0.13, 0.1]
    GravityScale: 0
    Damping: 20
    AnchorFace: 4
    Pressure: 0
"""
            emit(doc)
            continue
        emit(actor(target, f"Garment actor {i+1}", .76*side, .22, -side*150, 2))
        emit(garment(target+1, target, True, i+1))
        emit(garment(target+2, target, False, i+1))
    for i in range(crowd):
        if i < 8:
            x, z = (i-3.5)*1.02, -1.14
        else:
            row, col = divmod(i-8, 7)
            x, z = (col-3)*1.58+(.42 if row % 2 else -.42), -2.75-row*1.48
        emit(actor(ACTOR+100+i, f"Animation control {i+1}", x, z, (i % 9 - 4)*7, 4))


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def stage(folder, engine_build, config, backend, start):
    for name in ("assets", "src", "CMakeLists.txt", "CMakePresets.json", "build.cmd"):
        src = EMPTY / name
        if src.is_dir():
            shutil.copytree(src, folder/name)
        else:
            shutil.copy2(src, folder/name)
    manifest = replace_field(read(EMPTY / "project.we.yaml"), "id", "com.worldengine.character-physics-lab")
    manifest = replace_field(manifest, "renderer", backend)
    manifest = replace_field(manifest, "start_scene", f"scenes/{start}.wlevel")
    write(folder / "project.we.yaml", manifest)
    write(folder / ".we/engine-root.txt", str(ROOT)+"\n")
    for part in ("cloth", "materials/cloth", "textures/cloth", "models/cloth",
                 "levels/ClothShowcase", "levels/ModelAnimationShowcase"):
        shutil.copytree(EXAMPLE/part, folder/"assets"/part)
    for rel in ("scenes/ClothShowcase.wlevel", "scenes/ModelAnimationShowcase.wlevel",
                "animation/mannequin_corrective.wpsd", "scripts/levels/ClothShowcase.luau",
                "sequences/showcase_cinematic.wseq", "textures/char_skin_wrinkle_nrm.png"):
        dst = folder/"assets"/rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(EXAMPLE/rel, dst)
    assets = folder / "assets"
    for pattern in ("char_*.wmat", "showcase_*.wmat"):
        for mat in (EXAMPLE/"materials").glob(pattern):
            shutil.copy2(mat, assets/"materials"/mat.name)
    write(assets/"cloth/lining.wcloth", make_lining())
    shutil.copy2(HERE/"CharacterControl.luau", assets/"scripts/levels/CharacterControl.luau")
    for name in LOCAL_SCENES:
        shutil.copy2(HERE/f"{name}.luau", assets/f"scripts/levels/{name}.luau")
    for name, crowd in SCENES.items():
        build_scene(assets, name, crowd)
    for action, host in (("Edit", "Editor"), ("Play", "Runtime")):
        exe = engine_build / host / config / (host+".exe")
        write(folder/f"CharacterPhysicsLab-{action}.cmd",
              f'@echo off\r\n"{exe}" --project "%~dp0." %*\r\n')
    required = [ROOT/"Engine/content/models/characters/mannequin.wmodel",
                ROOT/"Engine/content/models/primitives/sphere.wmodel",
                ROOT/"Engine/content/animation/mannequin_locomotion.wanimgraph"]
    data = {"format": 1, "type": "control", "source": ["templates/project-empty",
             "templates/project-example/assets/levels/ClothShowcase", "Engine/content"],
            "scenes": SCENES, "hashes": {str(p.relative_to(folder).as_posix()): sha(p)
                for p in sorted(assets.rglob("*")) if p.is_file()},
            "engine_assets": {str(p.relative_to(ROOT).as_posix()): sha(p) for p in required},
            "outstanding": ["validated soft tissue and alternate outfit", "quadruped locomotion rig",
                            "active balance", "coupled material and structural damage"]}
    write(folder/"baseline.json", json.dumps(data, indent=2)+"\n")
    for guide in ("AGENTS.md", "CLAUDE.md"):
        if (EMPTY/guide).is_file():
            shutil.copy2(EMPTY/guide, folder/guide)


def check(root):
    data = json.loads(read(root/"baseline.json"))
    for base, group in ((root,"hashes"), (ROOT,"engine_assets")):
        for rel, expected in data[group].items():
            asset = (base/rel).resolve()
            if not asset.is_relative_to(base) or sha(asset) != expected:
                raise ValueError(f"Control asset drift: {rel}")
    for scene, crowd in SCENES.items():
        actors, targets, ids, volumes = set(), {}, set(), set()
        for path in (root/"assets/levels"/scene/"entities").glob("*.entity"):
            doc = read(path)
            (uid,) = re.findall(r"(?m)^\s*m_UUID: (\d+)$", doc)
            if uid in ids or uid != path.stem:
                raise ValueError(f"Invalid entity identity: {path}")
            ids.add(uid)
            if "World::SkinnedMeshRendererComponent:" in doc:
                actors.add(uid)
            if "World::DeformableComponent:" in doc:
                volumes.add(uid)
            if "World::ClothComponent:" in doc:
                (ref,) = re.findall(r"TargetEntityUuid: (\d+)", doc)
                (fabric,) = re.findall(r'Fabric: "([^"]+)"', doc)
                targets.setdefault(ref, []).append(fabric)
        if scene == "LocalLab":
            if actors != {str(ACTOR)} or volumes != actors or targets:
                raise ValueError("The interactive scene needs exactly one marked model")
            print("LocalLab: one interactive pressure sample")
            continue
        if scene == "CushionControl":
            if actors or targets or volumes != {str(ACTOR)} or not {str(ACTOR),str(ACTOR+10)} <= ids:
                raise ValueError("Invalid static pressure samples")
            print("CushionControl: two unskeletonised pads, one pressure region")
            continue
        if scene in ("VolumeControl", "MotionControl"):
            if actors != {str(ACTOR),str(ACTOR+10)} or volumes != {str(ACTOR)} or targets:
                raise ValueError("Need one pressure sample and one unmodified mannequin")
            print(f"{scene}: matched skinned pair, one local region")
            continue
        if volumes or len(actors) != 2+crowd or len(targets)!=2 or not targets.keys() <= actors:
            raise ValueError(f"Missing characters or garments in {scene}")
        if any(sorted(v) != ["cloth/cape.wcloth","cloth/lining.wcloth"] for v in targets.values()):
            raise ValueError(f"Missing matching layers in {scene}")
        print(f"{scene}: {len(actors)} animated meshes, {len(targets)} garment pairs")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("project", type=Path)
    parser.add_argument("--build", type=Path, default=ROOT/"build/x64-Debug")
    parser.add_argument("--config", choices=("Debug", "Release"), default="Debug")
    parser.add_argument("--scene", choices=SCENES, default="LocalLab")
    parser.add_argument("--backend", choices=("opengl", "vulkan"), default="opengl")
    parser.add_argument("--check", action="store_true")
    args = parser.parse_args()
    project = args.project.resolve()
    if not args.check:
        if project.exists():
            parser.error("Use a new destination. Existing projects are never overwritten.")
        project.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=project.parent) as temp:
            candidate = Path(temp)/"project"
            candidate.mkdir()
            stage(candidate, args.build.resolve(), args.config, args.backend, args.scene)
            check(candidate)
            candidate.rename(project)
    check(project)


if __name__ == "__main__":
    main()
