# Tenchu: Stealth Assassins — recompilação estática (PC e Xbox 360 RGH)

Recompila o *Tenchu* de PS1 (**USA v1.1, `SLUS_007.06`**) para C++. **O objetivo principal é o Xbox 360:** gerar um `.xex` para consoles RGH. Como consequência, o mesmo código também gera um executável nativo para Windows.

**[Read in English](README.md)**

> [!IMPORTANT]
> **Este projeto fez uso massivo de inteligência artificial.** A maior parte do código, das ferramentas, das cenas no Blender, das imagens e desta documentação foi produzida por assistentes de programação com IA (como o Claude, da Anthropic), com uma pessoa dirigindo e testando. Muita coisa não passou por revisão humana: leia antes de confiar ou reutilizar.

> [!WARNING]
> **Nada aqui foi verificado num Xbox 360 físico.** Não há testes, fotos, vídeos nem medições de desempenho de um console real. Todos os testes e capturas são do emulador Xenia Canary (e da versão de PC). Considere o funcionamento no console como não comprovado.

**Este repositório não contém arquivos do jogo.** Nada de disco, código recompilado, texturas, modelos ou saves: tudo é gerado na sua máquina, a partir do seu próprio disco. O modo HD traz, porém, material baseado no jogo: frases em inglês e a história em japonês transcritas, e imagens renderizadas a partir dos cenários (ver **Aviso legal**).

![Fase 1 no port, sem mods à esquerda e com mods à direita](media/readme/gameplay-street.jpg)

## Não é um emulador

O código MIPS do jogo é **traduzido para C++ antes de compilar** (recompilação estática) e vira código nativo do PC ou do Xbox 360. Não há interpretador de CPU rodando.

O que o jogo esperava do hardware do PlayStation é reimplementado por um runtime próprio: a GPU desenha pela placa de vídeo do console, e o GTE, o SPU (som), o MDEC (vídeo) e as chamadas de BIOS são refeitos em código. A leitura do CD foi **removida**: o jogo lê arquivos direto.

## O que já vem no port

Vale para qualquer compilação, sem nenhum mod:

- Renderização em 720p no Xbox 360, com vértices precisos (PGXP, sem o tremor dos polígonos) e depth buffer
- Distância de visão estendida, com neblina
- Ícones de botões do Xbox no lugar dos do PlayStation (`--no-xbox-buttons` mantém os originais)
- "Press A to continue" no briefing, para dar tempo de ler
- Memory card em `.mcr`, salvo no armazenamento do console
- Vibração no Xbox 360 (ligue em *Options > Feedback*)
- Finais do jogo (`ENDING.EXE` também é recompilado)
- Roda a partir dos arquivos extraídos (pasta `disc`), sem precisar do `.bin` para jogar
- Sem a espera do drive: dados, músicas, vozes e vídeos são lidos dos arquivos
- Reamostragem de áudio melhor em efeitos, música e vídeos (`--linear-audio` volta à antiga)
- Menu de debug: imortal, matar com 1 golpe, liberar todos os itens (`--no-debug-menu` remove)

## Mods

Todos são **opcionais, escolhidos na compilação e desligados por padrão**. Sem eles, o jogo mantém o visual original.

| Mod | Opção | O que muda | Alvo |
|---|---|---|---|
| [Modo HD](#modo-hd-opcional-só-xbox-360) | `--hd-text` | Textos, fundos dos menus, pergaminho e introduções em alta resolução | Xbox 360 |
| [Troca de texturas](#troca-de-texturas-opcional-só-xbox-360) | `--texture-pack` | Captura as texturas do cenário e usa as suas no lugar | Xbox 360 |
| [Iluminação experimental](#iluminação-experimental-opcional-só-xbox-360) | `--pbr` | Mapas de normal, lanternas tremulando e luar | Xbox 360 |

## Comparações

À esquerda, o port **sem mods**; à direita, **com os três**. As capturas são do emulador Xenia Canary, não de um console, e o lado esquerdo já tem as melhorias acima (não é um PlayStation).

> As texturas de cenário HD que aparecem nas capturas de jogo **não vêm no repositório**, nem os mapas de normal da calçada e da rua. Vêm apenas os mapas do muro, que são feitos do zero. Sem arquivos seus, as texturas continuam as originais, com a iluminação e os mapas gerados automaticamente.

**Seleção de personagem**: sala refeita no Blender, nomes e botões redesenhados.

![Seleção de personagem](media/readme/character.jpg)

**Seleção de fases**: pergaminho em alta resolução e foto nova da fase. O mapa em HD da captura não vem no repositório; para usar o seu, veja [Modo HD](#modo-hd-opcional-só-xbox-360).

![Seleção de fases](media/readme/stage-select.jpg)

**Introdução da fase**: imagem noturna renderizada a partir do cenário, no lugar da cena original.

![Introdução da fase 1](media/readme/intro.jpg)

**Seleção de itens**: fundo novo, texto em alta resolução.

![Seleção de itens](media/readme/items.jpg)

**Briefing**: texto redesenhado com fonte em alta resolução.

![Briefing](media/readme/briefing.jpg)

**Jogo (fase 1)**: calçada, meio-fio, rua e muro com texturas novas, mapas de normal e lanternas.

![Início da fase 1](media/readme/gameplay-start.jpg)

![Rua da fase 1](media/readme/gameplay-street.jpg)

É um projeto em andamento, testado principalmente no Xenia Canary. Nem o port nem os mods foram verificados num console.

## Modo HD (opcional, só Xbox 360)

Compile com `--hd-text`. Briefings, descrições e nomes de itens, telas de seleção, pergaminho das fases e títulos são redesenhados em alta resolução; sem a opção, o jogo fica como o original.

O modo lê imagens da pasta `mods` ao lado do `.xex`. Sem o arquivo, o jogo mostra a imagem original.

O projeto traz em `assets/hd` fotos noturnas das dez fases (no pergaminho e nas introduções), o texto japonês das introduções em alta resolução (e em `.txt`), os fundos das seleções de item e de personagem e o pergaminho. Com o Pillow instalado (`pip install pillow`), o assistente as copia para `saida\xbox360\mods`. Para instalar à mão:

```powershell
python tools/install_pictures.py D:\saida\xbox360\mods
```

Para trocar por imagens suas, use os comandos abaixo, que gravam em `dist/xbox360/mods`:

| O que troca | Comando |
|---|---|
| Fundo da seleção de itens | `python tools/make_background.py sala.png` |
| Fundo da seleção de personagem | `python tools/make_background.py dojo.png dist/xbox360/mods/fundo_personagem.raw` |
| Mapa da seleção de fases | `python tools/make_background.py mapa.png dist/xbox360/mods/fundo_mapa.raw` |
| Pergaminho | `python tools/make_background.py pergaminho.png --scroll` |
| Foto de uma fase no pergaminho | `python tools/make_background.py foto.png --fase 1` |
| Imagem da introdução de uma fase | `python tools/make_background.py foto.png --intro 1` |
| Texto japonês da introdução | `python tools/make_intro_text.py texto.txt fonte.ttf 1` |

`--fase` usa o número da fase. `--intro` e o texto da introdução usam o número do arquivo do jogo, que nem sempre é o da fase:

| Fase | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 | 9 | 10 |
|---|---|---|---|---|---|---|---|---|---|---|
| Número | 1 | 2 | 3 | 10 | 11 | 4 | 5 | 6 | 7 | 8 |

No texto, cada linha é uma coluna, e a primeira é a da direita. A fonte não vem no projeto; uma de pincel japonesa de licença livre, como a Yuji Syuku, funciona bem.

## Troca de texturas (opcional, só Xbox 360)

Compile com `--texture-pack`. O jogo passa a reconhecer cada textura do cenário 3D pelo conteúdo e usa a sua versão quando houver um arquivo com o nome dela. Menus e imagens 2D ficam de fora (são do modo HD).

1. **Capturar:** crie o arquivo `mods/texturas/capturar.txt` ao lado do `.xex` e jogue. Cada textura vista é salva em `mods/texturas/capturadas` como TGA, e `lista.txt` diz o tamanho e a origem de cada uma. No console, se a pasta do jogo for só de leitura, vão para `hdd:\TenchuRecomp\texturas`. Depois, apague `capturar.txt`.
2. **Editar:** altere a imagem em qualquer editor e salve como **TGA de 32 ou 24 bits** em `mods/texturas`, com o mesmo nome. Largura e altura devem ser potências de dois (64, 128, 256...), até 1024; pode ser bem maior que a original.
3. **Jogar:** a substituta entra no lugar da original.

O nome tem duas partes, `desenho_paleta.tga`. O jogo usa o mesmo desenho com paletas diferentes: um arquivo só com a primeira parte (`desenho.tga`) vale para todas elas.

A transparência segue a do PS1: alfa 0 é invisível, 128 é semitransparente e 255 é sólido.

As imagens capturadas são do jogo: não as distribua.

## Iluminação experimental (opcional, só Xbox 360)

Compile com `--pbr` (liga junto a troca de texturas). É um **teste**, não um PBR completo: cada textura do cenário ganha um mapa de normal, e três lanternas mais o luar iluminam paredes, pisos e telhados, com um brilho especular simples. A luz pintada pelo jogo continua por baixo.

- **Lanternas:** posições em `mods/pbr/luzes.txt` (`x y z raio`, em unidades do jogo, y para baixo). O arquivo que acompanha o projeto (`assets/pbr/luzes.txt`) é da **fase 1**; nas outras fases só o luar atua.
- **Ajustes:** `mods/pbr/ajustes.txt` (modelo em `assets/pbr`) muda luz ambiente, cor e força das lanternas e do luar e o alcance, **com o jogo rodando**; o relevo e o brilho valem ao abrir o jogo.
- **Chama:** as lanternas tremulam (`chama` no `ajustes.txt`; 0 deixa a luz parada).
- **Mapas de normal:** gerados automaticamente. O material é estimado pelas cores e pelo veio: pedra ganha juntas fundas, madeira ganha veio e frestas, reboco e papel ficam quase lisos. Para usar o seu, salve `mods/pbr/<desenho>_n.tga`, com o nome da primeira parte da textura capturada.
- **Mapas que vêm no projeto:** só os do muro branco da fase 1 (`assets/pbr/*_n.tga`), feitos apenas com ruído por `tools/make_wall_normals.py`; o assistente os copia. Mapas calculados a partir das texturas do jogo, como os da calçada e da rua nas capturas, não são distribuídos.
- **Limites:** sem sombras; as normais do cenário são por triângulo; personagens e peças pequenas não recebem a luz. Não testado num console.

## Limitações conhecidas

- Os mods só existem no Xbox 360; o alvo PC é uma janela simples, sem eles.
- Nada foi verificado num console real.
- A iluminação é um teste: lanternas posicionadas só na fase 1, sem sombras, e personagens não recebem a luz.
- Com a iluminação, paredes longas e distantes podem mostrar faixas entre os polígonos. A causa ainda não foi investigada.
- As transcrições do japonês das introduções não foram revisadas por quem lê japonês.
- Não há tradução ainda.
- Há código para mostrar os itens do chão em 3D (`TENCHU_MOD_3D_ITEMS`), mas os modelos não são distribuídos, então essa opção não compila a partir do repositório.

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

`--target` aceita `pc`, `xbox360` ou `both`. Outras opções: `--compiler auto|docker|wsl` (compilador do Xbox 360), `--hd-text` (ver **Modo HD** acima), `--no-xbox-buttons`, `--no-debug-menu`, `--mingw <pasta bin>`.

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

Projeto de fãs, sem fins comerciais e sem vínculo com os detentores da marca. As imagens e os textos de `assets/hd`, assim como as frases transcritas no código, derivam do jogo, pertencem aos seus donos e serão retirados a pedido deles. *Tenchu* é marca e obra de seus respectivos donos; Xbox é marca da Microsoft e PlayStation, da Sony. Use apenas cópias que você possui legalmente. Material de terceiros está listado em [NOTICE](NOTICE).

As capturas de tela em `media/readme` mostram o jogo e pertencem, nessa parte, aos seus donos; também serão retiradas a pedido deles.

## Licença

O código deste projeto está sob a licença [MIT](LICENSE). Ela não cobre o jogo, `assets/hd` nem materiais de terceiros.
