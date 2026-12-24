"""Jak Enhanced Trilogy: every shader checked by Khronos' reference compiler, as strict as AMD's driver.

    python scripts/enhanced/check_shaders.py [path/to/glslang.exe] [-v]

NVIDIA's driver accepts GLSL the spec doesn't; AMD's refuses it, and the shader is then missing in
the game. This prepares each pair the way Shader.cpp does (the HEIGHT_SCALE / SCISSOR_ macros, the
cut volumes' and the TAA jitter's wrapped main()) and has glslang compile and link it (glslang from
https://github.com/KhronosGroup/glslang/releases, default local/tools/glslang/x/bin). Also flags any
byte that isn't ASCII (AMD refuses those, glslang doesn't). Prints the errors, exit code 1 if any.

Also the limits a compiler doesn't look at: Mesa (AMD and Intel on Linux) links at most 32 samplers
a fragment shader, where NVIDIA takes more without a word (enh_composite had 36: the game didn't
start there). What counts is what the file declares, not what a driver's compiler happens to drop.
The slim variants Shader.cpp builds from enh_composite (a #define after its first line) are compiled
as their own programs. -v names every program checked.
"""
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SHADERS = ROOT / "game/graphics/opengl_renderer/shaders"
CUT = {"tfrag3", "shrub", "etie", "etie_base"}
# (as in Shader.cpp's constructor: the variants of another shader's files, and their #define;
# checked against it below)
VARIANTS = {
    "enh_clouds": ("enh_composite", "ENH_CLOUD_ONLY"),
    "enh_cloud_rays": ("enh_composite", "ENH_RAYS_ONLY"),
    "enh_sun_half": ("enh_composite", "ENH_SUN_HALF_ONLY"),
    "enh_composite_dry": ("enh_composite", "ENH_NO_WATER"),
    "enh_composite_wet": ("enh_composite", "ENH_WET_ONLY"),
}
# (what only a test turns on, a constant in the two that draw the picture: Shader.cpp's pattern)
TEST_ONLY_IN = {"enh_composite_dry", "enh_composite_wet"}
TEST_ONLY = (r"\nuniform (float|int|vec4) (tune_\w+_(?:dbg|debug|view|split|ab)|ao_debug|normal_debug|"
             r"cloud_pass|shadow_mid_on|probe_grid)(?: = 0\.0)?;")
# the samplers a stage may have: 32 / 32 on Mesa, but GL 4.3 only promises 16 for a vertex shader
MAX_SAMPLERS = {".frag": 32, ".vert": 16, ".comp": 16}
SHOW_SAMPLERS = 24  # (a count worth a line even when it passes)
MAX_UNIT = 47  # Shader.cpp gives tex_T<n> its unit n up to here
MAX_COMPONENTS = 4096  # uniform components a stage: the desktop drivers' usual limit (the spec promises 1024)
SAMPLER = re.compile(r"^[ \t]*(?:layout\s*\([^)]*\)\s*)?uniform\s+(?:(?:highp|mediump|lowp)\s+)?"
                     r"([iu]?sampler\w+)\s+([^;]+);", re.M)
# GL type -> components, for the default block's uniforms (glslang -q prints the GL enum)
COMPONENTS = {0x1406: 1, 0x8B50: 2, 0x8B51: 3, 0x8B52: 4, 0x1404: 1, 0x8B53: 2, 0x8B54: 3, 0x8B55: 4,
              0x1405: 1, 0x8DC6: 2, 0x8DC7: 3, 0x8DC8: 4, 0x8B56: 1, 0x8B57: 2, 0x8B58: 3, 0x8B59: 4,
              0x8B5A: 4, 0x8B5B: 9, 0x8B5C: 16}


def samplers(text):
    """The samplers a source declares (comments out, #if branches all counted): {name: how many}."""
    text = re.sub(r"/\*.*?\*/", " ", text, flags=re.S)
    text = re.sub(r"//[^\n]*", "", text)
    out = {}
    for m in SAMPLER.finditer(text):
        for var in m[2].split(","):
            name, _, size = var.strip().partition("[")
            n = re.match(r"\s*(\d+)", size)
            out[name.strip()] = int(n[1]) if n else 1
    return out


def check_limits():
    bad = 0
    for path in sorted(p for p in SHADERS.iterdir() if p.suffix in MAX_SAMPLERS):
        found = samplers(path.read_text(encoding="utf-8", errors="replace"))
        n, most = sum(found.values()), MAX_SAMPLERS[path.suffix]
        if n > most:
            bad += 1
            print(f"== {path.name}: {n} samplers, a driver may allow {most}: put pictures of one size "
                  "and format in a sampler2DArray")
        elif n >= SHOW_SAMPLERS:
            print(f"{path.name}: {n} samplers of {most}")
        for name in found:
            unit = re.fullmatch(r"tex_T(\d+)", name)
            if unit and int(unit[1]) > MAX_UNIT:
                bad += 1
                print(f"== {path.name}: {name} is past unit {MAX_UNIT} (Shader.cpp's loop)")
    # the C++ side: a unit set for a sampler of that number, and the variants' list
    cpp = SHADERS.parent
    for path in sorted(cpp.rglob("*.cpp")):
        for m in re.finditer(r'"tex_T(\d+)"\)\s*,\s*(\d+)\)', path.read_text(encoding="utf-8", errors="replace")):
            if int(m[2]) > MAX_UNIT:
                bad += 1
                print(f"== {path.name}: tex_T{m[1]} on unit {m[2]}, past {MAX_UNIT}")
    text = (cpp / "Shader.cpp").read_text(encoding="utf-8")
    ours = {d for _, d in VARIANTS.values()}
    theirs = set(re.findall(r'"#define (ENH_\w+) 1\\n"', text))
    if ours != theirs or any(f'"{v}"' not in text for v in VARIANTS):
        bad += 1
        print(f"== Shader.cpp builds other variants than VARIANTS here: {sorted(ours ^ theirs)}")
    if TEST_ONLY.replace("\\", "\\\\") not in re.sub(r'"\s*\n\s*"', "", text):
        bad += 1
        print("== Shader.cpp's test_only pattern isn't TEST_ONLY here")
    return bad


def live_uniforms(out):
    """(components of the default block's uniforms in use, samplers in use) from glslang -q."""
    comps = live = 0
    part = out.partition("Uniform reflection:")[2].partition("Uniform block reflection:")[0]
    for m in re.finditer(r"^(\S+): offset (-?\d+), type ([0-9a-f]+), size (\d+), index (-?\d+)", part, re.M):
        kind, size = int(m[3], 16), int(m[4])
        if m[5] != "-1":
            continue  # (in a block)
        if kind in COMPONENTS:
            comps += COMPONENTS[kind] * size
        else:
            live += size
    return comps, live


def prepare(name, vert, frag):
    vert = vert.replace("HEIGHT_SCALE", "1.0").replace("SCISSOR_HEIGHT", "416.0")
    frag = frag.replace("SCISSOR_HEIGHT", "416.0")
    vert = vert.replace("SCISSOR_ADJUST", "(512.0 / 416.0)")
    main = re.compile(r"void\s+main\s*\(\s*\)")
    if name in CUT:
        # (the same text as Shader.cpp's, enough to compile)
        vert = main.sub("void enh_cut_main()", vert)
        vert += "\nout vec3 enh_world;\nvoid main() {\n  enh_world = position_in / 4096.0;\n  enh_cut_main();\n}\n"
        frag = main.sub("void enh_cut_frag_main()", frag)
        frag += ("\nin vec3 enh_world;\nuniform int enh_cut;\nuniform int enh_grade_on;\nuniform vec4 enh_grade;\n"
                 "void main() {\n  if (enh_cut != 0 && enh_world.x > 0.0) discard;\n  enh_cut_frag_main();\n"
                 "  if (enh_grade_on != 0) { color.rgb *= enh_grade.rgb; }\n}\n")
    # the TAA jitter (wrapped the same way on the shaders that have it)
    vert = main.sub("void enh_original_main()", vert)
    vert += ("\nuniform vec2 enh_jitter;\nvoid main() {\n  enh_original_main();\n"
             "  gl_Position.xy += enh_jitter * gl_Position.w;\n}\n")
    return vert, frag


def main():
    args = [a for a in sys.argv[1:] if a != "-v"]
    verbose = "-v" in sys.argv
    glslang = Path(args[0]) if args else ROOT / "local/tools/glslang/x/bin/glslang.exe"
    bad = 0
    # AMD's driver takes ASCII only (a UTF-8 byte order mark failed enh_volume there); glslang
    # doesn't mind, so this is checked apart. Shader.cpp blanks such bytes anyway.
    for path in sorted(SHADERS.glob("*.*")):
        data = path.read_bytes()
        at = next((i for i, b in enumerate(data) if b >= 0x80), None)
        if at is not None:
            bad += 1
            line = data[:at].count(b"\n") + 1
            print(f"== {path.name}: non-ASCII byte 0x{data[at]:02X} on line {line}")
    bad += check_limits()
    if not glslang.exists():
        print(f"glslang not found ({glslang}): only the ASCII and sampler checks ran")
        print(f"{bad} shader(s) with errors")
        sys.exit(1 if bad else 0)
    with tempfile.TemporaryDirectory() as tmp:
        programs = [(p.stem, p.stem, "") for p in sorted(SHADERS.glob("*.vert"))]
        programs += [(name, base, define) for name, (base, define) in VARIANTS.items()]
        checked = 0
        for name, base, define in programs:
            vpath, fpath = SHADERS / f"{base}.vert", SHADERS / f"{base}.frag"
            if not fpath.exists():
                continue
            vert, frag = prepare(name, vpath.read_text(encoding="utf-8"), fpath.read_text(encoding="utf-8"))
            if define:
                first, _, rest = frag.partition("\n")
                frag = f"{first}\n#define {define} 1\n{rest}"
            if name in TEST_ONLY_IN:
                frag = re.sub(TEST_ONLY, r"\nconst \1 \2 = \1(0);", frag)
            v, f = Path(tmp) / f"{name}.vert", Path(tmp) / f"{name}.frag"
            v.write_text(vert, encoding="utf-8")
            f.write_text(frag, encoding="utf-8")
            # (the composite and its variants with their live uniforms listed too: how near the limits)
            big = "enh_composite" in (name, base)
            r = subprocess.run([str(glslang), "-l", *(["-q"] if big else []), str(v), str(f)],
                               capture_output=True, text=True)
            checked += 1
            if big:
                comps, live = live_uniforms(r.stdout)
                print(f"{name}: {live} samplers and {comps} uniform components in use")
                if comps > MAX_COMPONENTS * 3 // 4:
                    print(f"  warning: near the {MAX_COMPONENTS} uniform components a driver may allow")
            elif verbose:
                print(f"{name}: compiled")
            errors = [l for l in (r.stdout + r.stderr).splitlines() if "ERROR" in l]
            if errors:
                bad += 1
                print(f"== {name}")
                for l in errors[:8]:
                    print("  " + l.replace(tmp, ""))
    print(f"{checked} programs checked, {bad} shader(s) with errors")
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
