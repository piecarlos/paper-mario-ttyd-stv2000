# stv-packager

> **pt-BR abaixo / English below.**

## pt-BR

**O que é:** um programa simples (CLI, sem interface gráfica ainda) que
prepara *Paper Mario: The Thousand-Year Door* (GameCube, US) para a
STV-2000 a partir da **sua** ISO. O usuário só escolhe a ISO e pronto:
o programa valida, extrai e monta uma pasta pronta para levar no
pendrive até a caixa. Sem IA, sem rede, sem SSH, sem complicação.

**Como funciona (o caminho mais fácil):**

1. Você escolhe a ISO.
2. O programa confere se ela é mesmo a versão americana (G8ME01).
   Qualquer outro disco é recusado, com erro claro.
3. Ele extrai `sys/boot.bin` e `files/...` da ISO, igual ao
   `tools/stream_iso_data.py` do repo
   [paper-mario-ttyd-stv2000](https://github.com/piecarlos/paper-mario-ttyd-stv2000).
4. Monta a pasta de saída com os dados + os scripts do port.
5. Você copia o conteúdo do pendrive para os lugares certos na caixa,
   seguindo o `COMO-COPIAR.txt` que vem junto.

**Como rodar:**

```sh
cargo run -- <ISO> <PASTA-DE-SAIDA>
# exemplo:
cargo run -- "Paper Mario - The Thousand-Year Door (USA).iso" ./ttyd-stv2000
```

Se a ISO não for informada, o programa pergunta o caminho.
Opções:

- `--binary-dir DIR` — pasta com `ttyd-us` e `rel/gor.so` (o binário
  compilado por você). Se não for informada, a pasta é montada do
  mesmo jeito, mas com um aviso: sem o binário o jogo não abre.
  Veja como compilar o seu em
  [docs/BUILDING-STV.md](https://github.com/piecarlos/paper-mario-ttyd-stv2000/blob/main/docs/BUILDING-STV.md).
- `--force` — sobrescrever a pasta de saída se ela já existir.

**O que sai na pasta:**

```
<PASTA-DE-SAIDA>/
├── data/
│   ├── files/   (arquivos extraídos da ISO)
│   └── sys/boot.bin
├── port/
│   ├── launch.sh
│   ├── gamecontrollerdb.txt
│   ├── Paper Mario - The Thousand-Year Door.sh
│   ├── emuelec_port_env.sh
│   ├── ttyd-us          (só com --binary-dir)
│   └── rel/*.so         (só com --binary-dir)
├── COMO-COPIAR.txt
└── HOW-TO-COPY.txt
```

**Controles:** o EmuELEC já entende controles genéricos, não precisa
configurar nada. O `gamecontrollerdb.txt` é só um mapa extra para o
GameSir Nova Lite.

**Legal:** o programa não inclui o jogo, a ISO, o binário nem os dados
do disco. Você usa a sua própria cópia legalmente obtida do jogo.
O código-fonte é MIT.

**Testes:**

```sh
cargo test
```

Os testes montam uma ISO sintética mínima em memória (formato FST,
sem nenhum dado real do jogo) e conferem a extração, a recusa de
outro disco e de FST corrompida.

## English

**What it is:** a simple program (CLI, no GUI yet) that prepares
*Paper Mario: The Thousand-Year Door* (GameCube, US) for the STV-2000
from **your** ISO. The user just picks the ISO and that's it: the
program validates it, extracts it, and builds a folder ready to take
on a pendrive to the box. No AI, no network, no SSH, no fuss.

**How to run:**

```sh
cargo run -- <ISO> <OUTPUT>
```

**Output layout:** `data/files/` + `data/sys/boot.bin` (extracted from
the ISO), `port/` with the launch scripts (and `ttyd-us` + `rel/*.so`
only with `--binary-dir`), and `COMO-COPIAR.txt` / `HOW-TO-COPY.txt`
with the basic copy instructions for the box.

**Controllers:** EmuELEC already understands generic controllers, no
setup needed.

**Legal:** no game, ISO, binary or disc data is included. Use your own
legally obtained copy. Source code is MIT.

**Tests:** `cargo test` — builds a minimal synthetic GameCube ISO
in memory (FST format, no real game data) and checks extraction,
wrong-disc refusal and corrupt-FST refusal.
