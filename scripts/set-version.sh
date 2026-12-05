#!/usr/bin/env bash
set -euo pipefail

usage() {
	cat <<'EOF'
Usage: scripts/set-version.sh <version>

Updates Minder version metadata across VERSION, DKMS, Linux module source,
scripts, Debian packaging, and RPM spec files.

<version> must NOT start with 'v' (example: 2.0.0).
EOF
}

if [ "$#" -ne 1 ] || [ "$1" = "-h" ] || [ "$1" = "--help" ]; then
	usage
	exit 0
fi

NEW_VER="$1"

case "${NEW_VER}" in
	v*|V*)
		echo "error: version must not have a leading 'v' prefix (got '${NEW_VER}'; expected e.g. '2.0.0')" >&2
		exit 1
		;;
esac

if [[ ! "${NEW_VER}" =~ ^[0-9]+\.[0-9]+\.[0-9]+([.-][0-9A-Za-z.-]+)?$ ]]; then
	echo "error: invalid semantic version '${NEW_VER}' (expected e.g. 2.0.0)" >&2
	exit 1
fi

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
OLD_VER="$(tr -d '[:space:]' < "${ROOT_DIR}/VERSION" 2>/dev/null || echo '1.0.0')"

rewrite_sed() {
	local expr="$1"
	local file="$2"
	local tmp
	tmp="$(mktemp)"
	sed -E "${expr}" "${file}" > "${tmp}"
	cat "${tmp}" > "${file}"
	rm -f "${tmp}"
}

printf '%s\n' "${NEW_VER}" > "${ROOT_DIR}/VERSION"

# Core DKMS & kernel module metadata
rewrite_sed "s/^(PACKAGE_VERSION=)\"[^\"]+\"/\\1\"${NEW_VER}\"/" \
	"${ROOT_DIR}/dkms.conf"
rewrite_sed "s/^(MODULE_VERSION\()\"[^\"]+\"(\);)/\\1\"${NEW_VER}\"\\2/" \
	"${ROOT_DIR}/pal/linux/module.c"

# Shell scripts
rewrite_sed "s/^(VERSION=)\"[^\"]+\"/\\1\"${NEW_VER}\"/" \
	"${ROOT_DIR}/INSTALL.sh"
rewrite_sed "s/^(VERSION=)\"[^\"]+\"/\\1\"${NEW_VER}\"/" \
	"${ROOT_DIR}/UNINSTALL.sh"
rewrite_sed "s/^(DEFAULT_VERSION=.*\|\| echo )[^)]+(\))/\\1${NEW_VER}\\2/" \
	"${ROOT_DIR}/scripts/make-source-tarball.sh"

# Debian packaging
rewrite_sed "s/^(PACKAGE_VERSION=)\"[^\"]+\"/\\1\"${NEW_VER}\"/" \
	"${ROOT_DIR}/debian/dkms"
rewrite_sed "s/minder-[0-9]+\.[0-9]+\.[0-9]+([.-][0-9A-Za-z.-]+)?/minder-${NEW_VER}/g" \
	"${ROOT_DIR}/debian/dirs"
rewrite_sed "s/minder-[0-9]+\.[0-9]+\.[0-9]+([.-][0-9A-Za-z.-]+)?/minder-${NEW_VER}/g" \
	"${ROOT_DIR}/debian/install"

# Update top changelog entry cleanly
tmp_chg="$(mktemp)"
awk -v ver="${NEW_VER}" '
NR == 1 {
	sub(/^minder \([^)]+\)/, "minder (" ver "-1)")
}
{ print }
' "${ROOT_DIR}/debian/changelog" > "${tmp_chg}"
cat "${tmp_chg}" > "${ROOT_DIR}/debian/changelog"
rm -f "${tmp_chg}"

# openSUSE OBS _service & specs
rewrite_sed "s|(<param name=\"versionformat\">)[^<]+(</param>)|\\1${NEW_VER}\\2|" \
	"${ROOT_DIR}/src-rpm/opensuse/_service"
rewrite_sed "s/^(Version:[[:space:]]+)[^[:space:]]+/\\1${NEW_VER}/" \
	"${ROOT_DIR}/src-rpm/opensuse/minder-kmp.spec"
rewrite_sed "s/^(Version:[[:space:]]+)[^[:space:]]+/\\1${NEW_VER}/" \
	"${ROOT_DIR}/src-rpm/opensuse/minder-dkms.spec"

# ALT Linux specs
rewrite_sed "s/^(Version:[[:space:]]+)[^[:space:]]+/\\1${NEW_VER}/" \
	"${ROOT_DIR}/src-rpm/altlinux/kernel-source-minder.spec"
rewrite_sed "s/^(%define module_version[[:space:]]+)[^[:space:]]+/\\1${NEW_VER}/" \
	"${ROOT_DIR}/src-rpm/altlinux/kernel-modules-minder.spec"
rewrite_sed "s/^(Version:[[:space:]]+)[^[:space:]]+/\\1${NEW_VER}/" \
	"${ROOT_DIR}/src-rpm/altlinux/minder-dkms.spec"

# PCLinuxOS, Mandriva-family & Generic RPM specs
rewrite_sed "s/^(Version:[[:space:]]+)[^[:space:]]+/\\1${NEW_VER}/" \
	"${ROOT_DIR}/src-rpm/pclinuxos/dkms-minder.spec"
rewrite_sed "s/^(Version:[[:space:]]+)[^[:space:]]+/\\1${NEW_VER}/" \
	"${ROOT_DIR}/src-rpm/mandriva-family/dkms-minder.spec"
rewrite_sed "s/^(Version:[[:space:]]+)[^[:space:]]+/\\1${NEW_VER}/" \
	"${ROOT_DIR}/src-rpm/generic/minder-dkms.spec"
rewrite_sed "s/^(Version:[[:space:]]+)[^[:space:]]+/\\1${NEW_VER}/" \
	"${ROOT_DIR}/src-rpm/generic/minder-source.spec"

echo "Synchronized Minder version: ${OLD_VER} -> ${NEW_VER}"
