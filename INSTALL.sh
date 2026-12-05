#!/usr/bin/env bash
set -euo pipefail

VERSION="2.0.0"
PKG_NAME="minder"
SRC_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
DKMS_SRC="/usr/src/${PKG_NAME}-${VERSION}"

run_root() {
	if [ "${EUID}" -ne 0 ]; then
		sudo "$@"
	else
		"$@"
	fi
}

if ! command -v dkms >/dev/null 2>&1; then
	echo "error: dkms is required (or build directly with 'make && sudo make install')" >&2
	exit 1
fi

echo "Installing Minder ${VERSION} DKMS sources to ${DKMS_SRC}..."
run_root rm -rf "${DKMS_SRC}"
run_root install -d -m 0755 "${DKMS_SRC}"

for item in VERSION Kbuild Makefile dkms.conf LICENSE README.md include core config; do
	if [ -e "${SRC_DIR}/${item}" ]; then
		run_root cp -a "${SRC_DIR}/${item}" "${DKMS_SRC}/"
	fi
done
run_root install -d -m 0755 "${DKMS_SRC}/pal"
run_root cp -a "${SRC_DIR}/pal/linux" "${DKMS_SRC}/pal/"

echo "Installing boot module-load and udev rules..."
if [ -d /etc/modprobe.preload.d ] && [ ! -d /etc/modules-load.d ]; then
	run_root install -D -m 0644 "${SRC_DIR}/config/minder.conf" /etc/modprobe.preload.d/minder
else
	run_root install -D -m 0644 "${SRC_DIR}/config/minder.conf" /etc/modules-load.d/minder.conf
fi
run_root install -D -m 0644 "${SRC_DIR}/config/99-minder.rules" /etc/udev/rules.d/99-minder.rules

if dkms status -m "${PKG_NAME}" -v "${VERSION}" 2>/dev/null | grep -q "${PKG_NAME}"; then
	run_root dkms remove "${PKG_NAME}/${VERSION}" --all || true
fi

run_root dkms add -m "${PKG_NAME}" -v "${VERSION}"
run_root dkms build -m "${PKG_NAME}" -v "${VERSION}"
run_root dkms install -m "${PKG_NAME}" -v "${VERSION}"

run_root modprobe minder || run_root modprobe binder_linux || true
run_root udevadm control --reload-rules >/dev/null 2>&1 || true

echo "Minder ${VERSION} installed."
lsmod | grep -E '^(minder|binder_linux)' || true
