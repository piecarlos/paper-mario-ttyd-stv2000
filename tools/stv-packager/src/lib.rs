//! STV-2000 TTYD packager — core logic (pure std, no network, no AI).
//!
//! Validates a Paper Mario: The Thousand-Year Door (GameCube, US, G8ME01)
//! ISO, extracts `sys/boot.bin` + `files/...` from its FST exactly like
//! `tools/stream_iso_data.py` in piecarlos/paper-mario-ttyd-stv2000, and
//! assembles a ready folder for a pendrive.

use std::fs;
use std::io::{self, Read, Seek, SeekFrom, Write};
use std::path::{Path, PathBuf};

/// Game ID of the US disc, at offset 0 of boot.bin.
pub const EXPECTED_GAME_ID: &[u8; 6] = b"G8ME01";
/// Size of boot.bin (first bytes of the ISO).
pub const BOOT_BIN_LEN: usize = 0x440;
/// FST offset field inside boot.bin.
pub const FST_OFF_FIELD: usize = 0x424;
/// FST size field inside boot.bin.
pub const FST_SIZE_FIELD: usize = 0x428;

#[derive(Debug)]
pub enum PackError {
    Io(io::Error),
    /// Bilingual message: (pt-BR, English).
    Msg(String, String),
}

impl std::fmt::Display for PackError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            PackError::Io(e) => write!(f, "{e}"),
            PackError::Msg(pt, en) => write!(f, "{pt} / {en}"),
        }
    }
}

impl std::error::Error for PackError {}

impl From<io::Error> for PackError {
    fn from(e: io::Error) -> Self {
        PackError::Io(e)
    }
}

pub type Result<T> = std::result::Result<T, PackError>;

fn err(pt: &str, en: &str) -> PackError {
    PackError::Msg(pt.to_string(), en.to_string())
}

pub fn be32(b: &[u8], off: usize) -> u32 {
    u32::from_be_bytes([b[off], b[off + 1], b[off + 2], b[off + 3]])
}

/// Information read from the ISO header (boot.bin).
#[derive(Debug, Clone, Copy)]
pub struct IsoInfo {
    pub game_id: [u8; 6],
    pub fst_off: u64,
    pub fst_size: u64,
    pub file_len: u64,
}

/// Read and validate the ISO header. Returns the FST location.
pub fn validate_iso(path: &Path) -> Result<IsoInfo> {
    let mut f = fs::File::open(path)?;
    let file_len = f.metadata()?.len();
    if file_len < BOOT_BIN_LEN as u64 {
        return Err(err(
            "Arquivo muito pequeno para ser uma ISO de GameCube.",
            "File too small to be a GameCube ISO.",
        ));
    }
    let mut boot = [0u8; BOOT_BIN_LEN];
    f.read_exact(&mut boot)?;
    let mut game_id = [0u8; 6];
    game_id.copy_from_slice(&boot[0..6]);
    if &game_id != EXPECTED_GAME_ID {
        let got = String::from_utf8_lossy(&game_id).into_owned();
        return Err(err(
            &format!(
                "Esta ISO não é Paper Mario: The Thousand-Year Door (US, G8ME01). \
                 ID encontrado: {got:?}. Use a sua cópia americana do jogo (G8ME01)."
            ),
            &format!(
                "This ISO is not Paper Mario: The Thousand-Year Door (US, G8ME01). \
                 Found game ID: {got:?}. Use your own US copy of the game (G8ME01)."
            ),
        ));
    }
    let fst_off = be32(&boot, FST_OFF_FIELD) as u64;
    let fst_size = be32(&boot, FST_SIZE_FIELD) as u64;
    if fst_off == 0
        || fst_size < 12
        || fst_off.checked_add(fst_size).map_or(true, |end| end > file_len)
    {
        return Err(err(
            "A tabela de arquivos (FST) desta ISO está corrompida ou fora do arquivo.",
            "The file system table (FST) of this ISO is corrupt or outside the file.",
        ));
    }
    Ok(IsoInfo {
        game_id,
        fst_off,
        fst_size,
        file_len,
    })
}

#[derive(Debug, Clone)]
struct FstEntry {
    is_dir: bool,
    name: String,
    /// For files: data offset in the ISO. For dirs: end index (exclusive).
    val1: u32,
    /// For files: size. For dirs: end index (exclusive).
    val2: u32,
}

/// Parse the FST. Mirrors stream_iso_data.py: entry i is 12 bytes,
/// name table starts at cnt*12, names are NUL-terminated ASCII.
fn parse_fst(fst: &[u8]) -> Result<Vec<FstEntry>> {
    if fst.len() < 12 {
        return Err(err("FST muito pequena.", "FST too small."));
    }
    let cnt = be32(fst, 8) as usize;
    if cnt == 0 || cnt > 100_000 || cnt.checked_mul(12).map_or(true, |n| n > fst.len()) {
        return Err(err(
            "Número de entradas da FST inválido.",
            "Invalid FST entry count.",
        ));
    }
    let names_off = cnt * 12;
    let names = &fst[names_off..];
    let get_name = |off: usize| -> Result<String> {
        let end = names
            .iter()
            .skip(off)
            .position(|&b| b == 0)
            .map(|p| off + p)
            .unwrap_or(names.len());
        Ok(String::from_utf8_lossy(&names[off..end]).into_owned())
    };
    let mut entries = Vec::with_capacity(cnt);
    for i in 0..cnt {
        let e = &fst[i * 12..(i + 1) * 12];
        let is_dir = e[0] != 0;
        let name_off = ((e[1] as usize) << 16) | ((e[2] as usize) << 8) | (e[3] as usize);
        if name_off > names.len() {
            return Err(err(
                "Nome de arquivo inválido na FST.",
                "Invalid file name in the FST.",
            ));
        }
        let name = get_name(name_off)?;
        entries.push(FstEntry {
            is_dir,
            name,
            val1: be32(e, 4),
            val2: be32(e, 8),
        });
    }
    Ok(entries)
}

/// Reject paths that could escape the output folder.
fn safe_rel(rel: &str) -> Result<()> {
    if rel.is_empty()
        || rel.starts_with('/')
        || rel.contains('\\')
        || rel.split('/').any(|p| p == ".." || p == "." || p.is_empty())
    {
        return Err(err(
            &format!("Caminho inseguro na ISO: {rel:?}"),
            &format!("Unsafe path in the ISO: {rel:?}"),
        ));
    }
    Ok(())
}

/// Result of an extraction run.
#[derive(Debug, Default)]
pub struct ExtractStats {
    pub files: u64,
    pub bytes: u64,
}

/// Extract sys/boot.bin + files/... from `iso_path` into `data_dir`
/// (`data_dir/files/...` and `data_dir/sys/boot.bin`).
/// `progress` is called every 400 files with (files_done, bytes_done).
pub fn extract_iso<F>(iso_path: &Path, data_dir: &Path, mut progress: F) -> Result<ExtractStats>
where
    F: FnMut(u64, u64),
{
    let info = validate_iso(iso_path)?;
    let mut f = fs::File::open(iso_path)?;
    let mut boot = vec![0u8; BOOT_BIN_LEN];
    f.read_exact(&mut boot)?;
    let mut fst = vec![0u8; info.fst_size as usize];
    f.seek(SeekFrom::Start(info.fst_off))?;
    f.read_exact(&mut fst)?;
    let entries = parse_fst(&fst)?;

    let files_dir = data_dir.join("files");
    let sys_dir = data_dir.join("sys");
    fs::create_dir_all(&files_dir)?;
    fs::create_dir_all(&sys_dir)?;
    fs::write(sys_dir.join("boot.bin"), &boot)?;

    // Walk the FST with a directory stack, like stream_iso_data.py.
    let mut stack: Vec<(usize, String)> = Vec::new();
    let mut stats = ExtractStats::default();
    for i in 1..entries.len() {
        while let Some(&(end, _)) = stack.last() {
            if i >= end {
                stack.pop();
            } else {
                break;
            }
        }
        let e = &entries[i];
        let rel = if stack.is_empty() {
            e.name.clone()
        } else {
            let mut parts: Vec<&str> = stack.iter().map(|(_, n)| n.as_str()).collect();
            parts.push(&e.name);
            parts.join("/")
        };
        safe_rel(&rel)?;
        if e.is_dir {
            stack.push((e.val2 as usize, e.name.clone()));
            fs::create_dir_all(files_dir.join(&rel))?;
        } else {
            let out = files_dir.join(&rel);
            if let Some(parent) = out.parent() {
                fs::create_dir_all(parent)?;
            }
            let off = e.val1 as u64;
            let size = e.val2 as u64;
            if off.checked_add(size).map_or(true, |end| end > info.file_len) {
                return Err(err(
                    &format!("Arquivo fora da ISO: {rel}"),
                    &format!("File outside the ISO: {rel}"),
                ));
            }
            f.seek(SeekFrom::Start(off))?;
            let mut remaining = size;
            let mut out_f = fs::File::create(&out)?;
            let mut buf = [0u8; 1 << 20];
            while remaining > 0 {
                let chunk_len = (remaining as usize).min(buf.len());
                let n = f.read(&mut buf[..chunk_len])?;
                if n == 0 {
                    break;
                }
                out_f.write_all(&buf[..n])?;
                remaining -= n as u64;
            }
            stats.files += 1;
            stats.bytes += size;
            if stats.files % 400 == 0 {
                progress(stats.files, stats.bytes);
            }
        }
    }
    Ok(stats)
}

/// Copy the port scripts into `port_dir`.
/// Assets are embedded at compile time, so the binary is self-contained.
pub fn copy_port_files(port_dir: &Path) -> Result<()> {
    fs::create_dir_all(port_dir)?;
    fs::write(port_dir.join("launch.sh"), include_bytes!("../assets/launch.sh"))?;
    fs::write(
        port_dir.join("gamecontrollerdb.txt"),
        include_bytes!("../assets/gamecontrollerdb.txt"),
    )?;
    fs::write(
        port_dir.join("Paper Mario - The Thousand-Year Door.sh"),
        include_bytes!("../assets/ports-script.sh"),
    )?;
    fs::write(
        port_dir.join("emuelec_port_env.sh"),
        include_bytes!("../assets/emuelec_port_env.sh"),
    )?;
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        fs::set_permissions(port_dir.join("launch.sh"), fs::Permissions::from_mode(0o755))?;
        fs::set_permissions(
            port_dir.join("Paper Mario - The Thousand-Year Door.sh"),
            fs::Permissions::from_mode(0o755),
        )?;
    }
    Ok(())
}

/// Copy ttyd-us + rel/*.so from `binary_dir` into `port_dir`.
/// Returns the number of .so files copied.
pub fn copy_binary(binary_dir: &Path, port_dir: &Path) -> Result<usize> {
    let ttyd = binary_dir.join("ttyd-us");
    let gor = binary_dir.join("rel").join("gor.so");
    for p in [&ttyd, &gor] {
        let md = fs::metadata(p).map_err(|_| {
            err(
                &format!(
                    "Pasta de binário incompleta: não achei {} — é preciso ttyd-us e rel/gor.so.",
                    p.display()
                ),
                &format!(
                    "Binary folder incomplete: missing {} — ttyd-us and rel/gor.so are required.",
                    p.display()
                ),
            )
        })?;
        if md.len() == 0 {
            return Err(err(
                &format!("Arquivo vazio: {}", p.display()),
                &format!("Empty file: {}", p.display()),
            ));
        }
    }
    fs::copy(&ttyd, port_dir.join("ttyd-us"))?;
    let rel_in = binary_dir.join("rel");
    let rel_out = port_dir.join("rel");
    fs::create_dir_all(&rel_out)?;
    let mut n = 0;
    for entry in fs::read_dir(&rel_in)? {
        let entry = entry?;
        let p = entry.path();
        if p.extension().map_or(false, |e| e == "so") {
            fs::copy(&p, rel_out.join(entry.file_name()))?;
            n += 1;
        }
    }
    Ok(n)
}

/// Where a path inside the output folder goes on the box.
pub const BOX_DATA_DIR: &str = "/storage/roms/ports/paper-mario-ttyd/data";
pub const BOX_PORT_DIR: &str = "/storage/.local/ports/paper-mario-ttyd";
pub const BOX_SCRIPTS_DIR: &str = "/storage/roms/ports_scripts";
pub const BUILD_DOC: &str =
    "https://github.com/piecarlos/paper-mario-ttyd-stv2000/blob/main/docs/BUILDING-STV.md";

pub fn instructions_txt(pt: bool) -> String {
    if pt {
        format!(
            "Paper Mario: The Thousand-Year Door — STV-2000 — COMO COPIAR\n\
             ==============================================================\n\n\
             Esta pasta foi montada pelo stv-packager a partir da SUA ISO\n\
             (US, G8ME01). Não coloque esta pasta inteira na caixa: copie\n\
             cada parte para o lugar certo, com um pendrive.\n\n\
             1) Copie a pasta data/ para:\n\
             {BOX_DATA_DIR}\n\
             (ela contém files/ e sys/ extraídos da ISO)\n\n\
             2) Copie os arquivos da pasta port/ para:\n\
             {BOX_PORT_DIR}\n\
             (launch.sh, gamecontrollerdb.txt, ttyd-us e a pasta rel/,\n\
             se o binário estiver incluído)\n\n\
             3) Copie o arquivo \"Paper Mario - The Thousand-Year Door.sh\"\n\
             para:\n\
             {BOX_SCRIPTS_DIR}\n\n\
             4) Copie emuelec_port_env.sh para:\n\
             /storage/.local/ports/emuelec_port_env.sh\n\n\
             5) Na caixa, abra o menu Ports do EmulationStation e jogue.\n\n\
             Controles: o EmuELEC já entende controles genéricos, não é\n\
             preciso configurar nada. O arquivo gamecontrollerdb.txt é\n\
             só um mapa extra para o GameSir Nova Lite.\n\n\
             Se faltar o binário (ttyd-us / rel/gor.so), o jogo não abre.\n\
             Veja como compilar o seu em:\n\
             {BUILD_DOC}\n"
        )
    } else {
        format!(
            "Paper Mario: The Thousand-Year Door — STV-2000 — HOW TO COPY\n\
             ==============================================================\n\n\
             This folder was built by stv-packager from YOUR OWN ISO\n\
             (US, G8ME01). Do not copy this whole folder to the box:\n\
             copy each part to the right place, with a pendrive.\n\n\
             1) Copy the data/ folder to:\n\
             {BOX_DATA_DIR}\n\
             (it holds files/ and sys/ extracted from the ISO)\n\n\
             2) Copy the files in port/ to:\n\
             {BOX_PORT_DIR}\n\
             (launch.sh, gamecontrollerdb.txt, ttyd-us and the rel/\n\
             folder, if the binary is included)\n\n\
             3) Copy \"Paper Mario - The Thousand-Year Door.sh\" to:\n\
             {BOX_SCRIPTS_DIR}\n\n\
             4) Copy emuelec_port_env.sh to:\n\
             /storage/.local/ports/emuelec_port_env.sh\n\n\
             5) On the box, open the Ports menu in EmulationStation and play.\n\n\
             Controllers: EmuELEC already understands generic controllers,\n\
             no setup needed. gamecontrollerdb.txt is only an extra\n\
             mapping for the GameSir Nova Lite.\n\n\
             If the binary is missing (ttyd-us / rel/gor.so), the game\n\
             will not start. See how to build yours at:\n\
             {BUILD_DOC}\n"
        )
    }
}

/// Output folder used when the user does not give one.
pub fn default_output() -> PathBuf {
    PathBuf::from("paper-mario-ttyd-stv2000")
}

#[cfg(test)]
mod tests {
    use super::*;

    /// Build a minimal synthetic GameCube ISO in memory.
    /// Layout: boot (0x440) | file data | FST.
    /// FST entries: root, hello.txt, sub/ (dir), sub/inner.bin.
    /// No real game data — all contents are invented here.
    pub fn synthetic_iso() -> Vec<u8> {
        let hello: &[u8] = b"Hello TTYD";
        let inner: &[u8] = &[1, 2, 3, 4];
        let boot_len = BOOT_BIN_LEN;
        let hello_off = boot_len as u32;
        let inner_off = hello_off + hello.len() as u32;
        let fst_off = inner_off + inner.len() as u32;

        // Names: root "" (offset 0), "hello.txt", "sub", "inner.bin".
        let mut names: Vec<u8> = vec![0];
        let hello_name_off = names.len();
        names.extend_from_slice(b"hello.txt\0");
        let sub_name_off = names.len();
        names.extend_from_slice(b"sub\0");
        let inner_name_off = names.len();
        names.extend_from_slice(b"inner.bin\0");

        // cnt = 4 entries: root, hello.txt, sub, inner.bin.
        let cnt: u32 = 4;
        let mut fst: Vec<u8> = Vec::new();
        let entry = |is_dir: u8, name_off: usize, v1: u32, v2: u32, fst: &mut Vec<u8>| {
            fst.push(is_dir);
            fst.extend_from_slice(&[(name_off >> 16) as u8, (name_off >> 8) as u8, name_off as u8]);
            fst.extend_from_slice(&v1.to_be_bytes());
            fst.extend_from_slice(&v2.to_be_bytes());
        };
        // root: dir, name "" , v1=0, v2=cnt
        entry(1, 0, 0, cnt, &mut fst);
        // hello.txt: file at hello_off, size hello.len()
        entry(0, hello_name_off, hello_off, hello.len() as u32, &mut fst);
        // sub: dir, end index 4
        entry(1, sub_name_off, 0, 4, &mut fst);
        // inner.bin: file at inner_off, size inner.len()
        entry(0, inner_name_off, inner_off, inner.len() as u32, &mut fst);
        fst.extend_from_slice(&names);
        // Patch cnt into the root entry (bytes 8..12 of the FST).
        fst[8..12].copy_from_slice(&cnt.to_be_bytes());

        let mut iso = vec![0u8; fst_off as usize + fst.len()];
        iso[0..6].copy_from_slice(b"G8ME01");
        iso[0x424..0x428].copy_from_slice(&fst_off.to_be_bytes());
        iso[0x428..0x42c].copy_from_slice(&(fst.len() as u32).to_be_bytes());
        iso[hello_off as usize..hello_off as usize + hello.len()].copy_from_slice(hello);
        iso[inner_off as usize..inner_off as usize + inner.len()].copy_from_slice(inner);
        iso[fst_off as usize..].copy_from_slice(&fst);
        iso
    }

    #[test]
    fn synthetic_iso_extracts_correct_files() {
        let dir = std::env::temp_dir().join("stv-packager-test-iso");
        let _ = fs::remove_dir_all(&dir);
        fs::create_dir_all(&dir).unwrap();
        let iso_path = dir.join("test.iso");
        fs::write(&iso_path, synthetic_iso()).unwrap();
        let data_dir = dir.join("out").join("data");
        let stats = extract_iso(&iso_path, &data_dir, |_, _| {}).unwrap();
        assert_eq!(stats.files, 2);
        assert_eq!(stats.bytes, 10 + 4);
        assert_eq!(fs::read(data_dir.join("sys/boot.bin")).unwrap().len(), BOOT_BIN_LEN);
        assert_eq!(
            fs::read(data_dir.join("files/hello.txt")).unwrap(),
            b"Hello TTYD"
        );
        assert_eq!(
            fs::read(data_dir.join("files/sub/inner.bin")).unwrap(),
            vec![1, 2, 3, 4]
        );
        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn wrong_game_id_is_refused() {
        let dir = std::env::temp_dir().join("stv-packager-test-bad");
        let _ = fs::remove_dir_all(&dir);
        fs::create_dir_all(&dir).unwrap();
        let mut iso = synthetic_iso();
        iso[0..6].copy_from_slice(b"G8ME99");
        let iso_path = dir.join("bad.iso");
        fs::write(&iso_path, iso).unwrap();
        let r = validate_iso(&iso_path);
        assert!(r.is_err(), "expected G8ME99 to be refused");
        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn corrupt_fst_is_refused() {
        let dir = std::env::temp_dir().join("stv-packager-test-corrupt");
        let _ = fs::remove_dir_all(&dir);
        fs::create_dir_all(&dir).unwrap();
        let mut iso = synthetic_iso();
        // Point the FST past the end of the file.
        iso[0x424..0x428].copy_from_slice(&0xFFFF_FFFFu32.to_be_bytes());
        let iso_path = dir.join("corrupt.iso");
        fs::write(&iso_path, iso).unwrap();
        assert!(validate_iso(&iso_path).is_err());
        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn port_files_are_embedded() {
        let dir = std::env::temp_dir().join("stv-packager-test-port");
        let _ = fs::remove_dir_all(&dir);
        fs::create_dir_all(&dir).unwrap();
        copy_port_files(&dir).unwrap();
        assert!(fs::read_to_string(dir.join("launch.sh"))
            .unwrap()
            .contains("ttyd-us"));
        assert!(dir.join("gamecontrollerdb.txt").exists());
        assert!(dir.join("Paper Mario - The Thousand-Year Door.sh").exists());
        assert!(dir.join("emuelec_port_env.sh").exists());
        let _ = fs::remove_dir_all(&dir);
    }
}
