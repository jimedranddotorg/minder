#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

VERSION="unknown"
TARGET="linux"
PREBUILT_ARCH=""
PREBUILT_KVER=""
PREBUILT_VERMAGIC=""
COMPILER=""

if [ -f "${SCRIPT_DIR}/METADATA.env" ]; then
	# shellcheck disable=SC1091
	. "${SCRIPT_DIR}/METADATA.env"
fi

TARGET_KVER="$(uname -r)"
KDIR_OVERRIDE="${KDIR:-}"
DESTDIR=""
MOD_SUBDIR="extra"
BINARY_ONLY=0
SOURCE_ONLY=0
FORCE_INSTALL=0
COMPRESS_MODE="auto"
SIGN_KEY=""
SIGN_CERT=""
SIGN_HASH="sha256"
NO_LOAD=0
NO_CONFIG=0
DRY_RUN=0

usage() {
	cat <<'EOF'
Usage: ./install.sh [options]

Hybrid Minder Binder IPC installer:
  - Installs the prebuilt minder.ko if target kernel/arch match vermagic.
  - Otherwise falls back to compiling from bundled src/ against target kernel headers.

Options:
  --kver <kver>          Target kernel release (default: uname -r)
  --kdir <dir>           Kernel headers/build dir override for source fallback
  --destdir <dir>        Stage installation under <dir> (skips depmod/modprobe)
  --mod-subdir <dir>     Module subdirectory under /lib/modules/<kver>/ (default: extra)
  --binary-only          Fail instead of falling back to src/ if vermagic mismatches
  --source-only          Always compile from bundled src/ instead of using prebuilt/minder.ko
  --force                Install prebuilt minder.ko even if vermagic mismatches
  --compress <mode>      auto|none|zst|xz|gz (default: auto-detect host kernel compression)
  --sign-key <path>      Private key PEM for module signing via sign-file (before compression)
  --sign-cert <path>     X.509 cert (.der/.x509/.pem) for module signing via sign-file
  --sign-hash <alg>      sha256|sha512 (default: sha256)
  --no-load              Do not run modprobe after installation
  --no-config            Do not install modules-load/modprobe.preload or udev config files
  --dry-run              Print privileged/install actions without modifying the system
  -h, --help             Show this help
EOF
}

while [ "$#" -gt 0 ]; do
	case "$1" in
		--kver)
			TARGET_KVER="${2:?missing argument for --kver}"
			shift 2
			;;
		--kdir)
			KDIR_OVERRIDE="${2:?missing argument for --kdir}"
			shift 2
			;;
		--destdir)
			DESTDIR="${2:?missing argument for --destdir}"
			shift 2
			;;
		--mod-subdir)
			MOD_SUBDIR="${2:?missing argument for --mod-subdir}"
			shift 2
			;;
		--binary-only)
			BINARY_ONLY=1
			shift
			;;
		--source-only)
			SOURCE_ONLY=1
			shift
			;;
		--force)
			FORCE_INSTALL=1
			shift
			;;
		--compress)
			COMPRESS_MODE="${2:?missing argument for --compress}"
			shift 2
			;;
		--sign-key)
			SIGN_KEY="${2:?missing argument for --sign-key}"
			shift 2
			;;
		--sign-cert)
			SIGN_CERT="${2:?missing argument for --sign-cert}"
			shift 2
			;;
		--sign-hash)
			SIGN_HASH="${2:?missing argument for --sign-hash}"
			shift 2
			;;
		--no-load)
			NO_LOAD=1
			shift
			;;
		--no-config)
			NO_CONFIG=1
			shift
			;;
		--dry-run)
			DRY_RUN=1
			shift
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

case "${COMPRESS_MODE}" in
	auto|none|zst|xz|gz) ;;
	*)
		echo "error: invalid --compress mode '${COMPRESS_MODE}' (expected auto|none|zst|xz|gz)" >&2
		exit 1
		;;
esac

if [ "${BINARY_ONLY}" -eq 1 ] && [ "${SOURCE_ONLY}" -eq 1 ]; then
	echo "error: --binary-only and --source-only are mutually exclusive" >&2
	exit 1
fi

if { [ -n "${SIGN_KEY}" ] && [ -z "${SIGN_CERT}" ]; } || \
   { [ -z "${SIGN_KEY}" ] && [ -n "${SIGN_CERT}" ]; }; then
	echo "error: --sign-key and --sign-cert must be supplied together" >&2
	exit 1
fi

if [ -n "${SIGN_KEY}" ] && { [ ! -f "${SIGN_KEY}" ] || [ ! -f "${SIGN_CERT}" ]; }; then
	echo "error: signing key or certificate file not found" >&2
	exit 1
fi

run_priv() {
	if [ "${DRY_RUN}" -eq 1 ]; then
		printf '[dry-run]'
		printf ' %q' "$@"
		printf '\n'
		return 0
	fi
	if [ -z "${DESTDIR}" ] && [ "${EUID}" -ne 0 ]; then
		sudo "$@"
	else
		"$@"
	fi
}

WORK_DIR="$(mktemp -d)"
cleanup() {
	rm -rf "${WORK_DIR}"
}
trap cleanup EXIT

PREBUILT_KO="${SCRIPT_DIR}/prebuilt/minder.ko"
WORK_KO="${WORK_DIR}/minder.ko"

if [ -f "${PREBUILT_KO}" ] && [ -z "${PREBUILT_VERMAGIC}" ] && command -v modinfo >/dev/null 2>&1; then
	PREBUILT_VERMAGIC="$(modinfo -F vermagic "${PREBUILT_KO}" 2>/dev/null || true)"
	if [ -z "${PREBUILT_KVER}" ] && [ -n "${PREBUILT_VERMAGIC}" ]; then
		PREBUILT_KVER="${PREBUILT_VERMAGIC%% *}"
	fi
fi

normalize_arch() {
	case "$1" in
		amd64|x86_64) echo "x86_64" ;;
		arm64|aarch64) echo "arm64" ;;
		riscv64) echo "riscv64" ;;
		s390x) echo "s390x" ;;
		ppc64le) echo "ppc64le" ;;
		ppc64) echo "ppc64" ;;
		loongarch64) echo "loongarch64" ;;
		armv7l|armhf|arm) echo "arm" ;;
		mips64el|mips64) echo "mips64el" ;;
		*) echo "$1" ;;
	esac
}

HOST_ARCH="$(normalize_arch "$(uname -m)")"
NORM_PREBUILT_ARCH="$(normalize_arch "${PREBUILT_ARCH}")"

BUILD_KDIR="${KDIR_OVERRIDE:-/lib/modules/${TARGET_KVER}/build}"

use_prebuilt() {
	cp "${PREBUILT_KO}" "${WORK_KO}"
	echo "Selected prebuilt minder.ko (version=${VERSION}, target=${TARGET}, kver=${PREBUILT_KVER:-unknown}, compiler=${COMPILER:-unknown})."
}

build_from_source() {
	if [ ! -d "${SCRIPT_DIR}/src" ]; then
		echo "error: bundled src/ directory not found in tarball" >&2
		return 1
	fi
	if [ ! -d "${BUILD_KDIR}" ]; then
		echo "error: kernel build headers not found at '${BUILD_KDIR}'." >&2
		echo "Install matching linux-headers/kernel-devel for '${TARGET_KVER}', or pass --kdir <dir>." >&2
		return 1
	fi

	echo "Building Minder from bundled src/ against ${BUILD_KDIR}..."
	cp -a "${SCRIPT_DIR}/src" "${WORK_DIR}/src"

	if [ "${DRY_RUN}" -eq 1 ]; then
		echo "[dry-run] make -C ${BUILD_KDIR} M=${WORK_DIR}/src modules"
		touch "${WORK_KO}"
		return 0
	fi

	local make_cmd=(make -C "${BUILD_KDIR}" M="${WORK_DIR}/src" -j"$(nproc 2>/dev/null || echo 1)")
	if [ -f "${BUILD_KDIR}/.config" ] && grep -q '^CONFIG_CC_IS_CLANG=y' "${BUILD_KDIR}/.config" 2>/dev/null; then
		make_cmd+=(LLVM=1)
	fi
	"${make_cmd[@]}" modules
	cp "${WORK_DIR}/src/minder.ko" "${WORK_KO}"
}

if [ "${SOURCE_ONLY}" -eq 1 ]; then
	build_from_source
elif [ -f "${PREBUILT_KO}" ]; then
	vermagic_ok=1
	mismatch_reason=""

	if [ -n "${PREBUILT_KVER}" ] && [ "${PREBUILT_KVER}" != "${TARGET_KVER}" ]; then
		vermagic_ok=0
		mismatch_reason="prebuilt vermagic kernel '${PREBUILT_KVER}' != target kernel '${TARGET_KVER}'"
	elif [ -z "${DESTDIR}" ] && [ -n "${NORM_PREBUILT_ARCH}" ] && [ "${NORM_PREBUILT_ARCH}" != "${HOST_ARCH}" ]; then
		vermagic_ok=0
		mismatch_reason="prebuilt architecture '${NORM_PREBUILT_ARCH}' != host '${HOST_ARCH}'"
	fi

	if [ "${vermagic_ok}" -eq 1 ] || [ "${FORCE_INSTALL}" -eq 1 ]; then
		if [ "${vermagic_ok}" -eq 0 ]; then
			echo "warning: forcing prebuilt install despite mismatch (${mismatch_reason})" >&2
		fi
		use_prebuilt
	elif [ "${BINARY_ONLY}" -eq 1 ]; then
		echo "error: ${mismatch_reason} and --binary-only was requested (pass --force or omit --binary-only to compile from src/)" >&2
		exit 1
	else
		echo "Notice: ${mismatch_reason}; falling back to building bundled src/."
		build_from_source
	fi
else
	if [ "${BINARY_ONLY}" -eq 1 ]; then
		echo "error: prebuilt/minder.ko missing and --binary-only was specified" >&2
		exit 1
	fi
	echo "Notice: no prebuilt/minder.ko present; building bundled src/."
	build_from_source
fi

# Optional local MOK/module signing (must run before module compression)
if [ -n "${SIGN_KEY}" ] && [ "${DRY_RUN}" -eq 0 ]; then
	SIGN_BIN=""
	for candidate in \
		"${BUILD_KDIR}/scripts/sign-file" \
		"/lib/modules/${TARGET_KVER}/build/scripts/sign-file" \
		"/usr/src/linux-headers-${TARGET_KVER}/scripts/sign-file" \
		"$(command -v sign-file 2>/dev/null || true)"; do
		if [ -n "${candidate}" ] && [ -x "${candidate}" ]; then
			SIGN_BIN="${candidate}"
			break
		fi
	done
	if [ -z "${SIGN_BIN}" ]; then
		echo "error: kernel sign-file tool not found for MOK signing" >&2
		exit 1
	fi
	echo "Signing minder.ko with ${SIGN_BIN} (${SIGN_HASH})..."
	"${SIGN_BIN}" "${SIGN_HASH}" "${SIGN_KEY}" "${SIGN_CERT}" "${WORK_KO}"
elif [ -n "${SIGN_KEY}" ]; then
	echo "[dry-run] sign-file ${SIGN_HASH} ${SIGN_KEY} ${SIGN_CERT} ${WORK_KO}"
fi

# Determine module compression matching the host kernel's in-tree modules
if [ "${COMPRESS_MODE}" = "auto" ]; then
	DETECTED_SAMPLE=""
	for search_dir in \
		"${DESTDIR}/lib/modules/${TARGET_KVER}/kernel" \
		"/lib/modules/${TARGET_KVER}/kernel"; do
		if [ -d "${search_dir}" ]; then
			DETECTED_SAMPLE="$(find "${search_dir}" -maxdepth 4 -type f -name '*.ko*' 2>/dev/null | head -n 1 || true)"
			[ -n "${DETECTED_SAMPLE}" ] && break
		fi
	done
	case "${DETECTED_SAMPLE}" in
		*.ko.zst) COMPRESS_MODE="zst" ;;
		*.ko.xz) COMPRESS_MODE="xz" ;;
		*.ko.gz) COMPRESS_MODE="gz" ;;
		*) COMPRESS_MODE="none" ;;
	esac
fi

STAGE_MOD_FILE="${WORK_DIR}/out/minder.ko"
mkdir -p "${WORK_DIR}/out"

if [ "${DRY_RUN}" -eq 1 ]; then
	case "${COMPRESS_MODE}" in
		zst) STAGE_MOD_FILE="${WORK_DIR}/out/minder.ko.zst" ;;
		xz) STAGE_MOD_FILE="${WORK_DIR}/out/minder.ko.xz" ;;
		gz) STAGE_MOD_FILE="${WORK_DIR}/out/minder.ko.gz" ;;
		none) STAGE_MOD_FILE="${WORK_DIR}/out/minder.ko" ;;
	esac
else
	case "${COMPRESS_MODE}" in
		zst)
			command -v zstd >/dev/null 2>&1 || { echo "error: zstd required for --compress=zst" >&2; exit 1; }
			STAGE_MOD_FILE="${WORK_DIR}/out/minder.ko.zst"
			zstd -q -T0 -f "${WORK_KO}" -o "${STAGE_MOD_FILE}"
			;;
		xz)
			command -v xz >/dev/null 2>&1 || { echo "error: xz required for --compress=xz" >&2; exit 1; }
			STAGE_MOD_FILE="${WORK_DIR}/out/minder.ko.xz"
			xz -f --check=crc32 -c "${WORK_KO}" > "${STAGE_MOD_FILE}"
			;;
		gz)
			command -v gzip >/dev/null 2>&1 || { echo "error: gzip required for --compress=gz" >&2; exit 1; }
			STAGE_MOD_FILE="${WORK_DIR}/out/minder.ko.gz"
			gzip -f -9 -c "${WORK_KO}" > "${STAGE_MOD_FILE}"
			;;
		none)
			STAGE_MOD_FILE="${WORK_DIR}/out/minder.ko"
			cp "${WORK_KO}" "${STAGE_MOD_FILE}"
			;;
	esac
fi

MOD_DEST_DIR="${DESTDIR}/lib/modules/${TARGET_KVER}/${MOD_SUBDIR}"
DEST_BASENAME="$(basename "${STAGE_MOD_FILE}")"

echo "Installing ${DEST_BASENAME} -> ${MOD_DEST_DIR}/${DEST_BASENAME}"
run_priv install -d -m 0755 "${MOD_DEST_DIR}"
run_priv rm -f \
	"${MOD_DEST_DIR}/minder.ko" \
	"${MOD_DEST_DIR}/minder.ko.zst" \
	"${MOD_DEST_DIR}/minder.ko.xz" \
	"${MOD_DEST_DIR}/minder.ko.gz"
run_priv install -m 0644 "${STAGE_MOD_FILE}" "${MOD_DEST_DIR}/${DEST_BASENAME}"

if [ "${NO_CONFIG}" -eq 0 ]; then
	if [ -d "${DESTDIR}/etc/modprobe.preload.d" ] && [ ! -d "${DESTDIR}/etc/modules-load.d" ]; then
		run_priv install -D -m 0644 "${SCRIPT_DIR}/config/minder.conf" "${DESTDIR}/etc/modprobe.preload.d/minder"
	elif [ -z "${DESTDIR}" ] && [ -d /etc/modprobe.preload.d ] && [ ! -d /etc/modules-load.d ]; then
		run_priv install -D -m 0644 "${SCRIPT_DIR}/config/minder.conf" /etc/modprobe.preload.d/minder
	else
		run_priv install -D -m 0644 "${SCRIPT_DIR}/config/minder.conf" "${DESTDIR}/etc/modules-load.d/minder.conf"
	fi
	run_priv install -D -m 0644 "${SCRIPT_DIR}/config/99-minder.rules" "${DESTDIR}/etc/udev/rules.d/99-minder.rules"
fi

if [ -z "${DESTDIR}" ]; then
	if command -v depmod >/dev/null 2>&1; then
		run_priv depmod -a "${TARGET_KVER}"
	fi
	if [ "${NO_CONFIG}" -eq 0 ] && command -v udevadm >/dev/null 2>&1; then
		run_priv udevadm control --reload-rules >/dev/null 2>&1 || true
	fi
	if [ "${NO_LOAD}" -eq 0 ]; then
		if command -v lsmod >/dev/null 2>&1 && lsmod | grep -qE '^minder\b'; then
			echo "Note: minder is currently loaded; run 'sudo modprobe -r minder && sudo modprobe minder' to reload."
		elif command -v modprobe >/dev/null 2>&1; then
			run_priv modprobe minder || run_priv modprobe binder_linux || true
		fi
	fi
fi

echo "Minder ${VERSION} installation complete (kver=${TARGET_KVER}, compression=${COMPRESS_MODE})."
