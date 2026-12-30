# Tenchu: Stealth Assassins — recompilação estática (PC e Xbox 360 RGH)

Recompila o *Tenchu* de PS1 (**USA v1.1, `SLUS_007.06`**) para C++ e gera um executável nativo para Windows ou um `.xex` para Xbox 360 RGH.

**[Read in English](README.en.md)**

> [!IMPORTANT]
> **A maior parte deste projeto foi desenvolvida por inteligência artificial** (assistentes de programação como o Claude, da Anthropic), com direção e testes de uma pessoa. Nem todo o código passou por revisão humana: leia antes de confiar nele ou reutilizá-lo.

**Este repositório não contém nada do jogo.** Nada de disco, código recompilado, texturas, modelos ou saves: tudo é gerado na sua máquina, a partir do seu próprio disco.

## O que tem

- Renderização em 720p no Xbox 360, com vértices precisos (PGXP) e depth buffer
- Distância de visão estendida, com neblina
- Ícones de botões do Xbox no lugar dos do PlayStation (opcional)
- Memory card em `.mcr`, salvo no armazenamento do console
- Vibração no Xbox 360 (ligue em *Options > Feedback*)
- Roda a partir dos arquivos extraídos (pasta `disc`), sem precisar do `.bin` para jogar
- **Sem emulação de CD-ROM:** dados, músicas, vozes e vídeos são lidos direto dos arquivos, sem a espera do drive
- Reamostragem de áudio de melhor qualidade em efeitos, música e vídeos (`--linear-audio` volta à antiga)
- Menu de debug (opcional): imortal, matar com 1 golpe, liberar todos os itens

É um projeto em andamento, testado principalmente na Missão 1 e no emulador Xenia Canary.

## Requisitos

| Para | Instale |
|---|---|
| Qualquer alvo | [Python 3](https://www.python.org/) e o seu disco em `.bin/.cue` |
| PC | [CMake](https://cmake.org/) e [MinGW-w64](https://www.mingw-w64.org/) (Ninja recomendado) |
| Xbox 360 | [Docker Desktop](https://www.docker.com/) **ou** [WSL](https://learn.microsoft.com/windows/wsl/install) com Debian 13 (`wsl --install -d Debian`) |

## Compilar

Dê dois cliques em `compilar.bat`, aponte a **pasta do jogo** e a **pasta de saída**, escolha o alvo e clique em *Compilar*.

Ou pela linha de comando:

```powershell
python tools/build.py --game "D:\meu-tenchu" --out "D:\saida" --target pc
```

`--target` aceita `pc`, `xbox360` ou `both`. Outras opções: `--compiler auto|docker|wsl` (compilador do Xbox 360), `--hd-text` (briefings e descrições de itens em alta resolução, só Xbox 360; aceita fundos próprios nas seleções de item, de personagem e de fase, ver `tools/make_background.py`), `--no-xbox-buttons`, `--no-debug-menu`, `--mingw <pasta bin>`.

A primeira compilação para Xbox 360 monta o compilador, e isso demora bastante. As seguintes são rápidas. Em `auto`, o assistente usa o que já estiver pronto.

No WSL, abra a distro uma vez antes, para criar o usuário. O assistente instala como root os pacotes que faltarem (`build-essential`, `cmake`, `ninja-build` e outros) e guarda o compilador em `~/xsdk-gcc`, dentro da distro.

## Jogar

- **PC:** `saida\pc\jogar.bat`. Os dados do jogo ficam em `saida\pc\disc`.
- **Xbox 360 / Xenia:** copie a pasta `saida\xbox360` (contém o `.xex` e a pasta `disc`) e execute `tenchu360.xex`.

Menu de debug: segure **LB + RB + Back** (no PC, **Q + E + Espaço**).

## Organização

| Pasta | Conteúdo |
|---|---|
| `runtime/` | Runtime do PS1 (CPU, GPU, GTE, SPU, BIOS), leitura do disco, substituições das rotinas do jogo e plataformas PC e Xbox 360 |
| `tools/` | Recompilador MIPS → C++, extração do disco e assistente de compilação |
| `tests/` | Testes unitários (`test_runtime` e `test_runtime_be`) |
| `docker/` | Ambiente do compilador Xbox 360, baseado no [xsdk](https://github.com/xenosworks/xsdk) |

## Aviso legal

Projeto de fãs, sem fins comerciais e sem vínculo com os detentores da marca. *Tenchu* é marca e obra de seus respectivos donos; Xbox é marca da Microsoft e PlayStation, da Sony. Use apenas cópias que você possui legalmente. Material de terceiros está listado em [NOTICE](NOTICE).

## Licença

O código deste projeto está sob a licença [MIT](LICENSE). Ela não cobre o jogo nem materiais de terceiros.
