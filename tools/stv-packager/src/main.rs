//! stv-packager — CLI v1.
//!
//! Usage:
//!   stv-packager <ISO> [OUTPUT] [--binary-dir DIR] [--force]
//!
//! The user only selects the ISO; the program validates it (G8ME01),
//! extracts it, and prepares a ready folder for a pendrive.
//! No network, no AI, no SSH.

use std::env;
use std::fs;
use std::io::{self, Write};
use std::path::PathBuf;
use std::process::ExitCode;

use stv_packager::{
    copy_binary, copy_port_files, default_output, extract_iso, instructions_txt, validate_iso,
    PackError,
};

fn print_err(e: &PackError) {
    match e {
        PackError::Io(io_e) => {
            eprintln!("ERRO / ERROR: {io_e}");
        }
        PackError::Msg(pt, en) => {
            eprintln!("ERRO: {pt}");
            eprintln!("ERROR: {en}");
        }
    }
}

fn usage() {
    eprintln!("Uso / Usage: stv-packager <ISO> [PASTA-DE-SAIDA] [--binary-dir DIR] [--force]");
    eprintln!("  <ISO>            sua ISO de Paper Mario TTYD (US, G8ME01) / your US G8ME01 ISO");
    eprintln!("  [PASTA-DE-SAIDA] pasta pronta para o pendrive (padrão: paper-mario-ttyd-stv2000)");
    eprintln!("  --binary-dir DIR pasta com ttyd-us e rel/gor.so (opcional / optional)");
    eprintln!("  --force          sobrescrever a pasta de saída se ela já existir");
}

fn prompt_iso() -> Option<String> {
    print!("Caminho da ISO / ISO path: ");
    let _ = io::stdout().flush();
    let mut line = String::new();
    io::stdin().read_line(&mut line).ok()?;
    let line = line.trim().to_string();
    if line.is_empty() {
        None
    } else {
        Some(line)
    }
}

fn run() -> Result<(), PackError> {
    let mut args = env::args().skip(1);
    let mut positional: Vec<String> = Vec::new();
    let mut binary_dir: Option<PathBuf> = None;
    let mut force = false;
    while let Some(a) = args.next() {
        match a.as_str() {
            "--binary-dir" => {
                binary_dir = Some(PathBuf::from(args.next().ok_or_else(|| {
                    PackError::Msg(
                        "Falta o valor de --binary-dir.".into(),
                        "Missing value for --binary-dir.".into(),
                    )
                })?));
            }
            "--force" => force = true,
            "-h" | "--help" => {
                usage();
                return Ok(());
            }
            other => positional.push(other.to_string()),
        }
    }

    let iso = match positional.first() {
        Some(p) => p.clone(),
        None => match prompt_iso() {
            Some(p) => p,
            None => {
                usage();
                return Err(PackError::Msg(
                    "Nenhuma ISO informada.".into(),
                    "No ISO given.".into(),
                ));
            }
        },
    };
    let iso_path = PathBuf::from(&iso);
    let output = positional
        .get(1)
        .map(PathBuf::from)
        .unwrap_or_else(default_output);

    println!("Validando a ISO... / Validating the ISO...");
    let info = validate_iso(&iso_path)?;
    println!(
        "ISO OK: G8ME01, {} bytes. / ISO OK: G8ME01, {} bytes.",
        info.file_len, info.file_len
    );

    if output.exists() {
        if force {
            fs::remove_dir_all(&output)?;
        } else {
            return Err(PackError::Msg(
                format!(
                    "A pasta de saída {} já existe. Apague-a ou use --force.",
                    output.display()
                ),
                format!(
                    "Output folder {} already exists. Delete it or use --force.",
                    output.display()
                ),
            ));
        }
    }
    fs::create_dir_all(&output)?;

    println!("Extraindo dados da ISO... / Extracting ISO data...");
    let data_dir = output.join("data");
    let stats = extract_iso(&iso_path, &data_dir, |files, bytes| {
        println!("  ... {files} arquivos, {bytes} bytes");
    })?;
    println!(
        "Extraído: {} arquivos, {} bytes. / Extracted: {} files, {} bytes.",
        stats.files, stats.bytes, stats.files, stats.bytes
    );

    let port_dir = output.join("port");
    copy_port_files(&port_dir)?;
    println!("Scripts do port copiados. / Port scripts copied.");

    match &binary_dir {
        Some(dir) => {
            let n = copy_binary(dir, &port_dir)?;
            println!("Binário copiado: ttyd-us + {n} módulos rel/*.so. / Binary copied: ttyd-us + {n} rel/*.so modules.");
        }
        None => {
            println!();
            println!("AVISO: nenhum binário incluído. / WARNING: no binary included.");
            println!("Falta ttyd-us + rel/*.so — compile o seu seguindo:");
            println!("See how to build yours at:");
            println!("  {}", stv_packager::BUILD_DOC);
            println!("Sem ele, o jogo não abre na caixa.");
        }
    }

    fs::write(output.join("COMO-COPIAR.txt"), instructions_txt(true))?;
    fs::write(output.join("HOW-TO-COPY.txt"), instructions_txt(false))?;
    println!();
    println!("Pronto! / Done!");
    println!("Pasta pronta para o pendrive: {}", output.display());
    println!("Leia COMO-COPIAR.txt para saber onde copiar cada parte na caixa.");
    println!("Read HOW-TO-COPY.txt for where each part goes on the box.");
    Ok(())
}

fn main() -> ExitCode {
    match run() {
        Ok(()) => ExitCode::from(0),
        Err(e) => {
            print_err(&e);
            ExitCode::from(1)
        }
    }
}
