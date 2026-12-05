#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DEFAULT_VERSION="$(tr -d '[:space:]' < "${ROOT_DIR}/VERSION" 2>/dev/null || echo '2.0.0')"

usage() {
	cat <<'EOF'
Usage: scripts/release-helper.sh <subcommand> [args...]

Subcommands:
  source [version] [outdir]
      Build clean raw source tarballs (minder-<ver>.tar.gz and .tar.xz).

  kmod --kdir <dir> --target <slug> [options]
      Compile minder.ko in an isolated copy and package a hybrid deployable
      binary+source tarball (.tar.xz / .tar.gz).
      Options:
        --arch <arch>           Target architecture name (default: uname -m)
        --kernel-arch <karch>   Kernel ARCH= override (e.g. arm64, riscv, s390)
        --cross-compile <pfx>   CROSS_COMPILE= prefix (e.g. aarch64-linux-gnu-)
        --llvm                  Pass LLVM=1 (Clang + LLD + llvm-nm)
        --cc <compiler>         Explicit CC= override
        --cxx <compiler>        Explicit MINDER_CXX= override
        --compiler <label>      Metadata compiler label for METADATA.env
        --version <ver>         Version string (default: VERSION file)
        --outdir <dir>          Output directory (default: ./dist)
        --formats <list>        Archive formats: xz, gz, xz,gz (default: xz)

  deb [outdir]
      Build minder-dkms_<ver>-1_all.deb plus Debian source (.dsc, .tar.xz).

  rpm <flavor> [outdir] [options]
      Build RPM + SRPM packages for a target flavor:
        generic | opensuse-dkms | opensuse-kmp | altlinux | pclinuxos | mandriva-family
      Options:
        --srpm-only             Build .src.rpm only (skip binary/noarch build)
        --distro-tag <tag>      Distro suffix tag for non-colliding release asset names
        --version <ver>         Override version

  bsd-pkg <freebsd|dragonfly|netbsd|openbsd> [options]
      Build native installable BSD package (.pkg / .tgz) via packaging/bsd/build-bsd-pkg.sh.

  next-version [--bump custom|patch|minor|major|current] [--input <ver>]
      Validate an explicit release number or compute the next semver version from
      VERSION and git tags (no leading 'v').

  checksums <dir>
      Generate sorted SHA256SUMS.txt covering all assets inside <dir>.

  notes <version> <dir> <outfile>
      Generate release notes markdown for <version> summarizing assets in <dir>.

  prepare <version>
      Update version metadata cleanly, run tests & packaging checks, and print
      the exact tag commands (without leading 'v').
EOF
}

validate_semver_no_v() {
	local ver="$1"
	case "${ver}" in
		v*|V*)
			echo "error: version must not have a leading 'v' prefix (got '${ver}'; expected e.g. '2.0.0')" >&2
			return 1
			;;
	esac
	if [[ ! "${ver}" =~ ^[0-9]+\.[0-9]+\.[0-9]+([.-][0-9A-Za-z.-]+)?$ ]]; then
		echo "error: invalid semantic version '${ver}' (expected MAJOR.MINOR.PATCH, e.g. 2.0.0)" >&2
		return 1
	fi
	return 0
}

cmd_next_version() {
	local bump="custom"
	local input_ver=""

	while [ "$#" -gt 0 ]; do
		case "$1" in
			--bump) bump="${2:?missing argument for --bump}"; shift 2 ;;
			--input) input_ver="${2-}"; shift 2 ;;
			*)
				echo "error: unknown option '$1' for next-version" >&2
				exit 1
				;;
		esac
	done

	if [ -n "${input_ver}" ]; then
		validate_semver_no_v "${input_ver}"
		printf '%s\n' "${input_ver}"
		return 0
	fi

	case "${bump}" in
		custom)
			echo "error: --bump custom requires a non-empty release number (--input) or selecting patch|minor|major|current" >&2
			return 1
			;;
		current)
			validate_semver_no_v "${DEFAULT_VERSION}"
			printf '%s\n' "${DEFAULT_VERSION}"
			return 0
			;;
		patch|minor|major)
			local candidates=("${DEFAULT_VERSION%%-*}")
			if command -v git >/dev/null 2>&1 && git -C "${ROOT_DIR}" rev-parse --git-dir >/dev/null 2>&1; then
				while IFS= read -r tag; do
					if [[ "${tag}" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]]; then
						candidates+=("${tag}")
					fi
				done < <(git -C "${ROOT_DIR}" tag -l)
			fi
			local latest
			latest="$(printf '%s\n' "${candidates[@]}" | sort -V | tail -n 1)"
			local maj min pat
			IFS='.' read -r maj min pat <<< "${latest}"
			case "${bump}" in
				patch) pat=$((pat + 1)) ;;
				minor) min=$((min + 1)); pat=0 ;;
				major) maj=$((maj + 1)); min=0; pat=0 ;;
			esac
			printf '%s.%s.%s\n' "${maj}" "${min}" "${pat}"
			;;
		*)
			echo "error: invalid --bump mode '${bump}' (expected custom|patch|minor|major|current)" >&2
			return 1
			;;
	esac
}

cmd_bsd_pkg() {
	exec "${ROOT_DIR}/packaging/bsd/build-bsd-pkg.sh" "$@"
}

check_ko_cleanliness() {
	local ko_path="$1"
	local cross_pfx="$2"
	local nm_bin="nm"
	local readelf_bin="readelf"

	if [ -n "${cross_pfx}" ] && command -v "${cross_pfx}nm" >/dev/null 2>&1; then
		nm_bin="${cross_pfx}nm"
	elif command -v llvm-nm >/dev/null 2>&1; then
		nm_bin="llvm-nm"
	fi

	if [ -n "${cross_pfx}" ] && command -v "${cross_pfx}readelf" >/dev/null 2>&1; then
		readelf_bin="${cross_pfx}readelf"
	elif command -v llvm-readelf >/dev/null 2>&1; then
		readelf_bin="llvm-readelf"
	fi

	if "${nm_bin}" -u "${ko_path}" 2>/dev/null | grep -qE '__cxa_|_Zn|_Zd|_ZTV|_Unwind_|__gxx_'; then
		echo "error: ${ko_path} contains forbidden C++ runtime symbol references:" >&2
		"${nm_bin}" -u "${ko_path}" | grep -E '__cxa_|_Zn|_Zd|_ZTV|_Unwind_|__gxx_' >&2
		return 1
	fi

	if "${readelf_bin}" -S "${ko_path}" 2>/dev/null | grep -qE '\.init_array|\.ctors|\.eh_frame'; then
		echo "error: ${ko_path} contains forbidden C++ runtime ELF sections:" >&2
		"${readelf_bin}" -S "${ko_path}" | grep -E '\.init_array|\.ctors|\.eh_frame' >&2
		return 1
	fi
	return 0
}

cmd_source() {
	local ver="${1:-${DEFAULT_VERSION}}"
	local outdir="${2:-${ROOT_DIR}/dist}"

	mkdir -p "${outdir}"
	"${ROOT_DIR}/scripts/make-source-tarball.sh" "${ver}"
	if [ "$(cd "${outdir}" && pwd)" != "$(cd "${ROOT_DIR}/dist" && pwd)" ]; then
		cp -f "${ROOT_DIR}/dist/minder-${ver}.tar.gz" "${outdir}/"
		cp -f "${ROOT_DIR}/dist/minder-${ver}.tar.xz" "${outdir}/"
	fi
	echo "Prepared source archives in ${outdir}"
}

cmd_kmod() {
	local kdir=""
	local target_slug="linux"
	local arch_name=""
	local kernel_arch=""
	local cross_compile=""
	local use_llvm=0
	local cc_override=""
	local cxx_override=""
	local compiler_label=""
	local ver="${DEFAULT_VERSION}"
	local outdir="${ROOT_DIR}/dist"
	local formats="xz"

	while [ "$#" -gt 0 ]; do
		case "$1" in
			--kdir) kdir="${2:?}"; shift 2 ;;
			--target) target_slug="${2:?}"; shift 2 ;;
			--arch) arch_name="${2:?}"; shift 2 ;;
			--kernel-arch) kernel_arch="${2:?}"; shift 2 ;;
			--cross-compile) cross_compile="${2:?}"; shift 2 ;;
			--llvm) use_llvm=1; shift ;;
			--cc) cc_override="${2:?}"; shift 2 ;;
			--cxx) cxx_override="${2:?}"; shift 2 ;;
			--compiler) compiler_label="${2:?}"; shift 2 ;;
			--version) ver="${2:?}"; shift 2 ;;
			--outdir) outdir="${2:?}"; shift 2 ;;
			--formats) formats="${2:?}"; shift 2 ;;
			*)
				echo "error: unknown option '$1' for kmod" >&2
				exit 1
				;;
		esac
	done

	if [ -z "${kdir}" ] || [ ! -d "${kdir}" ]; then
		echo "error: valid --kdir is required (got '${kdir}')" >&2
		exit 1
	fi

	[ -z "${arch_name}" ] && arch_name="$(uname -m)"
	if [ -z "${compiler_label}" ]; then
		if [ "${use_llvm}" -eq 1 ]; then
			compiler_label="clang"
		else
			compiler_label="${cc_override:-gcc}"
		fi
	fi

	local tmp_work
	tmp_work="$(mktemp -d)"
	# shellcheck disable=SC2064
	trap "rm -rf '${tmp_work}'" RETURN

	mkdir -p "${tmp_work}/src/pal"
	cp -a \
		"${ROOT_DIR}/VERSION" \
		"${ROOT_DIR}/Kbuild" \
		"${ROOT_DIR}/Makefile" \
		"${ROOT_DIR}/dkms.conf" \
		"${ROOT_DIR}/include" \
		"${ROOT_DIR}/core" \
		"${ROOT_DIR}/config" \
		"${tmp_work}/src/"
	cp -a "${ROOT_DIR}/pal/linux" "${tmp_work}/src/pal/"

	local kver=""
	if [ -f "${kdir}/include/config/kernel.release" ]; then
		kver="$(tr -d '[:space:]' < "${kdir}/include/config/kernel.release")"
	elif [ -n "$(make -s -C "${kdir}" kernelrelease 2>/dev/null || true)" ]; then
		kver="$(make -s -C "${kdir}" kernelrelease 2>/dev/null)"
	else
		kver="$(basename "$(dirname "${kdir}")")"
	fi

	local make_args=(-C "${kdir}" "M=${tmp_work}/src" "-j$(nproc 2>/dev/null || echo 1)")
	[ -n "${kernel_arch}" ] && make_args+=("ARCH=${kernel_arch}")
	[ -n "${cross_compile}" ] && make_args+=("CROSS_COMPILE=${cross_compile}")
	[ "${use_llvm}" -eq 1 ] && make_args+=("LLVM=1")
	[ -n "${cc_override}" ] && make_args+=("CC=${cc_override}")
	[ -n "${cxx_override}" ] && make_args+=("MINDER_CXX=${cxx_override}")

	echo "Building minder.ko for target=${target_slug} arch=${arch_name} kver=${kver}..."
	make "${make_args[@]}" modules

	local ko_path="${tmp_work}/src/minder.ko"
	check_ko_cleanliness "${ko_path}" "${cross_compile}"

	"${ROOT_DIR}/scripts/package-kmod-tarball.sh" \
		--ko "${ko_path}" \
		--target "${target_slug}" \
		--arch "${arch_name}" \
		--kver "${kver}" \
		--compiler "${compiler_label}" \
		--version "${ver}" \
		--outdir "${outdir}" \
		--formats "${formats}"
}

cmd_deb() {
	local outdir="${1:-${ROOT_DIR}/dist}"
	local ver="${DEFAULT_VERSION}"
	local tmp_deb

	command -v dpkg-buildpackage >/dev/null 2>&1 || {
		echo "error: dpkg-buildpackage is required for 'deb'" >&2
		exit 1
	}

	tmp_deb="$(mktemp -d)"
	# shellcheck disable=SC2064
	trap "rm -rf '${tmp_deb}'" RETURN

	local stage="${tmp_deb}/minder-${ver}"
	mkdir -p "${stage}/pal"
	cp -a \
		"${ROOT_DIR}/VERSION" \
		"${ROOT_DIR}/Kbuild" \
		"${ROOT_DIR}/Makefile" \
		"${ROOT_DIR}/dkms.conf" \
		"${ROOT_DIR}/LICENSE" \
		"${ROOT_DIR}/README.md" \
		"${ROOT_DIR}/include" \
		"${ROOT_DIR}/core" \
		"${ROOT_DIR}/config" \
		"${ROOT_DIR}/debian" \
		"${stage}/"
	cp -a "${ROOT_DIR}/pal/linux" "${stage}/pal/"

	(
		cd "${stage}"
		dpkg-buildpackage -us -uc
	)

	mkdir -p "${outdir}"
	find "${tmp_deb}" -maxdepth 1 -type f \( \
		-name '*.deb' -o -name '*.dsc' -o -name '*.tar.xz' -o -name '*.tar.gz' -o -name '*.changes' -o -name '*.buildinfo' \
	\) -exec cp -f {} "${outdir}/" \;

	echo "Built Debian package artifacts in ${outdir}"
}

emit_rpm_with_tag() {
	local src_file="$1"
	local outdir="$2"
	local tag="$3"
	local base
	base="$(basename "${src_file}")"

	if [ -z "${tag}" ]; then
		cp -f "${src_file}" "${outdir}/${base}"
		return 0
	fi

	case "${base}" in
		*.src.rpm)
			cp -f "${src_file}" "${outdir}/${base%.src.rpm}.${tag}.src.rpm"
			;;
		*.noarch.rpm)
			cp -f "${src_file}" "${outdir}/${base%.noarch.rpm}.${tag}.noarch.rpm"
			;;
		*.x86_64.rpm)
			cp -f "${src_file}" "${outdir}/${base%.x86_64.rpm}.${tag}.x86_64.rpm"
			;;
		*.aarch64.rpm)
			cp -f "${src_file}" "${outdir}/${base%.aarch64.rpm}.${tag}.aarch64.rpm"
			;;
		*.rpm)
			cp -f "${src_file}" "${outdir}/${base%.rpm}.${tag}.rpm"
			;;
	esac
}

cmd_rpm() {
	if [ "$#" -lt 1 ]; then
		echo "error: rpm subcommand requires a flavor argument" >&2
		exit 1
	fi

	local flavor="$1"
	shift

	local outdir="${ROOT_DIR}/dist"
	local srpm_only=0
	local distro_tag=""
	local ver="${DEFAULT_VERSION}"

	if [ "$#" -gt 0 ] && [[ "$1" != --* ]]; then
		outdir="$1"
		shift
	fi

	while [ "$#" -gt 0 ]; do
		case "$1" in
			--srpm-only) srpm_only=1; shift ;;
			--distro-tag) distro_tag="${2:?}"; shift 2 ;;
			--version) ver="${2:?}"; shift 2 ;;
			*)
				echo "error: unknown option '$1' for rpm" >&2
				exit 1
				;;
		esac
	done

	command -v rpmbuild >/dev/null 2>&1 || {
		echo "error: rpmbuild is required for 'rpm'" >&2
		exit 1
	}

	local build_flag="-ba"
	[ "${srpm_only}" -eq 1 ] && build_flag="-bs"

	local tmp_rpm
	tmp_rpm="$(mktemp -d)"
	# shellcheck disable=SC2064
	trap "rm -rf '${tmp_rpm}'" RETURN

	mkdir -p "${tmp_rpm}/"{BUILD,BUILDROOT,RPMS,SOURCES,SPECS,SRPMS} "${outdir}"
	"${ROOT_DIR}/scripts/make-source-tarball.sh" "${ver}" >/dev/null
	cp -f "${ROOT_DIR}/dist/minder-${ver}.tar.gz" "${tmp_rpm}/SOURCES/"

	local specs=()
	local tag_default=""
	case "${flavor}" in
		generic)
			specs=(
				"${ROOT_DIR}/src-rpm/generic/minder-dkms.spec"
				"${ROOT_DIR}/src-rpm/generic/minder-source.spec"
			)
			tag_default="generic"
			;;
		opensuse-dkms)
			specs=("${ROOT_DIR}/src-rpm/opensuse/minder-dkms.spec")
			tag_default="opensuse"
			;;
		opensuse-kmp)
			cp -f \
				"${ROOT_DIR}/src-rpm/opensuse/minder-kmp-preamble" \
				"${ROOT_DIR}/src-rpm/opensuse/minder-kmp.rpmlintrc" \
				"${tmp_rpm}/SOURCES/"
			specs=("${ROOT_DIR}/src-rpm/opensuse/minder-kmp.spec")
			tag_default="opensuse"
			;;
		altlinux)
			specs=(
				"${ROOT_DIR}/src-rpm/altlinux/kernel-source-minder.spec"
				"${ROOT_DIR}/src-rpm/altlinux/minder-dkms.spec"
			)
			tag_default="altlinux"
			;;
		pclinuxos)
			specs=("${ROOT_DIR}/src-rpm/pclinuxos/dkms-minder.spec")
			tag_default=""
			;;
		mandriva-family)
			specs=("${ROOT_DIR}/src-rpm/mandriva-family/dkms-minder.spec")
			tag_default="mandriva"
			;;
		*)
			echo "error: unknown rpm flavor '${flavor}'" >&2
			exit 1
			;;
	esac

	[ -z "${distro_tag}" ] && distro_tag="${tag_default}"

	for sp in "${specs[@]}"; do
		rpmbuild --define "_topdir ${tmp_rpm}" "${build_flag}" "${sp}"
	done

	while IFS= read -r -d '' rpmf; do
		if [ "${flavor}" = "pclinuxos" ] && [[ "${rpmf}" != *.src.rpm ]]; then
			if rpm -qpR "${rpmf}" 2>/dev/null | grep -qi 'systemd'; then
				echo "error: PCLinuxOS RPM unexpectedly requires systemd: ${rpmf}" >&2
				exit 1
			fi
		fi
		emit_rpm_with_tag "${rpmf}" "${outdir}" "${distro_tag}"
	done < <(find "${tmp_rpm}/RPMS" "${tmp_rpm}/SRPMS" -type f -name '*.rpm' -print0)

	echo "Built RPM artifacts for ${flavor} in ${outdir}"
}

cmd_checksums() {
	local dir="${1:?directory required for checksums}"
	if [ ! -d "${dir}" ]; then
		echo "error: directory not found: ${dir}" >&2
		exit 1
	fi
	(
		cd "${dir}"
		rm -f SHA256SUMS.txt
		LC_ALL=C find . -maxdepth 1 -type f ! -name 'SHA256SUMS.txt' -printf '%f\n' | \
			LC_ALL=C sort | xargs -r sha256sum > SHA256SUMS.txt
	)
	echo "Generated ${dir}/SHA256SUMS.txt"
}

cmd_notes() {
	local ver="${1:?version required}"
	local dir="${2:?assets directory required}"
	local outfile="${3:?output markdown file required}"

	local kmod_list bsd_list source_list deb_list rpm_list
	kmod_list="$(cd "${dir}" && LC_ALL=C find . -maxdepth 1 -type f -name 'minder-kmod-*.tar.*' -printf '%f\n' | LC_ALL=C sort | awk '{ printf "- `%s`\n", $0 }' || true)"
	bsd_list="$(cd "${dir}" && LC_ALL=C find . -maxdepth 1 -type f \( -name 'minder-kmod-*.pkg' -o -name 'minder-kmod-*.tgz' \) -printf '%f\n' | LC_ALL=C sort | awk '{ printf "- `%s`\n", $0 }' || true)"
	source_list="$(cd "${dir}" && LC_ALL=C find . -maxdepth 1 -type f -name "minder-${ver}.tar.*" -printf '%f\n' | LC_ALL=C sort | awk '{ printf "- `%s`\n", $0 }' || true)"
	deb_list="$(cd "${dir}" && LC_ALL=C find . -maxdepth 1 -type f \( -name '*.deb' -o -name '*.dsc' -o -name "minder_${ver}*" \) -printf '%f\n' | LC_ALL=C sort | awk '{ printf "- `%s`\n", $0 }' || true)"
	rpm_list="$(cd "${dir}" && LC_ALL=C find . -maxdepth 1 -type f -name '*.rpm' -printf '%f\n' | LC_ALL=C sort | awk '{ printf "- `%s`\n", $0 }' || true)"

	cat > "${outfile}" <<EOF
# Minder ${ver}

Clean-room freestanding **C++17** Android Binder IPC kernel driver (derived from Linux 7.3.7 Binder) with pure **C11** OS Platform Abstraction Layers (PALs).
Linux module name: \`minder.ko\` (\`MODULE_ALIAS("binder_linux")\`).

---

## Quick Deployment — Prebuilt Hybrid Kernel Module Tarballs

Each \`minder-kmod-${ver}-<target>-<arch>-<kver>.tar.xz\` archive ships both the compiled \`prebuilt/minder.ko\` and the bundled \`src/\` tree:

\`\`\`sh
tar -xf minder-kmod-${ver}-<target>-<arch>-<kver>.tar.xz
cd minder-kmod-${ver}-<target>-<arch>-<kver>
sudo ./install.sh
\`\`\`

- **Automatic vermagic matching & fallback:** If your running kernel matches, \`prebuilt/minder.ko\` is installed directly; otherwise \`install.sh\` compiles from bundled \`src/\` against \`/lib/modules/\$(uname -r)/build\`.
- **Automatic module compression:** Matches host kernel module compression (\`.ko.zst\`, \`.ko.xz\`, \`.ko.gz\`, or uncompressed \`.ko\`), or pass \`--compress zst|xz|gz|none\`.
- **Secure Boot (MOK) signing:** Pass \`--sign-key <priv.pem> --sign-cert <cert.der>\` to sign uncompressed \`minder.ko\` before host compression.
- **Clean removal:** Run \`sudo ./uninstall.sh\` (\`--all-kernels\` removes across all kernel versions).

### Included Hybrid Kernel Module Archives
${kmod_list:-_None attached in this run._}

---

## BSD Installable Packages (\`.pkg\` / \`.tgz\`)

- **FreeBSD:** \`sudo pkg add minder-kmod-${ver}-freebsd-*.pkg && sudo kldload /boot/modules/minder.ko\`
- **DragonFly BSD:** \`sudo pkg add minder-kmod-${ver}-dragonfly-*.pkg && sudo kldload /boot/modules.local/minder.ko\`
- **NetBSD:** \`pkg_add minder-kmod-${ver}-netbsd-*.tgz && modload minder\` (identical \`.pkg\` alias also attached)
- **OpenBSD:** \`doas pkg_add minder-kmod-${ver}-openbsd-*.tgz && doas /usr/local/sbin/minder-openbsd-integrate\` (identical \`.pkg\` alias also attached)

${bsd_list:-_None attached in this run._}

---

## Raw Source Archives (Linux DKMS / Custom Builds & BSD PALs)

Contains freestanding \`core/\`, \`include/\`, Linux 6.1–7.3+ PAL, **FreeBSD**, **NetBSD**, **OpenBSD**, and **DragonFly BSD** kernel PALs, plus the host C++17 verification suite:

${source_list:-_None attached in this run._}

---

## Debian / Ubuntu Packages (\`minder-dkms\`)

\`\`\`sh
sudo apt install ./minder-dkms_${ver}-1_all.deb
\`\`\`

${deb_list:-_None attached in this run._}

---

## RPM Packages (openSUSE, ALT Linux, PCLinuxOS, Mageia/OpenMandriva/ROSA, Generic)

> Note: PCLinuxOS packages use SysVinit \`/etc/modprobe.preload.d/minder\` with zero systemd dependencies.

${rpm_list:-_None attached in this run._}

---

## Verification (SHA-256 Checksums & Build Provenance Attestations)

\`\`\`sh
sha256sum -c SHA256SUMS.txt
# Optional GitHub Artifact Attestation verification:
gh attestation verify minder-kmod-*.tar.xz -R jimedranddotorg/minder
\`\`\`
EOF

	echo "Generated release notes at ${outfile}"
}

cmd_prepare() {
	local ver="${1:?version required}"

	"${ROOT_DIR}/scripts/set-version.sh" "${ver}"
	make -C "${ROOT_DIR}" test
	bash -n \
		"${ROOT_DIR}/INSTALL.sh" \
		"${ROOT_DIR}/UNINSTALL.sh" \
		"${ROOT_DIR}/scripts/"*.sh \
		"${ROOT_DIR}/packaging/tarball/"*.sh \
		"${ROOT_DIR}/packaging/bsd/"*.sh

	if command -v shellcheck >/dev/null 2>&1; then
		shellcheck \
			"${ROOT_DIR}/INSTALL.sh" \
			"${ROOT_DIR}/UNINSTALL.sh" \
			"${ROOT_DIR}/scripts/"*.sh \
			"${ROOT_DIR}/packaging/tarball/"*.sh \
			"${ROOT_DIR}/packaging/bsd/"*.sh
	fi

	if command -v rpmspec >/dev/null 2>&1; then
		rpmspec -P "${ROOT_DIR}/src-rpm/generic/minder-dkms.spec" >/dev/null
		rpmspec -P "${ROOT_DIR}/src-rpm/generic/minder-source.spec" >/dev/null
		rpmspec -P "${ROOT_DIR}/src-rpm/pclinuxos/dkms-minder.spec" >/dev/null
		rpmspec -P "${ROOT_DIR}/src-rpm/mandriva-family/dkms-minder.spec" >/dev/null
		rpmspec -P "${ROOT_DIR}/src-rpm/altlinux/kernel-source-minder.spec" >/dev/null
		rpmspec -P "${ROOT_DIR}/src-rpm/altlinux/minder-dkms.spec" >/dev/null
		rpmspec -P "${ROOT_DIR}/src-rpm/opensuse/minder-dkms.spec" >/dev/null
	fi

	cat <<EOF

Minder ${ver} is ready for tagging (note: NO 'v' prefix!).
Next steps:
  git add -A
  git commit -m "chore(release): prepare Minder ${ver}"
  git tag -a "${ver}" -m "Minder ${ver}"
  git push origin HEAD "${ver}"
EOF
}

if [ "$#" -lt 1 ]; then
	usage >&2
	exit 1
fi

SUBCMD="$1"
shift

case "${SUBCMD}" in
	source) cmd_source "$@" ;;
	kmod) cmd_kmod "$@" ;;
	deb) cmd_deb "$@" ;;
	rpm) cmd_rpm "$@" ;;
	bsd-pkg) cmd_bsd_pkg "$@" ;;
	next-version) cmd_next_version "$@" ;;
	checksums) cmd_checksums "$@" ;;
	notes) cmd_notes "$@" ;;
	prepare) cmd_prepare "$@" ;;
	-h|--help|help) usage ;;
	*)
		echo "error: unknown subcommand '${SUBCMD}'" >&2
		usage >&2
		exit 1
		;;
esac
