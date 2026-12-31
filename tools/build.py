#!/usr/bin/env python3
"""Build assistant: point it at your game disc and an output folder.

    python tools/build.py                      # opens the window
    python tools/build.py --game D:/tenchu --out D:/tenchu-build --target pc

Only the Python standard library is used. The game is never downloaded or
distributed: everything is generated from your own disc image.
"""

import argparse
import os
import pathlib
import queue
import re
import shutil
import subprocess
import sys
import threading

ROOT = pathlib.Path(__file__).resolve().parent.parent
DOCKER_IMAGE = "tenchu-xsdk"
TARGETS = ("pc", "xbox360")
BACKENDS = ("auto", "docker", "wsl")
NO_WINDOW = getattr(subprocess, "CREATE_NO_WINDOW", 0)
WSL_HELP = "Instale uma distro no PowerShell com:  wsl --install -d Debian  (e abra-a uma vez)."


class BuildError(Exception):
    pass


def find_disc(path):
    """Accept the .bin itself or a folder that holds it."""
    p = pathlib.Path(path).expanduser()
    if p.is_file() and p.suffix.lower() == ".cue":
        p = p.parent
    if p.is_file() and p.suffix.lower() == ".bin":
        return p.resolve()
    if p.is_dir():
        found = sorted(p.glob("*.bin"), key=lambda f: f.stat().st_size, reverse=True)
        if found:
            return found[0].resolve()
    raise BuildError("Nenhum arquivo .bin do jogo em: %s" % path)


def run(cmd, log, env):
    log("$ " + " ".join(str(c) for c in cmd))
    flags = getattr(subprocess, "CREATE_NO_WINDOW", 0)
    proc = subprocess.Popen([str(c) for c in cmd], cwd=str(ROOT), env=env, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, text=True, encoding="utf-8", errors="replace",
                            creationflags=flags)
    for line in proc.stdout:
        log(line.rstrip())
    if proc.wait() != 0:
        raise BuildError("O comando falhou (código %d). Veja as linhas acima." % proc.returncode)


def need(tool, env, hint):
    if not shutil.which(tool, path=env["PATH"]):
        raise BuildError("'%s' não encontrado. %s" % (tool, hint))


def quiet(cmd, env):
    """Run a probe command; returns None if the program does not exist."""
    try:
        return subprocess.run(cmd, env=env, capture_output=True, text=True, encoding="utf-8", errors="replace",
                              creationflags=NO_WINDOW)
    except OSError:
        return None


def wsl_distro(env):
    """Default WSL distribution that is not one of Docker's internal ones, or None."""
    res = quiet(["wsl.exe", "-l", "-q"], dict(env, WSL_UTF8="1"))
    if not res or res.returncode != 0:
        return None
    names = [line.strip().replace("\0", "") for line in res.stdout.splitlines()]
    names = [n for n in names if n and not n.startswith("docker-desktop")]
    preferred = [n for n in names if n.lower().startswith(("debian", "ubuntu"))]
    return (preferred or names or [None])[0]


def pick_backend(backend, env):
    """Returns ("docker", None) or ("wsl", distro), or explains what is missing."""
    docker_up = bool(shutil.which("docker", path=env["PATH"])) and \
        getattr(quiet(["docker", "info"], env), "returncode", 1) == 0
    distro = wsl_distro(env)
    if backend == "docker":
        if not docker_up:
            raise BuildError("O Docker não está instalado ou não está em execução.")
        return "docker", None
    if backend == "wsl":
        if not distro:
            raise BuildError("Nenhuma distro do WSL encontrada. " + WSL_HELP)
        return "wsl", distro
    # auto: reuse whatever is already set up, then fall back to what is available
    if docker_up and quiet(["docker", "image", "inspect", DOCKER_IMAGE], env).returncode == 0:
        return "docker", None
    if distro:
        return "wsl", distro
    if docker_up:
        return "docker", None
    raise BuildError("Para o Xbox 360 é preciso o Docker Desktop em execução ou o WSL. " + WSL_HELP)


def build_wsl(distro, flags, log, env):
    pinned = re.search(r"XSDK_REV=([0-9a-f]{40})", (ROOT / "docker" / "Dockerfile.xsdk").read_text("utf-8"))
    if not pinned:
        raise BuildError("Versão do xsdk não encontrada em docker/Dockerfile.xsdk")
    env = dict(env, WSL_UTF8="1")
    base = ["wsl.exe", "-d", distro, "--cd", ROOT]
    script = ["--exec", "bash", "tools/wsl_build.sh"]
    if subprocess.run([str(c) for c in base + script + ["needs-deps"]], env=env, creationflags=NO_WINDOW).returncode == 0:
        log("== Instalando pacotes na distro %s (como root, só na primeira vez)" % distro)
        run(base + ["-u", "root"] + script + ["deps"], log, env)
    log("== Preparando o compilador no WSL (a primeira vez demora bastante)")
    run(base + script + ["toolchain", pinned.group(1)], log, env)
    log("== Compilando o .xex no WSL")
    run(base + script + ["build"] + flags, log, env)


def extract_game(disc, dest, log, env):
    """Unpack the disc into a folder, so the .bin is not needed to play."""
    log("== Extraindo os arquivos do jogo para %s" % dest)
    run([sys.executable, "-u", ROOT / "tools" / "extract_folder.py", disc, dest, "--verify"], log, env)


def install_hd_pictures(mods, log, env):
    """The project's own renders and lettering for the HD mode; needs Pillow."""
    if quiet([sys.executable, "-c", "import PIL"], env).returncode != 0:
        log("AVISO: sem o Pillow, as imagens do modo HD não foram instaladas (pip install pillow)")
        return
    run([sys.executable, "-u", ROOT / "tools" / "install_pictures.py", mods], log, env)


def build(game, out, targets, buttons=True, debug_menu=True, mingw=None, log=print, backend="auto", hd_text=False, texture_pack=False, pbr=False):
    env = dict(os.environ)
    if mingw:
        env["PATH"] = str(pathlib.Path(mingw)) + os.pathsep + env["PATH"]
    if not targets:
        raise BuildError("Escolha PC, Xbox 360 ou os dois.")
    disc = find_disc(game)
    if not str(out).strip():
        raise BuildError("Informe a pasta de saída.")
    out = pathlib.Path(out).expanduser().resolve()

    # check every tool before spending time on anything
    if "pc" in targets:
        need("cmake", env, "Instale o CMake.")
        need("g++", env, "Instale o MinGW-w64 ou aponte a pasta 'bin' dele.")
    if "xbox360" in targets:
        backend, distro = pick_backend(backend, env)
        log("Compilador do Xbox 360: %s" % ("Docker" if backend == "docker" else "WSL (%s)" % distro))
    out.mkdir(parents=True, exist_ok=True)

    log("== Extraindo e recompilando o jogo: %s" % disc.name)
    pipeline = [sys.executable, "-u", ROOT / "tools" / "recomp_pipeline.py", "--bin", disc]
    if not buttons:
        pipeline.append("--no-xbox-buttons")
    run(pipeline, log, env)

    flags = ["-DENABLE_XBOX_BUTTON_TEXTURES=%s" % ("ON" if buttons else "OFF"),
             "-DTENCHU_DEBUG_MENU=%s" % ("ON" if debug_menu else "OFF"),
             "-DTENCHU_MOD_HD_TEXT=%s" % ("ON" if hd_text else "OFF"),
             "-DTENCHU_MOD_TEXTURE_PACK=%s" % ("ON" if texture_pack else "OFF"),
             "-DTENCHU_MOD_PBR=%s" % ("ON" if pbr else "OFF")]

    if "pc" in targets:
        log("== Compilando para PC (a primeira vez demora alguns minutos)")
        configure = ["cmake", "-S", ROOT, "-B", ROOT / "build"] + flags
        if not (ROOT / "build" / "CMakeCache.txt").exists():
            configure += ["-G", "Ninja" if shutil.which("ninja", path=env["PATH"]) else "MinGW Makefiles"]
        run(configure, log, env)
        run(["cmake", "--build", ROOT / "build", "--target", "tenchu_pc", "--parallel"], log, env)
        dest = out / "pc"
        dest.mkdir(exist_ok=True)
        shutil.copy2(ROOT / "build" / "tenchu_pc.exe", dest / "tenchu_pc.exe")
        extract_game(disc, dest / "disc", log, env)
        (dest / "jogar.bat").write_text('@echo off\r\ncd /d "%~dp0"\r\ntenchu_pc.exe --disc disc\r\npause\r\n',
                                        encoding="utf-8", newline="")
        log("PC pronto: %s" % (dest / "jogar.bat"))

    if "xbox360" in targets and backend == "docker":
        if subprocess.run(["docker", "image", "inspect", DOCKER_IMAGE], env=env, capture_output=True,
                          creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0)).returncode != 0:
            log("== Criando a imagem do compilador Xbox 360 (só na primeira vez; pode levar muito tempo)")
            run(["docker", "build", "-t", DOCKER_IMAGE, "-f", ROOT / "docker" / "Dockerfile.xsdk",
                 ROOT / "docker"], log, env)
        log("== Compilando o .xex")
        inner = ("cmake -S /work -B /work/build-x360 -G Ninja "
                 "-DCMAKE_TOOLCHAIN_FILE=/opt/xsdk/cmake/xsdk.cmake -DXSDK_TOOLCHAIN=/opt/xsdk-gcc "
                 "-DTARGET_XBOX360=ON -DCMAKE_BUILD_TYPE= " + " ".join(flags) +
                 " && cmake --build /work/build-x360")
        run(["docker", "run", "--rm", "-v", "%s:/work" % ROOT.as_posix(), DOCKER_IMAGE, "bash", "-c", inner],
            log, env)
    if "xbox360" in targets and backend == "wsl":
        build_wsl(distro, flags, log, env)

    if "xbox360" in targets:
        dest = out / "xbox360"
        dest.mkdir(exist_ok=True)
        shutil.copy2(ROOT / "build-x360" / "tenchu360.xex", dest / "tenchu360.xex")
        extract_game(disc, dest / "disc", log, env)
        if hd_text:
            install_hd_pictures(dest / "mods", log, env)
        if pbr:
            (dest / "mods" / "pbr").mkdir(parents=True, exist_ok=True)
            shutil.copy2(ROOT / "assets" / "pbr" / "luzes.txt", dest / "mods" / "pbr" / "luzes.txt")
            for normal in (ROOT / "assets" / "pbr").glob("*_n.tga"):
                if not (dest / "mods" / "pbr" / normal.name).exists():  # keep the person's own
                    shutil.copy2(normal, dest / "mods" / "pbr" / normal.name)
            tune = dest / "mods" / "pbr" / "ajustes.txt"
            if not tune.exists():  # keep what the person has already tuned
                shutil.copy2(ROOT / "assets" / "pbr" / "ajustes.txt", tune)
        log("Xbox 360 pronto: copie a pasta %s para o console" % dest)

    log("== Concluído.")


def gui():
    import tkinter as tk
    from tkinter import filedialog, scrolledtext

    win = tk.Tk()
    win.title("Tenchu Recomp: assistente de compilação")
    win.geometry("980x520")
    win.columnconfigure(1, weight=1)
    win.rowconfigure(5, weight=1)

    game, out, mingw = tk.StringVar(), tk.StringVar(), tk.StringVar()
    pc, x360 = tk.BooleanVar(value=True), tk.BooleanVar(value=False)
    buttons, debug = tk.BooleanVar(value=True), tk.BooleanVar(value=True)
    compiler = tk.StringVar(value="auto")
    hd_text = tk.BooleanVar(value=False)
    texture_pack = tk.BooleanVar(value=False)
    pbr = tk.BooleanVar(value=False)

    def folder_row(row, label, var):
        tk.Label(win, text=label, anchor="w").grid(row=row, column=0, sticky="w", padx=8, pady=4)
        tk.Entry(win, textvariable=var).grid(row=row, column=1, sticky="ew", pady=4)

        def pick():
            chosen = filedialog.askdirectory(parent=win)
            if chosen:
                var.set(chosen)

        tk.Button(win, text="Escolher…", command=pick).grid(row=row, column=2, padx=8)

    folder_row(0, "Pasta do jogo (.bin/.cue)", game)
    folder_row(1, "Pasta de saída", out)
    folder_row(2, "Pasta bin do MinGW (opcional)", mingw)

    opts = tk.Frame(win)
    opts.grid(row=3, column=0, columnspan=3, sticky="w", padx=8)
    for text, var in (("PC (Windows)", pc), ("Xbox 360 (.xex)", x360), ("Botões do Xbox nas telas", buttons),
                      ("Menu de debug", debug),
                      ("Texto HD: briefings e itens (360)", hd_text),
                      ("Troca de texturas (360)", texture_pack),
                      ("Iluminação experimental (360)", pbr)):
        tk.Checkbutton(opts, text=text, variable=var).pack(side="left", padx=(0, 14))
    tk.Label(opts, text="Compilador 360:").pack(side="left")
    tk.OptionMenu(opts, compiler, *BACKENDS).pack(side="left")

    log_box = scrolledtext.ScrolledText(win, state="disabled", font=("Consolas", 9))
    log_box.grid(row=5, column=0, columnspan=3, sticky="nsew", padx=8, pady=8)
    lines = queue.Queue()

    def drain():
        while not lines.empty():
            log_box.configure(state="normal")
            log_box.insert("end", lines.get() + "\n")
            log_box.see("end")
            log_box.configure(state="disabled")
        win.after(100, drain)

    def work(args):
        try:
            build(*args[:-4], log=lines.put, backend=args[-4], hd_text=args[-3], texture_pack=args[-2], pbr=args[-1])
        except (BuildError, OSError) as err:
            lines.put("ERRO: %s" % err)
        finally:
            win.after(0, lambda: start.configure(state="normal"))

    def on_start():
        start.configure(state="disabled")
        targets = [t for t, v in zip(TARGETS, (pc, x360)) if v.get()]
        args = (game.get(), out.get(), targets, buttons.get(), debug.get(), mingw.get() or None, compiler.get(), hd_text.get(), texture_pack.get(), pbr.get())
        threading.Thread(target=work, args=(args,), daemon=True).start()

    start = tk.Button(win, text="Compilar", command=on_start, width=18)
    start.grid(row=4, column=0, columnspan=3, pady=6)
    drain()
    win.mainloop()


def main():
    ap = argparse.ArgumentParser(description="Compila o Tenchu Recomp a partir do seu disco.")
    ap.add_argument("--game", help="pasta com o .bin/.cue, ou o próprio .bin (USA v1.1)")
    ap.add_argument("--out", help="pasta de saída")
    ap.add_argument("--target", choices=("pc", "xbox360", "both"), default="pc")
    ap.add_argument("--mingw", help="pasta bin do MinGW-w64, se não estiver no PATH")
    ap.add_argument("--hd-text", action="store_true", help="texto em alta resolução e imagens próprias nos menus (Xbox 360)")
    ap.add_argument("--texture-pack", action="store_true", help="permite capturar e trocar texturas do cenário (Xbox 360)")
    ap.add_argument("--pbr", action="store_true", help="iluminação experimental com mapas de normal (Xbox 360)")
    ap.add_argument("--compiler", choices=BACKENDS, default="auto", help="compilador do Xbox 360")
    ap.add_argument("--no-xbox-buttons", action="store_true", help="mantém os botões do PlayStation")
    ap.add_argument("--no-debug-menu", action="store_true", help="remove o menu de debug")
    args = ap.parse_args()
    if not args.game and not args.out:
        gui()
        return 0
    if not args.game or not args.out:
        ap.error("use --game e --out juntos (ou nenhum, para abrir a janela)")
    targets = list(TARGETS) if args.target == "both" else [args.target]
    try:
        build(args.game, args.out, targets, not args.no_xbox_buttons, not args.no_debug_menu, args.mingw,
              log=lambda line: print(line, flush=True), backend=args.compiler, hd_text=args.hd_text,
              texture_pack=args.texture_pack, pbr=args.pbr)
    except (BuildError, OSError) as err:
        print("ERRO: %s" % err, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
