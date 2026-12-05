#!/usr/bin/env bash
set -euo pipefail

TARGET_KVER="$(uname -r)"
ALL_KERNELS=0
MOD_SUBDIR=""
KEEP_CONFIG=0
DESTDIR=""
DRY_RUN=0

usage() {
	cat <<'EOF'
Usage: ./uninstall.sh [options]

Removes Minder kernel module files installed by install.sh and optionally
cleans boot autoload and udev configuration files.

Options:
  --kver <kver>        Target kernel release (default: uname -r)
  --all-kernels        Remove minder module across all /lib/modules/* directories
  --mod-subdir <dir>   Additional module subdirectory under /lib/modules/<kver>/ to clean
  --keep-config        Keep /etc/modules-load.d/minder.conf, /etc/modprobe.preload.d/minder,
                       and /etc/udev/rules.d/99-minder.rules
  --destdir <dir>      Stage root override (matches --destdir used during install.sh)
  --dry-run            Print removal actions without modifying files
  -h, --help           Show this help
EOF
}

while [ "$#" -gt 0 ]; do
	case "$1" in
		--kver)
			TARGET_KVER="${2:?missing argument for --kver}"
			shift 2
			;;
		--all-kernels)
			ALL_KERNELS=1
			shift
			;;
		--mod-subdir)
			MOD_SUBDIR="${2:?missing argument for --mod-subdir}"
			shift 2
			;;
		--keep-config)
			KEEP_CONFIG=1
			shift
			;;
		--destdir)
			DESTDIR="${2:?missing argument for --destdir}"
			shift 2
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

if [ -z "${DESTDIR}" ] && command -v lsmod >/dev/null 2>&1; then
	if lsmod | grep -qE '^minder\b'; then
		run_priv modprobe -r minder || true
	fi
fi

SUBDIRS=(extra updates updates/dkms)
if [ -n "${MOD_SUBDIR}" ]; then
	SUBDIRS+=("${MOD_SUBDIR}")
fi

KVER_LIST=()
if [ "${ALL_KERNELS}" -eq 1 ]; then
	for modroot in "${DESTDIR}/lib/modules/"*; do
		[ -d "${modroot}" ] || continue
		KVER_LIST+=("$(basename "${modroot}")")
	done
else
	KVER_LIST+=("${TARGET_KVER}")
fi

for kv in "${KVER_LIST[@]}"; do
	for sub in "${SUBDIRS[@]}"; do
		dir="${DESTDIR}/lib/modules/${kv}/${sub}"
		if [ -d "${dir}" ]; then
			run_priv rm -f \
				"${dir}/minder.ko" \
				"${dir}/minder.ko.zst" \
				"${dir}/minder.ko.xz" \
				"${dir}/minder.ko.gz"
			rmdir --ignore-fail-on-non-empty -p "${dir}" 2>/dev/null || true
		fi
	done
	if [ -z "${DESTDIR}" ] && [ -d "/lib/modules/${kv}" ] && command -v depmod >/dev/null 2>&1; then
		run_priv depmod -a "${kv}" || true
	fi
done

if [ "${KEEP_CONFIG}" -eq 0 ]; then
	run_priv rm -f \
		"${DESTDIR}/etc/modules-load.d/minder.conf" \
		"${DESTDIR}/etc/modprobe.preload.d/minder" \
		"${DESTDIR}/etc/udev/rules.d/99-minder.rules"
	if [ -z "${DESTDIR}" ] && command -v udevadm >/dev/null 2>&1; then
		run_priv udevadm control --reload-rules >/dev/null 2>&1 || true
	fi
fi

echo "Minder uninstall completed."
