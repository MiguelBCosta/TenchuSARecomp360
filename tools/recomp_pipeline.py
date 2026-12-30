#!/usr/bin/env python3
"""Unified static recompilation + Xbox 360 texture-patch pipeline for Tenchu SA Recomp.

Run from your own legally dumped Tenchu PS1 disc (.bin/.cue):
  python tools/recomp_pipeline.py --bin "path/to/tenchu.bin"
  python tools/recomp_pipeline.py --bin "path/to/tenchu.bin" --build-pc
  python tools/recomp_pipeline.py --bin "path/to/tenchu.bin" --build-x360-docker

Stages:
  1. Extract PS-X EXEs + disc manifest (tools/extract_disc.py -> extracted/)
  2. Statically recompile SLUS_007.06, RUN.EXE, MENU.EXE, MAIN.EXE, ENDING.EXE (-> generated/)
  3. Generate Xbox 360 button sprites & Tenchu VRAM/CLUT patch table
     (tools/gen_xbox_buttons.py, tools/gen_button_patches.py -> runtime/gpu/)
  4. Optional: build PC runtime (--build-pc) or Xbox 360 .xex via Docker (--build-x360-docker)
"""

import argparse
import os
import pathlib
import subprocess
import sys

REPO_ROOT = pathlib.Path(__file__).resolve().parent.parent
TOOLS_DIR = REPO_ROOT / "tools"
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

from recompiler.cfg import discover_module, load_psx_exe
from recompiler.emitter_c import emit_module

DEFAULT_BIN = os.environ.get(
    "TENCHU_BIN",
    str(
        REPO_ROOT
        / "Tenchu - Stealth Assassins (USA) (v1.1)"
        / "Tenchu - Stealth Assassins (USA) (v1.1).bin"
    ),
)

MODULES = [
    ("slus", "SLUS_007.06"),
    ("run", "RUN.EXE"),
    ("menu", "MENU.EXE"),
    ("main", "MAIN.EXE"),
    ("ending", "ENDING.EXE"),
]


def run_step(cmd_list):
    print("[pipeline] $", " ".join(str(x) for x in cmd_list), flush=True)
    res = subprocess.run(cmd_list, cwd=str(REPO_ROOT))
    if res.returncode != 0:
        raise SystemExit(f"[pipeline] step failed with exit code {res.returncode}")


def main():
    ap = argparse.ArgumentParser(description="Tenchu SA Recomp static recompilation & build pipeline")
    ap.add_argument("--bin", default=DEFAULT_BIN, help="Path to Tenchu (USA v1.1) .bin disc image")
    ap.add_argument("--skip-extract", action="store_true", help="Skip disc extraction step")
    ap.add_argument("--skip-recomp", action="store_true", help="Skip PS-X EXE static recompilation step")
    ap.add_argument(
        "--xbox-buttons",
        action=argparse.BooleanOptionalAction,
        default=True,
        help="Generate Xbox 360 button sprite/patch assets (default: enabled)",
    )
    ap.add_argument("--verify-clut", action="store_true", help="Run CLUT simulation verification against disc TIMs")
    ap.add_argument("--build-pc", action="store_true", help="Run CMake configure + build for PC host")
    ap.add_argument("--build-x360-docker", action="store_true", help="Rebuild build-x360/tenchu360.xex via Docker image tenchu-xsdk")
    ap.add_argument("--docker-image", default="tenchu-xsdk", help="Docker image name for Xbox 360 builds")
    args = ap.parse_args()

    bin_path = pathlib.Path(args.bin)
    has_disc = bin_path.is_file()

    # 1. Disc extraction
    if not args.skip_extract:
        if not has_disc:
            print(f"[pipeline] ERROR: disc image not found: {bin_path}", file=sys.stderr)
            print("[pipeline] Pass --bin <path-to-bincue-bin> or --skip-extract", file=sys.stderr)
            return 1
        run_step([sys.executable, str(TOOLS_DIR / "extract_disc.py"), str(bin_path), str(REPO_ROOT / "extracted")])

    # 2. Static recompilation of PS-X EXEs -> generated/
    if not args.skip_recomp:
        exe_dir = REPO_ROOT / "extracted" / "exe"
        gen_dir = REPO_ROOT / "generated"
        gen_dir.mkdir(parents=True, exist_ok=True)
        for mod_name, exe_file in MODULES:
            exe_path = exe_dir / exe_file
            if not exe_path.is_file():
                print(f"[pipeline] ERROR: missing extracted EXE: {exe_path}", file=sys.stderr)
                return 1
            print(f"[pipeline] Recompiling {exe_file} -> module '{mod_name}' ...", flush=True)
            img = load_psx_exe(str(exe_path), mod_name)
            funcs = discover_module(img)
            emit_module(img, funcs, str(gen_dir), shard_size=150)
            print(f"[pipeline]   {mod_name}: {len(funcs)} functions emitted", flush=True)

    # 3. Xbox 360 button texture replacement assets (part of the build/recomp pipeline!)
    assets_out = REPO_ROOT / "runtime" / "gpu" / "xbox_button_assets.h"
    patches_out = REPO_ROOT / "runtime" / "gpu" / "button_patches.inc"
    run_step([sys.executable, str(TOOLS_DIR / "gen_xbox_buttons.py"), "--out", str(assets_out)])
    patch_cmd = [sys.executable, str(TOOLS_DIR / "gen_button_patches.py"), "--out", str(patches_out)]
    if not args.xbox_buttons:
        patch_cmd.append("--disable")
    else:
        if has_disc:
            patch_cmd += ["--bin", str(bin_path)]
            if args.verify_clut:
                patch_cmd.append("--verify")
    run_step(patch_cmd)

    # 4. Optional PC build
    if args.build_pc:
        btn_flag = "ON" if args.xbox_buttons else "OFF"
        run_step(["cmake", "-S", str(REPO_ROOT), "-B", str(REPO_ROOT / "build"), f"-DENABLE_XBOX_BUTTON_TEXTURES={btn_flag}"])
        run_step(["cmake", "--build", str(REPO_ROOT / "build")])

    # 5. Optional Xbox 360 Docker build
    if args.build_x360_docker:
        btn_flag = "ON" if args.xbox_buttons else "OFF"
        work_mount = str(REPO_ROOT).replace("\\", "/")
        inner = (
            f"cmake -S /work -B /work/build-x360 -G Ninja "
            f"-DCMAKE_TOOLCHAIN_FILE=/opt/xsdk/cmake/xsdk.cmake "
            f"-DXSDK_TOOLCHAIN=/opt/xsdk-gcc -DTARGET_XBOX360=ON "
            f"-DENABLE_XBOX_BUTTON_TEXTURES={btn_flag} -DCMAKE_BUILD_TYPE= && "
            f"cmake --build /work/build-x360"
        )
        run_step(["docker", "run", "--rm", "-v", f"{work_mount}:/work", args.docker_image, "bash", "-c", inner])

    print("[pipeline] Done.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
