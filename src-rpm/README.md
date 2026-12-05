# Minder RPM Source & Packaging Matrix

This directory provides distribution-tailored RPM `.spec` files and source
packaging metadata across multiple RPM families:

| Directory | Target Distributions | Packages | Init / Udev | Notes |
| --- | --- | --- | --- | --- |
| [opensuse/](opensuse/) | openSUSE Tumbleweed / Leap / MicroOS / SLES | `minder-kmp`, `minder-dkms` | `modules-load.d` + `udev` | OBS `%kernel_module_package` multi-flavour KMP + DKMS |
| [altlinux/](altlinux/) | ALT Linux (`p10`, `p11`, `Sisyphus`) | `kernel-source-minder`, `kernel-modules-minder`, `minder-dkms` | `modules-load.d` + `udev` | Follows `rpm-build-kernel` source + `%flavour` split |
| [pclinuxos/](pclinuxos/) | PCLinuxOS | `dkms-minder` | `/etc/modprobe.preload.d/minder` + `udev` | SysVinit-only; zero systemd deps, macros, or unit paths |
| [mandriva-family/](mandriva-family/) | Mageia, OpenMandriva Lx, ROSA Linux | `dkms-minder` | `modules-load.d` + `udev` | Safe `%mkrel` fallback; supports GCC and Clang kernels |
| [generic/](generic/) | Any RPM 4.x–6.x Linux distribution | `minder-dkms`, `minder-source` | `modules-load.d` + `udev` | Zero vendor-specific macros; includes pure raw source RPM |

## Creating the Upstream Raw Source Tarball

From the repository root:

```sh
./scripts/make-source-tarball.sh 2.0.0
```

This generates clean archives under `dist/minder-2.0.0.tar.gz` and
`dist/minder-2.0.0.tar.xz` ready to copy into `~/rpmbuild/SOURCES/` or an OBS
source checkout.

## Building Quick Reference

- **Release Helper CLI:**
  `./scripts/release-helper.sh rpm generic dist` (supports `generic`, `opensuse-dkms`, `opensuse-kmp`, `altlinux`, `pclinuxos`, `mandriva-family`)
- **Generic RPM / DKMS:**
  `cp dist/minder-2.0.0.tar.gz ~/rpmbuild/SOURCES/ && rpmbuild -ba src-rpm/generic/minder-dkms.spec`
- **PCLinuxOS:**
  `cp dist/minder-2.0.0.tar.gz ~/rpmbuild/SOURCES/ && rpmbuild -ba src-rpm/pclinuxos/dkms-minder.spec`
- **Mageia / OpenMandriva / ROSA:**
  `cp dist/minder-2.0.0.tar.gz ~/rpmbuild/SOURCES/ && rpmbuild -ba src-rpm/mandriva-family/dkms-minder.spec`
- **openSUSE OBS / osc:**
  Use files inside `src-rpm/opensuse/` with `osc build`.
- **ALT Linux (Hasher / Gear):**
  Build `kernel-source-minder.spec` first, then `kernel-modules-minder.spec` per kernel flavour (or use `minder-dkms.spec`).
