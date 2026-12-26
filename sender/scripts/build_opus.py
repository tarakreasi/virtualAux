Import("env")
import os
import pathlib
import shutil

proj_dir = pathlib.Path(env.subst("$PROJECT_DIR"))
build_dir = pathlib.Path(env.subst("$BUILD_DIR"))
pio_inc_root = proj_dir / ".pio" / "opus_inc"
pio_inc = pio_inc_root / "opus"
pio_inc.mkdir(parents=True, exist_ok=True)

# Provide ESP32 fixed-point config.h FIRST in CPPPATH so any host config.h in opus_src is shadowed
(pio_inc_root / "config.h").write_text(
    "#pragma once\n"
    "#define OPUS_BUILD 1\n"
    "#define FIXED_POINT 1\n"
    "#define VAR_ARRAYS 1\n"
    "#define DISABLE_FLOAT_API 1\n"
    "#define HAVE_ALLOCA_H 1\n"
    "#define HAVE_STDINT_H 1\n"
    "#define HAVE_INTTYPES_H 1\n"
    "#undef OPUS_HAVE_RTCD\n"
)

opus_candidates = []
if os.environ.get("OPUS_SRC_DIR"):
    opus_candidates.append(pathlib.Path(os.environ["OPUS_SRC_DIR"]))
opus_candidates.extend([
    proj_dir / "third_party" / "opus-1.3.1",
    proj_dir.parent / "third_party" / "opus-1.3.1",
])
opus_src = None
for cand in opus_candidates:
    if (cand / "include" / "opus.h").is_file() and (cand / "opus_sources.mk").is_file():
        opus_src = cand.resolve()
        break

if opus_src is None:
    raise RuntimeError(
        "Opus 1.3.1 source tree not found. Set OPUS_SRC_DIR or place it in third_party/opus-1.3.1."
    )

for hdr in (opus_src / "include").glob("*.h"):
    shutil.copy2(hdr, pio_inc / hdr.name)

wanted = {"CELT_SOURCES", "SILK_SOURCES", "SILK_SOURCES_FIXED", "OPUS_SOURCES"}
rel_files = []
for mk in ("celt_sources.mk", "silk_sources.mk", "opus_sources.mk"):
    txt = (opus_src / mk).read_text().replace("\\\n", " ")
    for line in txt.splitlines():
        if "=" not in line:
            continue
        k, v = line.split("=", 1)
        if k.strip() in wanted:
            for item in v.split():
                if item.endswith(".c"):
                    rel_files.append(item)

opus_env = env.Clone()
opus_env.Replace(
    CCFLAGS=[f for f in opus_env["CCFLAGS"] if not str(f).startswith("-Werror")],
    CPPPATH=[
        str(pio_inc_root),
        str(opus_src),
        str(opus_src / "include"),
        str(opus_src / "celt"),
        str(opus_src / "silk"),
        str(opus_src / "silk" / "fixed"),
    ] + [p for p in opus_env.get("CPPPATH", []) if str(p) not in ("src", str(proj_dir / "src"))],
)
opus_env.Append(
    CCFLAGS=["-O2", "-w"],
    CPPDEFINES=["OPUS_BUILD", "FIXED_POINT", "VAR_ARRAYS", "DISABLE_FLOAT_API", ("HAVE_ALLOCA_H", 1)],
)

opus_objs = []
obj_root = build_dir / "opus_obj"
obj_root.mkdir(parents=True, exist_ok=True)
for rel in rel_files:
    src_file = opus_src / rel
    obj_file = obj_root / (rel.replace("/", "_") + ".o")
    opus_objs.extend(opus_env.StaticObject(target=str(obj_file), source=str(src_file)))

lib_opus = env.StaticLibrary(target=str(build_dir / "libopus"), source=opus_objs)
env.Append(CPPPATH=[str(pio_inc_root)])
env.Prepend(LIBS=[lib_opus])
print(f"[Virtual AUX TX] Offline fixed-point Opus 1.3.1 configured (CC={env['CC']}, {len(rel_files)} C files)")
