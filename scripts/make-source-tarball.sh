#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DEFAULT_VERSION="$(tr -d '[:space:]' < "${ROOT_DIR}/VERSION" 2>/dev/null || echo 2.0.0)"
VERSION="${1:-${DEFAULT_VERSION}}"
DIST_DIR="${ROOT_DIR}/dist"
STAGE_NAME="minder-${VERSION}"
STAGE_DIR="${DIST_DIR}/${STAGE_NAME}"

rm -rf "${STAGE_DIR}"
mkdir -p "${STAGE_DIR}"

COPY_ITEMS=(
	VERSION
	Kbuild
	Makefile
	dkms.conf
	LICENSE
	README.md
	INSTALL.sh
	UNINSTALL.sh
	include
	core
	pal
	config
	packaging
	scripts
	tests
	debian
	src-rpm
)

for item in "${COPY_ITEMS[@]}"; do
	if [ -e "${ROOT_DIR}/${item}" ]; then
		cp -a "${ROOT_DIR}/${item}" "${STAGE_DIR}/"
	fi
done

# Strip any transient build artifacts from staged tree
find "${STAGE_DIR}" -type f \( \
	-name '*.o' -o -name '*.ko' -o -name '*.mod' -o -name '*.mod.c' \
	-o -name '.*.cmd' -o -name '*.a' -o -name 'modules.order' \
	-o -name 'Module.symvers' -o -name 'test_minder' \
	-o -name 'test_minder_asan' -o -name 'test_minder_clang' \
\) -delete
rm -rf "${STAGE_DIR}/.tmp_versions" "${STAGE_DIR}/dist"

mkdir -p "${DIST_DIR}"
tar -C "${DIST_DIR}" -czf "${DIST_DIR}/${STAGE_NAME}.tar.gz" "${STAGE_NAME}"
tar -C "${DIST_DIR}" -cJf "${DIST_DIR}/${STAGE_NAME}.tar.xz" "${STAGE_NAME}"
rm -rf "${STAGE_DIR}"

echo "Created ${DIST_DIR}/${STAGE_NAME}.tar.gz"
echo "Created ${DIST_DIR}/${STAGE_NAME}.tar.xz"
