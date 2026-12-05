#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
DEFAULT_VERSION="$(tr -d '[:space:]' < "${ROOT_DIR}/VERSION" 2>/dev/null || echo '2.0.0')"

usage() {
	cat <<'EOF'
Usage: packaging/bsd/build-bsd-pkg.sh <freebsd|dragonfly|netbsd|openbsd> [options]

Builds native installable BSD packages (.pkg / .tgz) for Minder:
  - FreeBSD / DragonFly BSD: .pkg via pkg(8)
  - NetBSD / OpenBSD:        native .tgz + .pkg via pkg_create(1)

Options:
  --version <ver>      Package version (default: VERSION file)
  --ko <path>          Compiled minder.ko (FreeBSD / DragonFly)
  --kmod <path>        Compiled minder.kmod (NetBSD)
  --archive <path>     Compiled libminder_core.a (OpenBSD)
  --osrel <rel>        OS release string (default: uname -r)
  --arch <arch>        Architecture label (default: uname -m)
  --outdir <dir>       Output directory (default: ./dist)
  --stage-dir <dir>    Preserve staged root/ and meta/ under <dir> (for inspection)
  --stage-only         Generate staging tree & manifests without invoking pkg/pkg_create
  -h, --help           Show this help
EOF
}

if [ "$#" -lt 1 ] || [ "$1" = "-h" ] || [ "$1" = "--help" ]; then
	usage
	exit 0
fi

BSD_OS="$1"
shift

VERSION="${DEFAULT_VERSION}"
KO_PATH=""
KMOD_PATH=""
ARCHIVE_PATH=""
OSREL=""
ARCH=""
OUTDIR="${ROOT_DIR}/dist"
STAGE_OUT_DIR=""
STAGE_ONLY=0

while [ "$#" -gt 0 ]; do
	case "$1" in
		--version) VERSION="${2:?missing argument for --version}"; shift 2 ;;
		--ko) KO_PATH="${2:?missing argument for --ko}"; shift 2 ;;
		--kmod) KMOD_PATH="${2:?missing argument for --kmod}"; shift 2 ;;
		--archive) ARCHIVE_PATH="${2:?missing argument for --archive}"; shift 2 ;;
		--osrel) OSREL="${2:?missing argument for --osrel}"; shift 2 ;;
		--arch) ARCH="${2:?missing argument for --arch}"; shift 2 ;;
		--outdir) OUTDIR="${2:?missing argument for --outdir}"; shift 2 ;;
		--stage-dir) STAGE_OUT_DIR="${2:?missing argument for --stage-dir}"; shift 2 ;;
		--stage-only) STAGE_ONLY=1; shift ;;
		-h|--help) usage; exit 0 ;;
		*)
			echo "error: unknown option '$1'" >&2
			usage >&2
			exit 1
			;;
	esac
done

[ -z "${OSREL}" ] && OSREL="$(uname -r)"
[ -z "${ARCH}" ] && ARCH="$(uname -m)"

case "${BSD_OS}" in
	freebsd)
		[ -z "${KO_PATH}" ] && KO_PATH="${ROOT_DIR}/pal/freebsd/minder.ko"
		[ -f "${KO_PATH}" ] || { echo "error: FreeBSD minder.ko not found: ${KO_PATH}" >&2; exit 1; }
		;;
	dragonfly)
		[ -z "${KO_PATH}" ] && KO_PATH="${ROOT_DIR}/pal/dragonfly/minder.ko"
		[ -f "${KO_PATH}" ] || { echo "error: DragonFly minder.ko not found: ${KO_PATH}" >&2; exit 1; }
		;;
	netbsd)
		[ -z "${KMOD_PATH}" ] && KMOD_PATH="${ROOT_DIR}/pal/netbsd/minder.kmod"
		[ -f "${KMOD_PATH}" ] || { echo "error: NetBSD minder.kmod not found: ${KMOD_PATH}" >&2; exit 1; }
		;;
	openbsd)
		[ -z "${ARCHIVE_PATH}" ] && ARCHIVE_PATH="${ROOT_DIR}/pal/openbsd/libminder_core.a"
		[ -f "${ARCHIVE_PATH}" ] || { echo "error: OpenBSD libminder_core.a not found: ${ARCHIVE_PATH}" >&2; exit 1; }
		;;
	*)
		echo "error: unsupported BSD variant '${BSD_OS}' (expected freebsd|dragonfly|netbsd|openbsd)" >&2
		exit 1
		;;
esac

SAFE_OSREL="$(printf '%s' "${OSREL}" | tr -c 'A-Za-z0-9._+-' '_')"
SAFE_ARCH="$(printf '%s' "${ARCH}" | tr -c 'A-Za-z0-9._+-' '_')"
OS_MAJOR="${OSREL%%.*}"
OS_MAJOR="${OS_MAJOR%%-*}"

WORK_TMP="$(mktemp -d)"
cleanup() {
	rm -rf "${WORK_TMP}"
}
trap cleanup EXIT

if [ -n "${STAGE_OUT_DIR}" ]; then
	mkdir -p "${STAGE_OUT_DIR}"
	STAGE_BASE="${STAGE_OUT_DIR}"
else
	STAGE_BASE="${WORK_TMP}"
fi

STAGE_ROOT="${STAGE_BASE}/root"
META_DIR="${STAGE_BASE}/meta"
mkdir -p "${STAGE_ROOT}" "${META_DIR}" "${OUTDIR}"

copy_bsd_sources() {
	local pal_dir="$1"
	local dest="$2"
	mkdir -p "${dest}/pal"
	cp -a "${ROOT_DIR}/VERSION" "${ROOT_DIR}/LICENSE" "${ROOT_DIR}/README.md" "${dest}/"
	cp -a "${ROOT_DIR}/include" "${ROOT_DIR}/core" "${dest}/"
	cp -a "${ROOT_DIR}/pal/${pal_dir}" "${dest}/pal/"
	find "${dest}" -type f \( -name '*.o' -o -name '*.ko' -o -name '*.kmod' -o -name '*.a' -o -name '.*.cmd' \) -delete
}

write_freebsd_or_df_pkg() {
	local os_kind="$1"
	local kmod_dir="$2"
	local rebuild_name="$3"
	local abi_default="$4"
	local pal_sub="${os_kind}"

	local pkg_abi="${abi_default}"
	if [ "${STAGE_ONLY}" -eq 0 ] && command -v pkg >/dev/null 2>&1; then
		pkg_abi="$(pkg config abi 2>/dev/null || echo "${abi_default}")"
	fi

	mkdir -p "${STAGE_ROOT}${kmod_dir}" "${STAGE_ROOT}/usr/local/sbin"
	cp "${KO_PATH}" "${STAGE_ROOT}${kmod_dir}/minder.ko"
	chmod 0555 "${STAGE_ROOT}${kmod_dir}/minder.ko"

	copy_bsd_sources "${pal_sub}" "${STAGE_ROOT}/usr/local/share/minder/src"

	cat > "${STAGE_ROOT}/usr/local/sbin/${rebuild_name}" <<EOF
#!/bin/sh
set -eu
SRC_PAL="/usr/local/share/minder/src/pal/${pal_sub}"
TMP_BLD="\$(mktemp -d)"
trap 'rm -rf "\${TMP_BLD}"' EXIT
cp -Rp "/usr/local/share/minder/src/" "\${TMP_BLD}/src/"
cd "\${TMP_BLD}/src/pal/${pal_sub}"
make
install -m 0555 minder.ko "${kmod_dir}/minder.ko"
if command -v kldxref >/dev/null 2>&1; then
	kldxref "${kmod_dir}" || true
fi
echo "Rebuilt and installed ${kmod_dir}/minder.ko (\${SRC_PAL})"
EOF
	chmod 0755 "${STAGE_ROOT}/usr/local/sbin/${rebuild_name}"

	# Build ordered plist relative to @cwd / then @cwd /usr/local
	{
		printf '@cwd /\n'
		printf '%s/minder.ko\n' "${kmod_dir#/}"
		printf '@cwd /usr/local\n'
		(cd "${STAGE_ROOT}/usr/local" && LC_ALL=C find sbin share -type f | LC_ALL=C sort)
	} > "${META_DIR}/plist"

	cat > "${META_DIR}/+MANIFEST" <<EOF
name: "minder-kmod"
version: "${VERSION}"
origin: "sysutils/minder-kmod"
comment: "Minder C++17 Binder IPC kernel module for ${os_kind}"
desc: "Clean-room freestanding C++17 Android Binder IPC kernel module (derived from Linux 7.3.7 binder) paired with a pure C11 ${os_kind} Kernel PAL. Ships compiled minder.ko and full kernel sources."
maintainer: "James Ed Randson <jimedrand@disroot.org>"
www: "https://github.com/jimedranddotorg/minder"
prefix: "/usr/local"
abi: "${pkg_abi}"
licenses: ["BSD3CLAUSE"]
scripts: {
  post-install: "kldxref ${kmod_dir} >/dev/null 2>&1 || true"
  post-deinstall: "if kldstat -q -n minder >/dev/null 2>&1; then kldunload minder || true; fi; kldxref ${kmod_dir} >/dev/null 2>&1 || true"
}
messages: [
  {
    type: "install"
    message: "Load now with: kldload ${kmod_dir}/minder.ko (persistent: sysrc kld_list+=\"${kmod_dir}/minder.ko\"). If your running kernel differs from ${OSREL}, run /usr/local/sbin/${rebuild_name}."
  }
]
EOF

	if [ "${STAGE_ONLY}" -eq 1 ]; then
		echo "Staged ${os_kind} package files under ${STAGE_BASE}"
		return 0
	fi

	command -v pkg >/dev/null 2>&1 || {
		echo "error: pkg(8) not found on host; pass --stage-only when testing outside ${os_kind}" >&2
		exit 1
	}

	local pkg_tmp_out="${WORK_TMP}/pkgout"
	mkdir -p "${pkg_tmp_out}"
	pkg create -M "${META_DIR}/+MANIFEST" -r "${STAGE_ROOT}" -p "${META_DIR}/plist" -o "${pkg_tmp_out}"

	local created
	created="$(find "${pkg_tmp_out}" -maxdepth 1 -type f -name '*.pkg' | head -n 1)"
	[ -n "${created}" ] || { echo "error: pkg create did not produce a .pkg file" >&2; exit 1; }

	local dest_pkg="${OUTDIR}/minder-kmod-${VERSION}-${os_kind}-${SAFE_OSREL}-${SAFE_ARCH}.pkg"
	cp -f "${created}" "${dest_pkg}"
	echo "Created ${dest_pkg}"
}

write_netbsd_pkg() {
	local base_dir="${STAGE_ROOT}/usr/pkg"
	mkdir -p "${base_dir}/lib/minder" "${base_dir}/sbin"
	cp "${KMOD_PATH}" "${base_dir}/lib/minder/minder.kmod"
	chmod 0555 "${base_dir}/lib/minder/minder.kmod"

	copy_bsd_sources "netbsd" "${base_dir}/share/minder/src"

	cat > "${base_dir}/sbin/minder-netbsd-install" <<'EOF'
#!/bin/sh
set -eu
ARCH_CUR="$(uname -m)"
REL_CUR="$(uname -r)"
MOD_SRC="/usr/pkg/lib/minder/minder.kmod"
MOD_DIR="/stand/${ARCH_CUR}/${REL_CUR}/modules/minder"

install -d -m 0755 "${MOD_DIR}"
install -m 0555 "${MOD_SRC}" "${MOD_DIR}/minder.kmod"
echo "Installed ${MOD_DIR}/minder.kmod"
echo "Load with: modload minder"
echo "Create device nodes (using cmajor printed in dmesg):"
echo "  mknod -m 0666 /dev/binder c <CMAJOR> 0"
echo "  mknod -m 0666 /dev/hwbinder c <CMAJOR> 1"
echo "  mknod -m 0666 /dev/vndbinder c <CMAJOR> 2"
echo "  mknod -m 0600 /dev/binder-control c <CMAJOR> 3"
EOF
	chmod 0755 "${base_dir}/sbin/minder-netbsd-install"

	cat > "${base_dir}/sbin/minder-netbsd-uninstall" <<'EOF'
#!/bin/sh
set -eu
if command -v modunload >/dev/null 2>&1; then
	modunload minder >/dev/null 2>&1 || true
fi
ARCH_CUR="$(uname -m)"
REL_CUR="$(uname -r)"
rm -f "/stand/${ARCH_CUR}/${REL_CUR}/modules/minder/minder.kmod"
rmdir "/stand/${ARCH_CUR}/${REL_CUR}/modules/minder" 2>/dev/null || true
echo "Removed NetBSD minder kernel module."
EOF
	chmod 0755 "${base_dir}/sbin/minder-netbsd-uninstall"

	printf '%s\n' "Minder C++17 Binder IPC kernel module and sources for NetBSD" > "${META_DIR}/+COMMENT"
	cat > "${META_DIR}/+DESC" <<'EOF'
Clean-room freestanding C++17 Android Binder IPC kernel module paired with a
pure C11 NetBSD Kernel PAL (UVM uao backing, fd_clone fileops, kqueue, sysctl).
Run /usr/pkg/sbin/minder-netbsd-install after installation to place minder.kmod
under /stand/<arch>/<release>/modules/minder/.
EOF
	cat > "${META_DIR}/+BUILD_INFO" <<EOF
OPSYS=NetBSD
OS_VERSION=${OSREL}
MACHINE_ARCH=${ARCH}
PKGNAME=minder-kmod-${VERSION}
COMMENT=Minder C++17 Binder IPC kernel module and sources for NetBSD
HOMEPAGE=https://github.com/jimedranddotorg/minder
EOF
	cat > "${META_DIR}/+INSTALL" <<'EOF'
#!/bin/sh
case "${2:-}" in
  POST-INSTALL)
    if [ -x /usr/pkg/sbin/minder-netbsd-install ]; then
      /usr/pkg/sbin/minder-netbsd-install || true
    fi
    ;;
esac
exit 0
EOF
	cat > "${META_DIR}/+DEINSTALL" <<'EOF'
#!/bin/sh
case "${2:-}" in
  DEINSTALL)
    if [ -x /usr/pkg/sbin/minder-netbsd-uninstall ]; then
      /usr/pkg/sbin/minder-netbsd-uninstall || true
    fi
    ;;
esac
exit 0
EOF
	chmod 0755 "${META_DIR}/+INSTALL" "${META_DIR}/+DEINSTALL"

	(
		cd "${base_dir}"
		LC_ALL=C find lib sbin share -type f | LC_ALL=C sort
	) > "${META_DIR}/PLIST"

	if [ "${STAGE_ONLY}" -eq 1 ]; then
		echo "Staged netbsd package files under ${STAGE_BASE}"
		return 0
	fi

	command -v pkg_create >/dev/null 2>&1 || {
		echo "error: NetBSD pkg_create not found on host; pass --stage-only when testing outside NetBSD" >&2
		exit 1
	}

	local base_name="minder-kmod-${VERSION}-netbsd-${SAFE_OSREL}-${SAFE_ARCH}"
	local out_tgz="${OUTDIR}/${base_name}.tgz"
	local out_pkg="${OUTDIR}/${base_name}.pkg"

	pkg_create \
		-c "${META_DIR}/+COMMENT" \
		-d "${META_DIR}/+DESC" \
		-B "${META_DIR}/+BUILD_INFO" \
		-i "${META_DIR}/+INSTALL" \
		-k "${META_DIR}/+DEINSTALL" \
		-p "${base_dir}" \
		-I /usr/pkg \
		-f "${META_DIR}/PLIST" \
		"${out_tgz}"
	cp -f "${out_tgz}" "${out_pkg}"
	echo "Created ${out_tgz} and ${out_pkg}"
}

write_openbsd_pkg() {
	local base_dir="${STAGE_ROOT}/usr/local"
	mkdir -p "${base_dir}/share/minder/dev/minder" "${base_dir}/sbin"

	cp "${ARCHIVE_PATH}" "${base_dir}/share/minder/libminder_core.a"
	chmod 0644 "${base_dir}/share/minder/libminder_core.a"

	copy_bsd_sources "openbsd" "${base_dir}/share/minder/dev/minder"
	cp "${ARCHIVE_PATH}" "${base_dir}/share/minder/dev/minder/libminder_core.a"

	cat > "${base_dir}/sbin/minder-openbsd-integrate" <<'EOF'
#!/bin/sh
set -eu
SRC="/usr/local/share/minder/dev/minder"
DST="${SYSDIR:-/usr/src/sys}/dev/minder"

install -d -m 0755 "${DST}"
cp -Rp "${SRC}/pal/openbsd/"* "${DST}/"
cp -Rp "${SRC}/include" "${SRC}/core" "${DST}/"
cp -p "${SRC}/libminder_core.a" "${DST}/"

echo "Staged OpenBSD pseudo-device sources and libminder_core.a into ${DST}"
echo "Next: add ${DST}/files.minder to sys/conf/files, register cdev_minder_init,"
echo "rebuild your kernel with 'pseudo-device minder', and create /dev/{binder,hwbinder,vndbinder,binder-control}."
EOF
	chmod 0755 "${base_dir}/sbin/minder-openbsd-integrate"

	cat > "${META_DIR}/DESC" <<'EOF'
Clean-room freestanding C++17 Android Binder IPC core archive
(libminder_core.a) and OpenBSD pseudo-device C11 PAL sources.
Run /usr/local/sbin/minder-openbsd-integrate to stage into /usr/src/sys/dev/minder/.
EOF

	{
		printf '@comment \044OpenBSD\044\n'
		(cd "${base_dir}" && LC_ALL=C find sbin share -type f | LC_ALL=C sort)
	} > "${META_DIR}/PLIST"

	if [ "${STAGE_ONLY}" -eq 1 ]; then
		echo "Staged openbsd package files under ${STAGE_BASE}"
		return 0
	fi

	command -v pkg_create >/dev/null 2>&1 || {
		echo "error: OpenBSD pkg_create not found on host; pass --stage-only when testing outside OpenBSD" >&2
		exit 1
	}

	local base_name="minder-kmod-${VERSION}-openbsd-${SAFE_OSREL}-${SAFE_ARCH}"
	local out_tgz="${OUTDIR}/${base_name}.tgz"
	local out_pkg="${OUTDIR}/${base_name}.pkg"

	pkg_create \
		-A "${ARCH}" \
		-B "${STAGE_ROOT}" \
		-p /usr/local \
		-d "${META_DIR}/DESC" \
		-D "COMMENT=Minder C++17 Binder IPC kernel core and pseudo-device sources" \
		-D "FULLPKGPATH=sysutils/minder-kmod" \
		-D "MAINTAINER=James Ed Randson <jimedrand@disroot.org>" \
		-f "${META_DIR}/PLIST" \
		"${out_tgz}"
	cp -f "${out_tgz}" "${out_pkg}"
	echo "Created ${out_tgz} and ${out_pkg}"
}

case "${BSD_OS}" in
	freebsd)
		write_freebsd_or_df_pkg "freebsd" "/boot/modules" "minder-freebsd-rebuild" "FreeBSD:${OS_MAJOR}:${ARCH}"
		;;
	dragonfly)
		write_freebsd_or_df_pkg "dragonfly" "/boot/modules.local" "minder-dragonfly-rebuild" "dragonfly:${OS_MAJOR}:x86:64"
		;;
	netbsd)
		write_netbsd_pkg
		;;
	openbsd)
		write_openbsd_pkg
		;;
esac
