![Paper Mario: The Thousand-Year Door — capa STV-2000: ilustração original em papel recortado de uma porta de papel entreaberta com luz dourada, sete estrelas de papel brilhando acima dela, colinas, nuvens e sol de papel, com o título "Thousand Year Door" numa faixa de papel — sem personagens, sem logos](cover.webp)

# Paper Mario: The Thousand-Year Door — STV-2000 / EmuELEC

Adaptação do port nativo de *Paper Mario: The Thousand-Year Door* (GameCube)
para a TV box **STV-2000**: Amlogic S905W, EmuELEC 4.3, Mali-450, 1 GB de RAM.

> **Read in English:** [README.md](README.md)
>
> **Capa:** ilustração original em papel recortado feita para este repo. Sem
> personagens, sem logos, sem assets do jogo — uma porta de papel,
> sete estrelas de papel, colinas, nuvens e sol de papel, com o título
> "Thousand Year Door" numa faixa de papel.

## O que este repo é — e o que ele não é

**É:**

- a camada de adaptação STV-2000 para um port nativo de TTYD que já existia:
  `launch.sh`, o script do EmulationStation em `ports/paper-mario-ttyd/`,
  a configuração do controle GameSir Nova Lite e o bootstrap compartilhado
  `ports/emuelec_port_env.sh` (GL4ES / Mali-450, runtimes .NET, ciclo de vida
  ALSA / EmulationStation);
- o passo a passo para instalar essa adaptação numa caixa igual;
- o código-fonte do build STV — [`patches/stv.patch`](patches/stv.patch)
  (69 arquivos alterados em relação ao Paper Cut original, commit
  `689aaff`) e o backend novo SDL2/GLES2 em
  [`port/src/headless/stv/`](port/src/headless/stv/) — para você
  compilar o binário `ttyd-us`; veja
  [docs/BUILDING-STV.pt-BR.md](docs/BUILDING-STV.pt-BR.md) (também em
  inglês: [docs/BUILDING-STV.md](docs/BUILDING-STV.md)).
  ✅ O toolchain e os valores de configure do guia de build agora
  estão confirmados (Zig 0.14.1 / Clang 19.1.7 / LLD 19.1.7 — uma
  cópia higienizada do arquivo de toolchain está em
  `toolchains/zig-arm64.cmake.example` — e os caminhos de include
  `STV_SDL_INCLUDE` / `STV_KHR_INCLUDE`, recuperados do histórico
  de sessões do Antigravity), e o script de extração da ISO está no
  repo (higienizado, `tools/stream_iso_data.py`). A única lacuna que
  resta é um rebuild de ponta a ponta para verificar a receita;
- o manifesto com os hashes SHA-256 dos arquivos da caixa, para conferir a
  sua própria cópia.

**Não é, e nunca vai conter:**

- o jogo, a ISO, os dados extraídos do disco (`data/files`, `data/sys`);
- o binário `ttyd-us` nem os módulos `rel/*.so` — compile a partir do
  código-fonte com [docs/BUILDING-STV.pt-BR.md](docs/BUILDING-STV.pt-BR.md);
- saves, logs de trace ou backups de binário;
- o código-fonte completo do Paper Cut original — ele não está neste
  repo, clone você mesmo (veja o guia de build). O que está aqui é a
  *adaptação* STV desse código (o patch e o backend novo), não o port
  inteiro.

Sem os seus próprios arquivos do jogo, nada aqui roda sozinho. Isso é
intencional.

## Hardware testado

| Item | Valor |
| --- | --- |
| Caixa | STV-2000 (TV box) |
| SoC | Amlogic S905W rev e (Gxbb) |
| CPU | 4x Cortex-A53, AArch64 |
| GPU | Mali-450 MP, `/dev/mali`, sem `/dev/dri` |
| RAM | 1 GB no total, 833 MiB usáveis |
| Sistema | EmuELEC 4.3 / CoreELEC 9.2, kernel Linux 3.14.29 |
| Vídeo | SDL `mali`, OpenGL ES 2.0, saída 1280x720, EFB 640x480 |
| Áudio | ALSA `plughw:0,0` |
| Controle | GameSir Nova Lite XInput |
| Armazenamento | `/storage` 1,9 GB (537 MB livres na caixa de origem), `/storage/roms` 10,6 GB |

O binário usado na caixa é um ELF ARM aarch64 de 64 bits, ligado
dinamicamente a `libSDL2` e `libGLESv2`, com `debug_info`, não stripado.
Não é um build x86_64 e não roda com Box64 — é nativo ARM.

## Layout

```
.
├── README.md
├── README.pt-BR.md
├── LICENSE
├── .gitignore
├── install.sh                     # instala só a adaptação, na caixa
├── cover.webp                     # capa original em papel recortado
├── docs/
│   ├── BUILDING-STV.md            # como compilar o ttyd-us (EN)
│   ├── BUILDING-STV.pt-BR.md      # como compilar o ttyd-us (pt-BR)
│   └── MANIFEST.md                # arquivos da caixa que NÃO estão no repo, com SHA-256
├── patches/
│   └── stv.patch                  # mudanças STV vs Paper Cut original 689aaff (69 arquivos)
├── toolchains/
│   └── zig-arm64.cmake.example    # toolchain ARM64 higienizado (Zig 0.14.1 / Clang 19.1.7)
├── tools/
│   ├── stream_iso_data.py         # script higienizado de extração da ISO (envia FST + boot.bin por SSH)
│   └── stv-packager/              # empacotador em Rust: ISO -> pasta pronta para o pendrive (veja abaixo)
├── port/
│   └── src/headless/stv/          # backend novo SDL2/GLES2 (stv_gx.c, stv_sdl2.c, ...)
└── ports/
    ├── emuelec_port_env.sh        # bootstrap compartilhado (GL4ES, .NET, ALSA/ES)
    └── paper-mario-ttyd/
        ├── launch.sh              # lança ttyd-us com o ambiente STV-2000
        ├── gamecontrollerdb.txt   # GameSir Nova Lite XInput
        └── ports-script.sh        # entrada do EmulationStation ("Paper Mario - The Thousand-Year Door.sh")
```

Na caixa, os caminhos são:

| Arquivo do repo | Destino na caixa |
| --- | --- |
| `ports/paper-mario-ttyd/launch.sh` | `/storage/.local/ports/paper-mario-ttyd/launch.sh` |
| `ports/paper-mario-ttyd/gamecontrollerdb.txt` | `/storage/.local/ports/paper-mario-ttyd/gamecontrollerdb.txt` |
| `ports/paper-mario-ttyd/ports-script.sh` | `/storage/roms/ports_scripts/Paper Mario - The Thousand-Year Door.sh` |
| `ports/emuelec_port_env.sh` | `/storage/.local/ports/emuelec_port_env.sh` |

Arquivos que você precisa ter na caixa, **fora** deste repo:

| Arquivo | Local na caixa |
| --- | --- |
| `ttyd-us` | `/storage/.local/ports/paper-mario-ttyd/ttyd-us` |
| `rel/*.so` (29 módulos, ex. `gor.so`) | `/storage/.local/ports/paper-mario-ttyd/rel/` |
| Dados extraídos do seu disco (591,8 MB, 3.205 arquivos) | `/storage/roms/ports/paper-mario-ttyd/data/` (`files/` + `sys/`) |
| Saves | `/storage/.local/ports/paper-mario-ttyd/saves/` (criado pelo `launch.sh`) |

## Pré-requisitos

1. Uma caixa STV-2000 / S905W com EmuELEC 4.3, com SSH habilitado
   (usuário `root`, na rede local).
2. O seu próprio disco de *Paper Mario: The Thousand-Year Door* (GameCube,
   versão US) e os dados extraídos dele em
   `/storage/roms/ports/paper-mario-ttyd/data/`, com as pastas `files/` e
   `sys/`. Nenhum dado do jogo é distribuído aqui.
3. O seu próprio `ttyd-us` (ARM aarch64) e os módulos `rel/*.so`,
   construídos a partir do código-fonte do Paper Cut mais o patch STV
   deste repo — veja
   [docs/BUILDING-STV.pt-BR.md](docs/BUILDING-STV.pt-BR.md) — colocados
   em `/storage/.local/ports/paper-mario-ttyd/`.
   O `launch.sh` confere a presença de `ttyd-us`, `gamecontrollerdb.txt` e
   `rel/gor.so` antes de rodar, e aborta se faltar algum.
4. Um controle compatível — o mapeamento incluído é do GameSir Nova Lite.
   Outro controle precisa de outra linha em `gamecontrollerdb.txt`.

## Instalação

Na caixa, via SSH:

```sh
# 1. Copie este repo para a caixa (ou só a pasta ports/)
# 2. Rode o instalador a partir da raiz do repo:
sh install.sh

# Para ver o que seria feito, sem mudar nada:
sh install.sh --dry-run
```

O `install.sh` só copia os arquivos de adaptação. Ele **verifica antes**
se `ttyd-us`, `rel/gor.so` e `data/files` + `data/sys` já existem na caixa
e aborta se faltar algum — ele não copia, baixa nem gera nenhum dado do
jogo. Arquivos existentes são salvos como `.bak-<data-hora>` antes de
serem substituídos.

Instalação manual, se preferir:

```sh
cp ports/paper-mario-ttyd/launch.sh /storage/.local/ports/paper-mario-ttyd/launch.sh
cp ports/paper-mario-ttyd/gamecontrollerdb.txt /storage/.local/ports/paper-mario-ttyd/gamecontrollerdb.txt
cp ports/paper-mario-ttyd/ports-script.sh "/storage/roms/ports_scripts/Paper Mario - The Thousand-Year Door.sh"
cp ports/emuelec_port_env.sh /storage/.local/ports/emuelec_port_env.sh
chmod +x /storage/.local/ports/paper-mario-ttyd/launch.sh
```

Depois, abra o jogo pelo menu Ports do EmulationStation. O log fica em
`/tmp/stv-paper-mario-ttyd-ports.log`.

## O empacotador — o jeito mais fácil de preparar a pasta do jogo

`tools/stv-packager/` é um programinha em Rust (sem interface ainda, sem IA, sem rede, sem SSH) que prepara a pasta do jogo a partir da sua própria ISO, pronta para levar no pendrive até a caixa:

```sh
cd tools/stv-packager
cargo run -- "<ISO>" <SAIDA> [--binary-dir DIR]
```

Ele confere se a ISO é a versão US (G8ME01) e recusa qualquer outro disco, extrai `data/files/` + `data/sys/` e monta a pasta de saída com os scripts do port e um `COMO-COPIAR.txt` / `HOW-TO-COPY.txt` dizendo onde copiar cada parte na caixa. Controles genéricos funcionam direto — o EmuELEC já entende eles. Com `--binary-dir` (uma pasta com o seu próprio `ttyd-us` e `rel/*.so` já compilados) ele copia o binário junto; sem ele, prepara os dados e os scripts do mesmo jeito e avisa que ainda falta o binário (veja `docs/BUILDING-STV.pt-BR.md`). Detalhes em `tools/stv-packager/README.md`.

## Variáveis de ambiente

Todas podem ser definidas antes de rodar o `launch.sh`:

| Variável | Padrão | Efeito |
| --- | --- | --- |
| `TTYD_DATA_DIR` | `/storage/roms/ports/paper-mario-ttyd/data` | Pasta com `files/` e `sys/` extraídos do disco |
| `TTYD_USER_DIR` | `<port>/saves` | Pasta de saves |
| `TTYD_STV_30FPS` | `1` | Trava em 30 FPS |
| `TTYD_STV_WALL_AUDIO` | `1` | Áudio “wall” STV ligado; `0` desliga |
| `SDL_AUDIODRIVER` | `alsa` | Driver de áudio SDL |
| `AUDIODEV` | `plughw:0,0` | Dispositivo ALSA |

O `launch.sh` ainda define, fixo: `SDL_VIDEODRIVER=mali`, limpa
`SDL_VIDEO_GL_DRIVER` e `SDL_VIDEO_EGL_DRIVER`, e exporta a configuração
do controle a partir de `gamecontrollerdb.txt`.

## Modo de trace de diálogo

Para depurar diálogos, crie o marcador vazio `.capture-dialog` na pasta
do port e rode o jogo uma vez:

```sh
touch /storage/.local/ports/paper-mario-ttyd/.capture-dialog
```

Na próxima execução o `launch.sh` grava o log em
`dialog-<AAAAMMDD_HHMMSS>.log` dentro da pasta do port, com
`TTYD_TRACE_DIALOG=1 TTYD_TRACE=2 TTYD_TRACE_EVERY=180 TTYD_STV_DEBUG=1`,
e remove o marcador. Os logs de trace **não** vão para o repo.

## Histórico — 27 e 28 de novembro de 2026

A adaptação foi iterada na caixa em dois dias, e essa iteração é parte do
que o repo documenta:

- **27/11, 15h23–20h51:** 5 builds de `ttyd-us` (44,8 MB cada, sufixos
  `.69fbd4b`, `.7e1d4a5`, `.4e3c024a`, `.5a99d70d`, `.64dd75de`) e 3
  versões de `launch.sh`, incluindo `launch.sh.before-dialog`.
- **27/11, 17h00:** correção de diálogo no módulo `gor.so` — o arquivo
  passou de 2.325.192 bytes (`gor.so.before-dialog-fix`, 13h15) para
  2.325.304 bytes (`gor.so`, 17h00). Dois logs de trace de diálogo foram
  gerados nesse dia (`dialog-20261127_164840.log`,
  `dialog-20261127_170615.log`).
- **28/11, 10h46:** build corrente de `ttyd-us`, 44.221.744 bytes,
  SHA-256 `7c6685c4fdc1a506921f6ff514f66af9126d165162e094e58a33180a68a91e51`
  (ver [docs/MANIFEST.md](docs/MANIFEST.md)).

Os logs de trace da caixa registram, nos frames iniciais, 60,0 fps com
saída 1280x720 e EFB 640x480, em OpenGL ES 2.0 / Mali-450 MP. Isso é uma
medição de trace, não uma promessa de desempenho — o padrão do lançamento
é a trava de 30 FPS (`TTYD_STV_30FPS=1`).

## Licença e aviso legal

Os scripts deste repo estão sob a licença MIT — ver [LICENSE](LICENSE).

*Paper Mario: The Thousand-Year Door* é propriedade da Nintendo. Este repo
não é afiliado à Nintendo nem ao projeto de decompilação/recompilação de
TTYD, não distribui o jogo nem nenhum arquivo dele, e só funciona com uma
cópia legalmente obtida por você. Use por sua conta e risco.
