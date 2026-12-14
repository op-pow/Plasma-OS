#!/usr/bin/env bash
# Dependency check + auto-install for the PlasmaOS scripts.
#
# Sourced (or run) by run-qemu.sh and friends: finds missing tools, maps them
# to packages for whatever package manager this machine has, and installs them.
#
#   ./scripts/deps.sh                 # check + install what run-qemu.sh needs
#   ./scripts/deps.sh qemu make       # check + install just these
#   PLASMA_NO_INSTALL=1 ./scripts/deps.sh   # report only, never touch the box
#   PLASMA_DRY_RUN=1 ./scripts/deps.sh      # print the install command only
set -uo pipefail

# logical dep -> command to look for (empty = handled specially below)
plasma_dep_cmd() {
    case "$1" in
        qemu)     echo qemu-system-x86_64 ;;
        make)     echo make ;;
        clang)    echo clang ;;
        lld)      echo lld-link ;;
        xorriso)  echo xorriso ;;
        mtools)   echo mformat ;;
        python3)  echo python3 ;;
        qemu-img) echo qemu-img ;;
        cc)       echo cc ;;
        ovmf)     echo "" ;;   # checked as a file, see plasma_have_ovmf
        *)        echo "$1" ;;
    esac
}

plasma_have_ovmf() {
    [ -f /usr/share/OVMF/OVMF_CODE_4M.fd ] && return 0
    [ -f /usr/share/edk2/x64/OVMF_CODE.4m.fd ] && return 0
    [ -f /usr/share/edk2-ovmf/x64/OVMF_CODE.fd ] && return 0
    [ -f /usr/share/ovmf/x64/OVMF_CODE.fd ] && return 0
    return 1
}

plasma_dep_have() {
    if [ "$1" = ovmf ]; then
        plasma_have_ovmf
    else
        command -v "$(plasma_dep_cmd "$1")" >/dev/null 2>&1
    fi
}

plasma_pm() {
    if   command -v pacman >/dev/null 2>&1; then echo pacman
    elif command -v apt-get >/dev/null 2>&1; then echo apt
    elif command -v dnf >/dev/null 2>&1; then echo dnf
    elif command -v zypper >/dev/null 2>&1; then echo zypper
    elif command -v apk >/dev/null 2>&1; then echo apk
    elif command -v xbps-install >/dev/null 2>&1; then echo xbps
    else echo ""
    fi
}

# logical dep -> package name for a package manager family
plasma_pkg() {
    local fam=$1 dep=$2
    case "$fam:$dep" in
        pacman:qemu)     echo qemu-desktop ;;
        pacman:ovmf)     echo edk2-ovmf ;;
        pacman:lld)      echo lld ;;
        apt:qemu)        echo qemu-system-x86 ;;
        apt:qemu-img)    echo qemu-utils ;;
        apt:ovmf)        echo ovmf ;;
        apt:mtools)      echo mtools ;;
        apt:lld)         echo lld ;;
        apt:python3)     echo python3 ;;
        apt:cc)          echo gcc ;;
        dnf:qemu)        echo qemu-system-x86 ;;
        dnf:qemu-img)    echo qemu-img ;;
        dnf:ovmf)        echo edk2-ovmf ;;
        dnf:lld)         echo lld ;;
        zypper:qemu)     echo qemu-x86 ;;
        zypper:qemu-img) echo qemu-tools ;;
        zypper:ovmf)     echo ovmf ;;
        zypper:lld)      echo lld ;;
        zypper:cc)       echo gcc ;;
        apk:qemu)        echo qemu-system-x86_64 ;;
        apk:qemu-img)    echo qemu-img ;;
        apk:ovmf)        echo ovmf ;;
        apk:cc)          echo gcc ;;
        xbps:qemu)       echo qemu ;;
        xbps:qemu-img)   echo qemu-img ;;
        xbps:ovmf)       echo ovmf ;;
        xbps:mtools)     echo mtools ;;
        xbps:lld)        echo lld ;;
        *)               echo "$dep" ;;
    esac
}

plasma_install_cmd() {
    local fam=$1; shift
    case "$fam" in
        pacman) echo "pacman -S --needed --noconfirm $*" ;;
        apt)    echo "env DEBIAN_FRONTEND=noninteractive apt-get install -y $*" ;;
        dnf)    echo "dnf install -y $*" ;;
        zypper) echo "zypper --non-interactive install $*" ;;
        apk)    echo "apk add $*" ;;
        xbps)   echo "xbps-install -Sy $*" ;;
    esac
}

# Turn missing logical deps into an install command (empty if nothing to do).
plasma_install_line() {
    local fam=$1; shift
    local pkgs="" dep p
    for dep in "$@"; do
        p=$(plasma_pkg "$fam" "$dep")
        case " $pkgs " in *" $p "*) ;; *) pkgs="$pkgs $p" ;; esac
    done
    plasma_install_cmd "$fam" ${pkgs# }
}

# Ensure the given logical deps exist; install the missing ones when a
# supported package manager is around. Returns non-zero if anything is still
# missing afterwards.
plasma_ensure() {
    local deps=("$@") missing=() dep fam line
    [ "${#deps[@]}" -eq 0 ] && deps=(make clang lld qemu ovmf mtools)

    for dep in "${deps[@]}"; do
        plasma_dep_have "$dep" || missing+=("$dep")
    done

    if [ "${#missing[@]}" -eq 0 ]; then
        return 0
    fi

    echo "plasma: missing: ${missing[*]}" >&2
    fam=$(plasma_pm)
    if [ -z "$fam" ]; then
        echo "plasma: no supported package manager (pacman/apt/dnf/zypper/apk/xbps)" >&2
        echo "plasma: please install: ${missing[*]}" >&2
        return 1
    fi

    line=$(plasma_install_line "$fam" "${missing[@]}")
    if [ -n "${PLASMA_DRY_RUN:-}" ]; then
        echo "plasma: would run: $line" >&2
        return 1
    fi
    if [ -n "${PLASMA_NO_INSTALL:-}" ]; then
        echo "plasma: would run: $line" >&2
        return 1
    fi

    local sudo_cmd=""
    if [ "$(id -u)" -ne 0 ]; then
        if ! command -v sudo >/dev/null 2>&1; then
            echo "plasma: need root (or sudo) to install packages" >&2
            return 1
        fi
        sudo_cmd="sudo "
    fi

    echo "plasma: installing (${fam}): ${missing[*]}" >&2
    if [ "$fam" = apt ]; then
        ${sudo_cmd}env DEBIAN_FRONTEND=noninteractive apt-get update -qq >&2 || true
    fi
    # shellcheck disable=SC2086
    ${sudo_cmd}${line} >&2 || {
        echo "plasma: install failed (${fam}): $line" >&2
        return 1
    }

    local still=()
    for dep in "${missing[@]}"; do
        plasma_dep_have "$dep" || still+=("$dep")
    done
    if [ "${#still[@]}" -ne 0 ]; then
        echo "plasma: still missing after install: ${still[*]}" >&2
        return 1
    fi
    echo "plasma: installed: ${missing[*]}" >&2
    return 0
}

# Direct use: ./scripts/deps.sh [deps...]
if [ "${BASH_SOURCE[0]}" = "$0" ]; then
    set -euo pipefail
    if [ "${1:-}" = "--help" ] || [ "${1:-}" = "-h" ]; then
        sed -n '2,10p' "$0"
        exit 0
    fi
    plasma_ensure "$@"
fi
