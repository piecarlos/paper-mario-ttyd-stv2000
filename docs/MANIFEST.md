# MANIFEST — box files NOT in this repo

This file lists the files from the source STV-2000 box that are **not**
included in this repository, with their SHA-256 hashes, so you can verify
your own copy. Nothing listed here is distributed by this repo — the hashes
are for verification only.

Hashes were collected on the box on 2026-12-03 with `sha256sum`. File sizes
and dates are from the same box.

## Adaptation files — these ARE in the repo

For reference, the hashes of the adaptation files as they were on the box:

| File | SHA-256 |
| --- | --- |
| `ports/paper-mario-ttyd/launch.sh` | `ab3f1c1294a7aad2e53d1db6dd6e8d444a870ae7a6a59562274db4a1bb9c1753` |
| `ports/paper-mario-ttyd/gamecontrollerdb.txt` | `4296ca13171e716181afc50dbf7924103e525de45cfca63ef208459a8c83eb65` |

## The port binary — NOT in the repo

| File | Size | Modified | SHA-256 |
| --- | --- | --- | --- |
| `/storage/.local/ports/paper-mario-ttyd/ttyd-us` | 44,221,744 bytes | 2026-11-28 10:46 | `7c6685c4fdc1a506921f6ff514f66af9126d165162e094e58a33180a68a91e51` |

ARM aarch64 ELF, dynamically linked against `libSDL2` and `libGLESv2`,
with `debug_info`, not stripped.

Earlier builds kept on the box as backups (not in the repo, hashes not
collected — sizes and dates only):

| File | Size | Modified |
| --- | --- | --- |
| `ttyd-us.69fbd4b` | 44,835,520 bytes | 2026-11-27 15:23 |
| `ttyd-us.7e1d4a5` | 44,842,456 bytes | 2026-11-27 15:57 |
| `ttyd-us.4e3c024a` | 44,847,536 bytes | 2026-11-27 16:47 |
| `ttyd-us.5a99d70d` | 44,847,752 bytes | 2026-11-27 17:00 |
| `ttyd-us.64dd75de` | 44,891,064 bytes | 2026-11-27 20:51 |

## REL modules — NOT in the repo

29 modules in `/storage/.local/ports/paper-mario-ttyd/rel/`, all dated
2026-11-27 13:15–13:16, except `gor.so` (see the dialogue fix below).

| File | SHA-256 |
| --- | --- |
| `rel/aaa.so` | `db6fdae38193a86444d010ea23d6eb255cd8641977ec1a3103ec1e06e5edd15d` |
| `rel/aji.so` | `ee4cf2890b8377aed5688a0dbccab85a902dabab9148a92464e491182856a426` |
| `rel/bom.so` | `e3c54b5f060d07f2d139ad44707a009a92f406aacc60f3c01208079d7c56b372` |
| `rel/dmo.so` | `5bc64569f569e6248457853600285a72b217781faeccb820cfb2400cf4d993d5` |
| `rel/dou.so` | `1fc4ce1c85984a3ed0c30ae15212f9f1fa2cf03be5536bc7ed828f93e209fe82` |
| `rel/eki.so` | `e0a9b9152a957916ce43a675908b269c9c4f98e330858e3176ca120b6ff5d345` |
| `rel/end.so` | `3e29a1b59f777378dcb59d554dda21dfd1f7a68b24607e872a40f4a2fe423835` |
| `rel/gon.so` | `d69843f674437d80fd471a37fdc98efa0de773bc7ed781b13968bb515c83309a` |
| `rel/gor.so` | `52bd4eb02a56d3c4203ece9888c6baf92c2acbd95acd5315fe6232185e9851e5` |
| `rel/gra.so` | `256b9639bffd3cea41d37e36ef16eab3e82af1748c509f80e0124786256602c4` |
| `rel/hei.so` | `a23a7eaa50b817289bf5eb4aa2f863c954927cfebafb4e7b09863a5a4cd9b596` |
| `rel/hom.so` | `5834892be8050a5444459b95323106ae4d82b1387cb083cf90f908c89eb1cbad` |
| `rel/jin.so` | `a7ed7a28e45d14bde49f1fa078b651bb07021200f9bb3cbc9044c6928cd78b81` |
| `rel/jon.so` | `eebc55a868409b88887aae97641357a637a443b532ca2a8755379dfa598b10a6` |
| `rel/kpa.so` | `df080d94b2c96c3f8f8c35d681531e8bb363b469fd8d54d9339b992b3a11871d` |
| `rel/las.so` | `4ef87ab3181f7eb81e07fd2acd1ea7213c52b7efd33dbf6e8adfec5d03abb7ff` |
| `rel/moo.so` | `d7721f9083e2fe78f05198b19f166d2daf0d86cfaaa095b8cc686214afecc233` |
| `rel/mri.so` | `adc5607ead876e3967bf7966bce8672f556d2573c69977b1e57a8591bfe6cb11` |
| `rel/muj.so` | `ff37d579121ca2ca44d3a8157aad0e5c155b4d09decabe7411199e00a22d9e2e` |
| `rel/nok.so` | `503a2853b86b34f08d1ac374c3836f56b0ecf0e259a3060ef381b20d4b823ba8` |
| `rel/pik.so` | `c20208bc29afa11fef516112d4a6f3aec6288410e01e7eb58a235541e0029a92` |
| `rel/rsh.so` | `3430fe5021776f82541c33ed41e9401e0634eceb9c045c4004e6ecadd300e32a` |
| `rel/sys.so` | `1e30866be7efb0a4ce626290f6f6396b3ded6aa3e1c1b626054e3063d36de6bc` |
| `rel/tik.so` | `17dbdba4821a75b808114b35e0a6a16456db9a596164fb8cded496933f0f2cb4` |
| `rel/tou.so` | `ff7dde1c5b952c03a7e00e2988cf2bfa554080b0d4ea849026e0c42b75ecc91a` |
| `rel/tou2.so` | `c6cfe91b890866ccd7d4c061a3759ecbd84b7aa74ad3fa8b9a734ef75ef856d3` |
| `rel/usu.so` | `02232aa20221a0ba406c21e533f1a1a48bac963dbf7a3af494eeb5efefde6189` |
| `rel/win.so` | `1958208a5006316773c5604b2004cf8cfbfbbb8c554f18b66e5ebfb99646b883` |
| `rel/yuu.so` | `9a781555d0ead4ff5d22b63d2d4dedd999942a6da3241236d5505c452663dd22` |

### Dialogue fix — `gor.so`

- `rel/gor.so.before-dialog-fix`: 2,325,192 bytes, 2026-11-27 13:15.
  Hash not collected.
- `rel/gor.so` (current, above): 2,325,304 bytes, 2026-11-27 17:00.
  112 bytes changed in the dialogue fix.

## Game data — NOT in the repo

| Item | Location on the box | Size |
| --- | --- | --- |
| Extracted disc data | `/storage/roms/ports/paper-mario-ttyd/data/` | 591.8 MB, 3,205 files |
| `data/files/` | inside `data/` | — |
| `data/sys/` | inside `data/` | — |

## Saves and logs — NOT in the repo

| Item | Location on the box |
| --- | --- |
| Saves (`Achievements`, `AreaMaps`, `Stickers`, `USA`, `gameplus_us_file1.txt`, `gameplus_us_seen.txt`, `music`, `savestates`) | `/storage/.local/ports/paper-mario-ttyd/saves/` |
| Dialogue trace logs (`dialog-20261127_164840.log`, 180,758 bytes; `dialog-20261127_170615.log`, 189,413 bytes) | `/storage/.local/ports/paper-mario-ttyd/` |
| Port log | `/tmp/stv-paper-mario-ttyd-ports.log` |

## How to verify your own copy

On the box, over SSH:

```sh
cd /storage/.local/ports/paper-mario-ttyd
sha256sum ttyd-us rel/gor.so launch.sh gamecontrollerdb.txt
```

Compare the output with the hashes above. A mismatch means your build
differs from the one documented here — which is fine, but then the
performance and behaviour notes in the README may not apply exactly.
