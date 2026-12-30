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
import shutil
import subprocess
import sys
import threading

ROOT = pathlib.Path(__file__).resolve().parent.parent
DOCKER_IMAGE = "tenchu-xsdk"
TARGETS = ("pc", "xbox360")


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


def build(game, out, targets, buttons=True, debug_menu=True, mingw=None, log=print):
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
        need("docker", env, "Instale o Docker Desktop.")
        if subprocess.run(["docker", "info"], env=env, capture_output=True,
                          creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0)).returncode != 0:
            raise BuildError("O Docker não está em execução. Abra o Docker Desktop e tente de novo.")
    out.mkdir(parents=True, exist_ok=True)

    log("== Extraindo e recompilando o jogo: %s" % disc.name)
    pipeline = [sys.executable, "-u", ROOT / "tools" / "recomp_pipeline.py", "--bin", disc]
    if not buttons:
        pipeline.append("--no-xbox-buttons")
    run(pipeline, log, env)

    flags = ["-DENABLE_XBOX_BUTTON_TEXTURES=%s" % ("ON" if buttons else "OFF"),
             "-DTENCHU_DEBUG_MENU=%s" % ("ON" if debug_menu else "OFF")]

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
        (dest / "jogar.bat").write_text('@echo off\r\ncd /d "%~dp0"\r\ntenchu_pc.exe --disc "' +
                                        str(disc).replace("%", "%%") + '"\r\npause\r\n',
                                        encoding="utf-8", newline="")
        log("PC pronto: %s" % (dest / "jogar.bat"))

    if "xbox360" in targets:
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
        dest = out / "xbox360"
        dest.mkdir(exist_ok=True)
        shutil.copy2(ROOT / "build-x360" / "tenchu360.xex", dest / "tenchu360.xex")
        log("Copiando o seu disco para a pasta do Xbox (tenchu.bin)")
        if (dest / "tenchu.bin").resolve() != disc:
            shutil.copy2(disc, dest / "tenchu.bin")
        log("Xbox 360 pronto: copie a pasta %s para o console" % dest)

    log("== Concluído.")


def gui():
    import tkinter as tk
    from tkinter import filedialog, scrolledtext

    win = tk.Tk()
    win.title("Tenchu Recomp: assistente de compilação")
    win.geometry("780x520")
    win.columnconfigure(1, weight=1)
    win.rowconfigure(5, weight=1)

    game, out, mingw = tk.StringVar(), tk.StringVar(), tk.StringVar()
    pc, x360 = tk.BooleanVar(value=True), tk.BooleanVar(value=False)
    buttons, debug = tk.BooleanVar(value=True), tk.BooleanVar(value=True)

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
                      ("Menu de debug", debug)):
        tk.Checkbutton(opts, text=text, variable=var).pack(side="left", padx=(0, 14))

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
            build(*args, log=lines.put)
        except (BuildError, OSError) as err:
            lines.put("ERRO: %s" % err)
        finally:
            win.after(0, lambda: start.configure(state="normal"))

    def on_start():
        start.configure(state="disabled")
        targets = [t for t, v in zip(TARGETS, (pc, x360)) if v.get()]
        args = (game.get(), out.get(), targets, buttons.get(), debug.get(), mingw.get() or None)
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
              log=lambda line: print(line, flush=True))
    except (BuildError, OSError) as err:
        print("ERRO: %s" % err, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
