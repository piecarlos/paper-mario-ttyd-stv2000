# Como compilar o port de Paper Mario: The Thousand-Year Door para a STV-2000

> **Read in English:** [BUILDING-STV.md](BUILDING-STV.md)

Este guia explica como compilar o binário `ttyd-us` e os módulos
`rel/*.so` para a STV-2000 a partir do código-fonte. É a metade que
faltava neste repo: o guia de instalação no [README](../README.pt-BR.md)
cobre os scripts de adaptação, este guia cobre a compilação do binário
do jogo.

## Leia primeiro — aviso honesto

**Este repo sozinho não compila o jogo.** Ele contém a adaptação
STV-2000 (o patch e o backend novo), mas não o jogo em si. Para
compilar você precisa de três coisas que não estão aqui:

1. o código-fonte do **Paper Cut** (veja abaixo);
2. **a sua própria cópia legalmente obtida** de *Paper Mario: The
   Thousand-Year Door* (GameCube, versão US, `G8ME01`) — os dados do
   jogo e a imagem do disco nunca são distribuídos aqui;
3. **um toolchain Clang de cross-compilação para ARM64** para o
   S905W. O toolchain usado no build de 28 de novembro de 2026 já
   foi **identificado e confirmado pelo próprio arquivo de
   toolchain: Zig 0.14.1, Clang 19.1.7 e LLD 19.1.7**, com o arquivo
   `work/zig-arm64.cmake` — uma cópia higienizada está neste repo em
   [`toolchains/zig-arm64.cmake.example`](../toolchains/zig-arm64.cmake.example)
   (o original continha os caminhos literais do Windows do autor, por
   isso ele é publicado como exemplo, com um placeholder `<WORK>` —
   ajuste para a sua própria pasta `work/`). Ele usa os wrappers
   `aarch64-clang.exe` / `aarch64-clang++.exe` em `work/bin/`, mira
   `aarch64-linux-gnu.2.29` com `-mcpu=cortex_a53`, e **não define
   `CMAKE_SYSROOT`** — o Zig fornece os headers e o suporte à glibc
   2.29 a partir da própria distribuição. As bibliotecas SDL2/GLESv2
   do alvo ficam em `work/link-libs`. O comando `cmake` completo de
   configuração agora está **confirmado pelo histórico de sessões
   do Antigravity**: o comando de configure foi rodado em 27 de
   novembro de 2026 às 17h09min51s UTC, e o
   `work/build-stv/CMakeCache.txt` foi lido em 28 de novembro de
   2026 às 22h14min06s UTC — e os valores recuperados são os mesmos
   da reconstrução anterior (`STV_SDL_INCLUDE` =
   `$PROJECT/toolchains/sm64-include`,
   `STV_KHR_INCLUDE` =
   `$PROJECT/toolchains/sm64-zig/smoke/khr`). O comando ainda não
   foi rodado de ponta a ponta de novo. Veja o passo 5 e
   [Toolchain — confirmado pelo arquivo](#toolchain--confirmado-pelo-arquivo)
   abaixo.

Se você só quer *instalar* um `ttyd-us` já compilado numa caixa igual,
não precisa deste guia — siga o [README](../README.pt-BR.md).

## Crédito ao projeto original

O port é construído sobre o **Paper Cut**, do LLCOOLT, um port nativo
de *Paper Mario: The Thousand-Year Door* (GameCube) para Windows,
macOS, Linux, iOS e Android:

- Repo original: <https://github.com/LLCOOLT/paper-cut>
- Decompilação na qual ele se baseia: <https://github.com/LLCOOLT/ttyd>
- Guia de build original:
  <https://github.com/LLCOOLT/paper-cut/blob/main/docs/BUILDING.md>

O trabalho STV-2000 deste repo foi desenvolvido sobre o commit
**`689aaff`** ("README and docs: a shorter README, the Paper Cut
banner, clearer names and wording", o `main` do dia 27 de novembro de
2026). **Use exatamente esse commit** — o patch abaixo foi verificado
aplicando limpo no `689aaff` (3 de dezembro de 2026), e ele *não*
aplica limpo no `main` atual do upstream (0.6.0), que já andou desde
então.

O próprio Paper Cut diz: "No game data is included. You need your own
copy of the game: Paper Cut runs from your disc image." Com o build
STV é igual: precisa do seu próprio disco, e ele lê os dados extraídos
(veja o passo 4).

Requisitos de build do upstream (do `docs/BUILDING.md`): Clang (os
RELs usam pragmas de seção que só o Clang entende), CMake 3.25+,
Ninja, Python 3 e as ferramentas do LLVM. O build STV usou **Zig
0.14.1, Clang 19.1.7 e LLD 19.1.7** (versões de Clang e LLD
confirmadas em três binários ARM64 preservados e pelo próprio arquivo
de toolchain), com o arquivo de toolchain `work/zig-arm64.cmake` —
uma cópia higienizada está neste repo em
[`toolchains/zig-arm64.cmake.example`](../toolchains/zig-arm64.cmake.example);
veja [Toolchain](#toolchain--confirmado-pelo-arquivo).

## O que a adaptação STV muda

O Paper Cut original renderiza com Aurora (WebGPU/Dawn + SDL3). Isso
não roda na STV-2000 (Mali-450, só OpenGL ES 2.0, 1 GB de RAM). A
adaptação troca o backend de vídeo/áudio por SDL2 + GLES 2.0 e adapta
o port ao mapa de memória fixo da caixa. Ela é:

- [`../patches/stv.patch`](../patches/stv.patch) — um patch sobre o
  upstream `689aaff`: **69 arquivos modificados** (3.000 inserções,
  106 remoções), gerado a partir da cópia de trabalho usada nos builds
  de 27 e 28 de novembro de 2026. O patch foi convertido das quebras
  de linha do Windows para LF, e um hunk em `rels/gor/src/gor_01.c`
  (a correção de diálogo de 27 de novembro — o evento da máfia espera
  o evento inline terminar antes do próximo movimento) teve as
  strings em japonês restauradas byte a byte a partir do upstream,
  porque a transferência do arquivo tinha embaralhado os caracteres.
  As linhas adicionadas não foram alteradas.
- [`../port/src/headless/stv/`](../port/src/headless/stv/) — o backend
  novo, 5 arquivos que não existiam no upstream: `stv_gx.c`,
  `stv_gx_tex.c`, `stv_sdl2.c`, `stv_savestate.c`, `stv_internal.h`.
  É a implementação do GX em GLES 2.0, a camada SDL2 de janela/áudio
  (ALSA), o EFB em 640×480 e os save states.

O patch adiciona a opção de CMake `TTYD_STV_GLES2` ("STV-2000 SDL2 +
GLES2 backend (with headless)"). Com ela ligada, o backend headless é
usado, os fontes em `stv/` entram na compilação, os save states são
habilitados, e o binário é linkado com `SDL2` + `GLESv2`, sem PIE e
com base de imagem fixa. No Linux aarch64 os RELs são mapeados numa
base fixa (`0x400000000`) e o snapheap em `0x300000000`.

## Passos do build

### 1. Clone o Paper Cut original, com submódulos, no commit 689aaff

```sh
git clone --recurse-submodules https://github.com/LLCOOLT/paper-cut.git
cd paper-cut
git checkout 689aaff
```

### 2. Aplique o patch STV

De dentro do checkout do `paper-cut`:

```sh
git apply /caminho/para/paper-mario-ttyd-stv2000/patches/stv.patch
```

Tem que aplicar sem erro e sem saída. Se o `git apply` reclamar de
falha, você não está no `689aaff` — confira com
`git log --oneline -1`.

### 3. Copie os fontes do backend STV

```sh
cp -r /caminho/para/paper-mario-ttyd-stv2000/port/src/headless/stv \
    port/src/headless/stv
```

Depois dos passos 2 e 3, o `git status --short` deve mostrar os 69
arquivos modificados do patch mais a pasta nova
`port/src/headless/stv/`.

### 4. Coloque os dados do seu próprio jogo

Você precisa da sua própria imagem de disco US (`G8ME01`). O build
STV lê os dados extraídos, não a ISO direto:

- `data/files/` e `data/sys/` — 591,8 MB na caixa.

Os dados **não** foram extraídos com o `tools/port/extract_disc.py`
do Paper Cut. Foram extraídos com um script Python próprio,
`stream_iso_data.py`, rodado em 27 de novembro de 2026 sobre a ISO
`Paper Mario - The Thousand-Year Door (USA).iso`: ele lê os primeiros
`0x440` bytes da ISO para gerar `sys/boot.bin`, lê os offsets da FST
(`0x424` / `0x428`) para extrair as entradas em `files/...` e envia
tudo em stream `tar` via SSH direto para a caixa:

```sh
tar xmof - -C '/storage/roms/ports/paper-mario-ttyd/data'
```

A execução enviou **3.557 entradas, código de saída 0** — que bate
com a contagem de 3.557 arquivos do README do port (o
`extract_disc.py` do Paper Cut só enumeraria 3.204 arquivos em
`files/` e 5 em `sys/`).
O script está neste repo, higienizado, em
[`tools/stream_iso_data.py`](../tools/stream_iso_data.py): a lógica
de extração não mudou, mas o endereço da caixa e a senha não estão
mais fixos no código — passe com `--host` / `--password` ou com as
variáveis de ambiente `STV_SSH_HOST` / `STV_SSH_PASSWORD` (nenhuma
senha é assumida por padrão; se nenhuma for dada, ela é pedida
interativamente). Ele precisa do módulo `console/ssh_client` da
pasta console do STV-2000-Port-Engine, que não está neste repo
(veja o comentário no cabeçalho do script). Uso, com a sua própria
ISO:

```sh
export STV_SSH_HOST=<ip-ou-host-da-caixa>
export STV_SSH_PASSWORD=<senha-ssh-da-caixa>
python3 tools/stream_iso_data.py "<ISO>" /storage/roms/ports/paper-mario-ttyd/data
```

Coloque as pastas `files/` e `sys/` extraídas onde o build espera os dados do
jogo (veja o `docs/BUILDING.md` do upstream para saber como o Paper
Cut localiza os dados do disco), e guarde uma cópia para a caixa: a
instalação final precisa delas em
`/storage/roms/ports/paper-mario-ttyd/data/` na caixa.

### 5. Configure e compile — ✅ valores de configure CONFIRMADOS pelo histórico de sessões

> **CONFIRMADO — pelo histórico de sessões do Antigravity.** O
> comando de configure abaixo foi recuperado dos transcripts das
> sessões, não reconstruído: o comando de configure foi rodado em
> 27 de novembro de 2026 às 17h09min51s UTC, e o
> `work/build-stv/CMakeCache.txt` foi lido em 28 de novembro de
> 2026 às 22h14min06s UTC. O que é **confirmado**: gerador Ninja,
> `Release`, `TTYD_VERSION=G8ME01`, `TTYD_BACKEND=headless`,
> `TTYD_STV_GLES2=ON`, e os caminhos
> `STV_SDL_INCLUDE=$PROJECT/toolchains/sm64-include` e
> `STV_KHR_INCLUDE=$PROJECT/toolchains/sm64-zig/smoke/khr` — os
> mesmos caminhos da reconstrução anterior, agora confirmados.
> O **comando de build é confirmado** (foi o comando registrado,
> rodado a partir da raiz do projeto):
>
> ```powershell
> cmake --build inbox/paper-mario-ttyd/work/build-stv --target ttyd -j 8
> ```
>
> O comando de configure em si **nunca foi rodado de ponta a ponta**
> de novo, então trate como confirmado pelo histórico, não como uma
> receita verificada por um rebuild novo. Se você reproduzir o
> build, por favor contribua com o `CMakeCache.txt` resultante de
> volta para este repo.

> Os caminhos abaixo usam placeholders: `$PROJECT` é a raiz do seu
> projeto (a pasta que contém `inbox/`), `$WORK` é
> `$PROJECT/inbox/paper-mario-ttyd/work`. Troque pelos seus próprios
> caminhos, e `<path-to-ninja.exe>` pelo caminho do seu binário Ninja.

```powershell
$PROJECT = '<PROJECT>'
$WORK = "$PROJECT/inbox/paper-mario-ttyd/work"
```

(O arquivo de toolchain em si está neste repo como
[`toolchains/zig-arm64.cmake.example`](../toolchains/zig-arm64.cmake.example):
copie para `$WORK/zig-arm64.cmake` e troque `<WORK>` pela sua própria
pasta `work/` antes de configurar.)

```powershell
cmake -S "$WORK/paper-cut" -B "$WORK/build-stv" -G Ninja `
  "-DCMAKE_TOOLCHAIN_FILE=$WORK/zig-arm64.cmake" `
  "-DCMAKE_MAKE_PROGRAM=<path-to-ninja.exe>" `
  -DCMAKE_BUILD_TYPE=Release `
  -DTTYD_VERSION=G8ME01 `
  -DTTYD_BACKEND=headless `
  -DTTYD_STV_GLES2=ON `
  "-DSTV_SDL_INCLUDE=$PROJECT/toolchains/sm64-include" `
  "-DSTV_KHR_INCLUDE=$PROJECT/toolchains/sm64-zig/smoke/khr" `
  "-DSTV_TARGET_LIBS=$WORK/link-libs"
```

Troque `$PROJECT` e `$WORK` acima pelos seus próprios caminhos. Depois compile com o
comando confirmado:

```powershell
cmake --build "$WORK/build-stv" --target ttyd -j 8
```

Entradas conhecidas do CMake (do patch — estas são verificadas; o
arquivo de toolchain agora também está no repo, veja acima):

| Variável | Significado |
| --- | --- |
| `TTYD_BACKEND=headless` | Usa o backend headless (o backend STV se conecta nele) |
| `TTYD_STV_GLES2=ON` | Liga o backend STV-2000 SDL2 + GLES2 |
| `TTYD_VERSION=G8ME01` | Versão US do jogo |
| `STV_SDL_INCLUDE` (opcional) | Pasta de includes do SDL2 do alvo |
| `STV_KHR_INCLUDE` (opcional) | Pasta de includes Khronos (GLES2) do alvo |
| `STV_TARGET_LIBS` (opcional) | Pasta de bibliotecas SDL2 / GLESv2 do alvo |

O que o patch faz o build fazer: define `TTYD_STV_GLES2=1` nos alvos
`ttyd`, `ttyd_dol` e `musyx_pc`, linka `SDL2` + `GLESv2`, define
`POSITION_INDEPENDENT_CODE OFF` e linka com
`-no-pie -Wl,--image-base=0x100000000 -Wl,--allow-shlib-undefined`.

### 6. Pegue os arquivos gerados

Um build com sucesso produz:

| Arquivo gerado | Vai para (na caixa) |
| --- | --- |
| `ttyd-us` (ELF ARM aarch64, ~44 MB) | `/storage/.local/ports/paper-mario-ttyd/ttyd-us` |
| `rel/*.so` (29 módulos, ex. `gor.so`) | `/storage/.local/ports/paper-mario-ttyd/rel/` |

Confira com o [`MANIFEST.md`](MANIFEST.md): o build de referência
de 28 de novembro de 2026 tem 44.221.744 bytes, SHA-256
`7c6685c4fdc1a506921f6ff514f66af9126d165162e094e58a33180a68a91e51`.
O seu build quase certamente vai ter um hash diferente (toolchain
diferente, data diferente) — o que importa é ser um ELF ARM aarch64,
linkado dinamicamente com `libSDL2` e `libGLESv2`, não x86_64 e não
um build para Box64.

### 7. Instale na caixa

Copie os arquivos gerados e os dados extraídos para a caixa e siga o
guia de instalação no [README](../README.pt-BR.md) (`sh install.sh`),
que instala o `launch.sh`, a configuração do controle e a entrada do
EmulationStation. O instalador confere se `ttyd-us`, `rel/gor.so` e
`data/files` + `data/sys` já existem na caixa, e aborta se faltar
algum.

## Variáveis de ambiente em tempo de execução

Defina antes de rodar o `launch.sh` (o README documenta os padrões):

| Variável | Efeito |
| --- | --- |
| `TTYD_STV_30FPS` | Trava em 30 FPS (padrão `1` no `launch.sh`) |
| `TTYD_STV_WALL_AUDIO` | Áudio "wall" STV ligado; `0` desliga |
| `TTYD_STV_DEBUG` | Saída extra de debug do STV |
| `TTYD_STV_NO_MAT_SORT` | Desliga a ordenação de materiais do STV |

## Toolchain — confirmado pelo arquivo

O toolchain do build de 28 de novembro de 2026 está confirmado pelo
próprio arquivo de toolchain (`work/zig-arm64.cmake` — cópia
higienizada neste repo em
[`toolchains/zig-arm64.cmake.example`](../toolchains/zig-arm64.cmake.example)):

- **Zig 0.14.1, Clang 19.1.7, LLD 19.1.7** — versões de Clang e LLD
  confirmadas em três binários ARM64 preservados.
- **Conteúdo do arquivo de toolchain** (higienizado — `<WORK>`
  substitui o caminho literal do Windows do autor; ajuste para a sua
  própria pasta `work/`):

  ```cmake
  set(CMAKE_SYSTEM_NAME Linux)
  set(CMAKE_SYSTEM_PROCESSOR aarch64)
  set(CMAKE_C_COMPILER "<WORK>/bin/aarch64-clang.exe")
  set(CMAKE_CXX_COMPILER "<WORK>/bin/aarch64-clang++.exe")
  set(CMAKE_AR "<WORK>/bin/aarch64-ar.exe" CACHE FILEPATH "")
  set(CMAKE_RANLIB "<WORK>/bin/aarch64-ranlib.exe" CACHE FILEPATH "")
  set(CMAKE_C_COMPILER_WORKS 1)
  set(CMAKE_CXX_COMPILER_WORKS 1)
  set(CMAKE_POSITION_INDEPENDENT_CODE ON)
  ```

  Ou seja: Linux/aarch64, compiladores e binutils em `work/bin/`
  (`aarch64-clang.exe`, `aarch64-clang++.exe`, `aarch64-ar.exe`,
  `aarch64-ranlib.exe`), nenhum teste de compilador é rodado
  (`CMAKE_*_COMPILER_WORKS 1`), e `CMAKE_POSITION_INDEPENDENT_CODE`
  está ON aqui (o patch desliga de novo para o alvo `ttyd`). Ele mira
  `aarch64-linux-gnu.2.29` com `-mcpu=cortex_a53`.
- **Sysroot:** o toolchain **não define `CMAKE_SYSROOT`**. O Zig
  fornece os headers e o suporte à glibc 2.29 a partir da própria
  distribuição, em
  `toolchains/sm64-zig/zig-x86_64-windows-0.14.1/lib`.
- **Bibliotecas do alvo:** as bibliotecas SDL2 e GLESv2 do port ficam
  em `work/link-libs` (`-DSTV_TARGET_LIBS`).
- **Valores de configure confirmados** (dos transcripts das sessões
  do Antigravity: o comando de configure rodado em 27 de novembro
  de 2026 às 17h09min51s UTC, e o `work/build-stv/CMakeCache.txt`
  lido em 28 de novembro de 2026 às 22h14min06s UTC): gerador Ninja,
  `Release`, `TTYD_VERSION=G8ME01`, `TTYD_BACKEND=headless`,
  `TTYD_STV_GLES2=ON`, `STV_SDL_INCLUDE` =
  `$PROJECT/toolchains/sm64-include` e `STV_KHR_INCLUDE` =
  `$PROJECT/toolchains/sm64-zig/smoke/khr`.
- **Comando de build confirmado:** `cmake --build
  inbox/paper-mario-ttyd/work/build-stv --target ttyd -j 8`, rodado
  a partir da raiz do projeto.

Ainda falta, para uma receita totalmente testada:

1. uma **execução do configure + build de ponta a ponta** com o
   comando confirmado, e o `CMakeCache.txt` resultante.

Essa agora é a única lacuna: o script de extração já está no repo
(higienizado, veja o passo 4). Enquanto (1) não for feito, um
iniciante tem uma árvore de fontes com o patch, um arquivo de
toolchain confirmado e um comando de configure confirmado pelo
histórico de sessões, mas ainda não um build verificado por um
rebuild novo. Se você reproduzir o build, por favor contribua com
o comando que funcionou e o `CMakeCache.txt` de volta para este
repo.

## Se der errado

- **`git apply` falha** — você não está no upstream `689aaff`. Rode
  `git log --oneline -1` dentro do `paper-cut`; tem que mostrar
  `689aaff`. Não tente forçar o patch no `main` atual do upstream.
- **`launch.sh` aborta na caixa** — ele confere `ttyd-us`,
  `gamecontrollerdb.txt` e `rel/gor.so`, e `data/files` + `data/sys`.
  A mensagem diz qual está faltando; coloque o arquivo no lugar e
  tente de novo.
- **Tela preta / sem áudio** — confira `TTYD_STV_30FPS`,
  `TTYD_STV_WALL_AUDIO` e o dispositivo ALSA (`plughw:0,0` na caixa
  de origem), e leia `/tmp/stv-paper-mario-ttyd-ports.log`.
- **Bug de diálogo** — a correção do `gor.so` de 27 de novembro de
  2026 está no patch (`rels/gor/src/gor_01.c`). Para rastrear
  diálogos, crie o marcador vazio `.capture-dialog` na pasta do port
  e rode uma vez; o `launch.sh` grava
  `dialog-<AAAAMMDD_HHMMSS>.log` com
  `TTYD_TRACE_DIALOG=1 TTYD_TRACE=2 TTYD_TRACE_EVERY=180
  TTYD_STV_DEBUG=1` e remove o marcador (veja o README).
- **Build falha nos RELs** — os RELs precisam dos pragmas de seção
  que só o Clang entende; compile com Clang, não com GCC (requisito
  do upstream).

## Licença e aviso legal

O patch STV e os fontes em `port/src/headless/stv/` neste repo são
trabalho de adaptação do próprio autor, compartilhados sob a licença
MIT como o resto do repo — ver [LICENSE](../LICENSE).

*Paper Mario: The Thousand-Year Door* é propriedade da Nintendo. Este
repo não é afiliado à Nintendo, ao LLCOOLT / Paper Cut, nem ao projeto
de decompilação de TTYD, não distribui o jogo nem nenhum arquivo dele,
e só funciona com uma cópia legalmente obtida por você. Use por sua
conta e risco.
