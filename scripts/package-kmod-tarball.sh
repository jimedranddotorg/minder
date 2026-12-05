#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DEFAULT_VERSION="$(tr -d '[:space:]' < "${ROOT_DIR}/VERSION" 2>/dev/null || echo '2.0.0')"

KO_PATH="${ROOT_DIR}/minder.ko"
TARGET_SLUG="linux"
ARCH_NAME="$(uname -m)"
KVER=""
COMPILER=""
VERSION="${DEFAULT_VERSION}"
OUTDIR="${ROOT_DIR}/dist"
FORMATS="xz"

usage() {
	cat <<'EOF'
Usage: scripts/package-kmod-tarball.sh [options]

Packages a prebuilt minder.ko together with raw kernel sources and hybrid
install.sh/uninstall.sh scripts into deployable archive(s).

Options:
  --ko <path>        Path to uncompressed minder.ko (default: ./minder.ko)
  --target <slug>    Distro/kernel label (e.g. ubuntu-24.04, upstream-6.12)
  --arch <arch>      Architecture label (default: uname -m)
  --kver <kver>      Target kernel release string (default: inferred from modinfo)
  --compiler <name>  Compiler used for the build (e.g. gcc, clang-18)
  --version <ver>    Minder version (default: VERSION file)
  --outdir <dir>     Output directory for archives (default: ./dist)
  --formats <list>   Comma-separated formats: xz,gz or xz or gz (default: xz)
  -h, --help         Show this help
EOF
}

while [ "$#" -gt 0 ]; do
	case "$1" in
		--ko)
			KO_PATH="${2:?missing argument for --ko}"
			shift 2
			;;
		--target)
			TARGET_SLUG="${2:?missing argument for --target}"
			shift 2
			;;
		--arch)
			ARCH_NAME="${2:?missing argument for --arch}"
			shift 2
			;;
		--kver)
			KVER="${2:?missing argument for --kver}"
			shift 2
			;;
		--compiler)
			COMPILER="${2:?missing argument for --compiler}"
			shift 2
			;;
		--version)
			VERSION="${2:?missing argument for --version}"
			shift 2
			;;
		--outdir)
			OUTDIR="${2:?missing argument for --outdir}"
			shift 2
			;;
		--formats)
			FORMATS="${2:?missing argument for --formats}"
			shift 2
			;;
		-h|--help)
			usage
			exit 0
			;;
		*)
			echo "error: unknown option '$1'" >&2
			usage >&2
			exit 1
			;;
	esac
done

if [ ! -f "${KO_PATH}" ]; then
	echo "error: kernel module not found: ${KO_PATH}" >&2
	exit 1
fi

VERMAGIC=""
if command -v modinfo >/dev/null 2>&1; then
	VERMAGIC="$(modinfo -F vermagic "${KO_PATH}" 2>/dev/null || true)"
fi

if [ -z "${KVER}" ]; then
	if [ -n "${VERMAGIC}" ]; then
		KVER="${VERMAGIC%% *}"
	else
		KVER="$(uname -r)"
	fi
fi

# Sanitize archive filename components
SAFE_TARGET="$(printf '%s' "${TARGET_SLUG}" | tr -c 'A-Za-z0-9._+-' '_')"
SAFE_ARCH="$(printf '%s' "${ARCH_NAME}" | tr -c 'A-Za-z0-9._+-' '_')"
SAFE_KVER="$(printf '%s' "${KVER}" | tr -c 'A-Za-z0-9._+-' '_')"

PKG_BASE="minder-kmod-${VERSION}-${SAFE_TARGET}-${SAFE_ARCH}-${SAFE_KVER}"
WORK_TMP="$(mktemp -d)"
STAGE_DIR="${WORK_TMP}/${PKG_BASE}"
cleanup() {
	rm -rf "${WORK_TMP}"
}
trap cleanup EXIT

mkdir -p "${STAGE_DIR}/prebuilt" "${STAGE_DIR}/config" "${STAGE_DIR}/src/pal" "${OUTDIR}"

cp "${KO_PATH}" "${STAGE_DIR}/prebuilt/minder.ko"
chmod 0644 "${STAGE_DIR}/prebuilt/minder.ko"

install -m 0755 "${ROOT_DIR}/packaging/tarball/install.sh" "${STAGE_DIR}/install.sh"
install -m 0755 "${ROOT_DIR}/packaging/tarball/uninstall.sh" "${STAGE_DIR}/uninstall.sh"

cp -a "${ROOT_DIR}/config/minder.conf" "${ROOT_DIR}/config/99-minder.rules" "${STAGE_DIR}/config/"

for item in VERSION Kbuild Makefile dkms.conf LICENSE README.md include core config; do
	if [ -e "${ROOT_DIR}/${item}" ]; then
		cp -a "${ROOT_DIR}/${item}" "${STAGE_DIR}/src/"
	fi
done
cp -a "${ROOT_DIR}/pal/linux" "${STAGE_DIR}/src/pal/"

# Ensure src/ contains zero transient build artifacts
find "${STAGE_DIR}/src" -type f \( \
	-name '*.o' -o -name '*.ko' -o -name '*.mod' -o -name '*.mod.c' \
	-o -name '.*.cmd' -o -name '*.a' -o -name 'modules.order' \
	-o -name 'Module.symvers' \
\) -delete

cat > "${STAGE_DIR}/METADATA.env" <<EOF
VERSION='${VERSION}'
TARGET='${TARGET_SLUG}'
PREBUILT_ARCH='${ARCH_NAME}'
PREBUILT_KVER='${KVER}'
PREBUILT_VERMAGIC='${VERMAGIC}'
COMPILER='${COMPILER}'
BUILT_AT_UTC='$(date -u +%Y-%m-%dT%H:%M:%SZ)'
EOF

cat > "${STAGE_DIR}/README.txt" <<EOF
Minder Binder IPC (${VERSION}) Hybrid Kernel Module Archive
=============================================================

Target:       ${TARGET_SLUG}
Architecture: ${ARCH_NAME}
Kernel:       ${KVER}
Vermagic:     ${VERMAGIC:-unavailable}
Compiler:     ${COMPILER:-default}

Quick Install:
  sudo ./install.sh

If your running kernel matches vermagic, prebuilt/minder.ko is installed
directly and automatically compressed (.ko.zst/.ko.xz/.ko.gz) to match host
kernel modules. If your running kernel differs, install.sh automatically
compiles from bundled src/ against /lib/modules/\$(uname -r)/build.

Common Options:
  ./install.sh --compress zst            Force compression (auto|none|zst|xz|gz)
  ./install.sh --source-only             Skip prebuilt and compile from src/
  ./install.sh --binary-only             Fail if running kernel differs from vermagic
  ./install.sh --sign-key k.priv --sign-cert c.x509   Sign with local MOK key before compression
  ./uninstall.sh                         Unload module, remove minder.ko*, and clean configs
EOF

IFS=',' read -r -a fmt_arr <<< "${FORMATS}"
for fmt in "${fmt_arr[@]}"; do
	case "${fmt}" in
		xz)
			tar -C "${WORK_TMP}" -cJf "${OUTDIR}/${PKG_BASE}.tar.xz" "${PKG_BASE}"
			echo "Created ${OUTDIR}/${PKG_BASE}.tar.xz"
			;;
		gz)
			tar -C "${WORK_TMP}" -czf "${OUTDIR}/${PKG_BASE}.tar.gz" "${PKG_BASE}"
			echo "Created ${OUTDIR}/${PKG_BASE}.tar.gz"
			;;
		*)
			echo "error: unsupported format '${fmt}' (expected xz or gz)" >&2
			exit 1
			;;
	esac
done
