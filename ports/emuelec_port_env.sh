#!/bin/sh
# Bootstrap padrao para ports no EmuELEC 4.3 (TV Box STV-2000 / S905W)

export HOME="${HOME:-/storage}"
export XDG_DATA_HOME="${XDG_DATA_HOME:-/storage/.local/share}"
export XDG_CONFIG_HOME="${XDG_CONFIG_HOME:-/storage/.config}"

# Configuracao base do GL4ES para Mali-450 (OpenGL ES 2.0)
export LIBGL_ES=2
export LIBGL_GL=21
export LIBGL_FB=0
export LIBGL_NOBANNER=1

# Configura GL4ES para apps SDL2 + OpenGL desktop (ex: MonoGame/FNA)
setup_gl4es_env() {
    local gl4es_dir="$1"
    export LIBGL_ES="${LIBGL_ES:-2}"
    export LIBGL_GL="${LIBGL_GL:-21}"
    export LIBGL_FB="${LIBGL_FB:-0}"
    export LIBGL_NOBANNER="${LIBGL_NOBANNER:-1}"
    export SDL_VIDEO_GL_DRIVER="${gl4es_dir}/libGL.so.1"
    export SDL_VIDEO_EGL_DRIVER="${gl4es_dir}/libEGL.so.1"
    export LD_LIBRARY_PATH="${gl4es_dir}${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
}

# Configura runtime .NET 6 ARM64 + libstdc++.so.6 (GCC 10 / GLIBCXX_3.4.26)
# Nota: NAO definir DOTNET_TieredCompilation=0 (penaliza tempo de boot na Cortex-A53)
setup_dotnet6_env() {
    local dotnet_dir="${1:-/storage/.local/runtimes/dotnet6}"
    local extra_libs="${2:-/storage/.local/runtimes/libs}"
    export DOTNET_ROOT="${dotnet_dir}"
    export DOTNET_SYSTEM_GLOBALIZATION_INVARIANT="${DOTNET_SYSTEM_GLOBALIZATION_INVARIANT:-1}"
    unset DOTNET_TieredCompilation
    export LD_LIBRARY_PATH="${extra_libs}${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
}

# Helper para montar runtimes .squashfs sem sujar /storage
mount_runtime() {
    local sqfs="$1"
    local mnt="$2"
    mkdir -p "$mnt"
    if ! grep -q " $mnt " /proc/mounts; then
        mount -t squashfs -o loop,ro "$sqfs" "$mnt"
    fi
}

umount_runtime() {
    local mnt="$1"
    if grep -q " $mnt " /proc/mounts; then
        umount "$mnt" 2>/dev/null || umount -l "$mnt" 2>/dev/null
    fi
}

# Helper para bind de pasta de save (substitui bind_directories do PortMaster)
bind_save_dir() {
    local target="$1"
    local source="$2"
    if [ -L "$target" ] && [ "$(readlink "$target")" = "$source" ]; then
        mkdir -p "$source"
        return
    fi
    if [ -e "$target" ] || [ -L "$target" ]; then
        printf 'Save path already exists; check or migrate it manually: %s\n' "$target" >&2
        return 1
    fi
    mkdir -p "$source" "$(dirname "$target")" || return
    ln -s "$source" "$target"
}

# Gerenciamento reutilizavel de ciclo de vida ALSA / EmulationStation para execucao externa (SSH/Console)
# Quando o ES esta ativo em segundo plano, ele segura o dispositivo ALSA. Esta funcao para o ES se
# necessario e registra trap EXIT/INT/TERM para restaura-lo mesmo em crash ou interrupcao.
_STV_ES_WAS_ACTIVE=0
acquire_audio_lifecycle() {
    if command -v systemctl >/dev/null 2>&1 && [ "$(systemctl is-active emustation 2>/dev/null)" = "active" ]; then
        _STV_ES_WAS_ACTIVE=1
        systemctl stop emustation 2>/dev/null || true
        sleep 1
        trap 'restore_audio_lifecycle' EXIT INT TERM
    fi
}

restore_audio_lifecycle() {
    if [ "${_STV_ES_WAS_ACTIVE}" = "1" ]; then
        _STV_ES_WAS_ACTIVE=0
        systemctl start emustation 2>/dev/null || true
    fi
}
