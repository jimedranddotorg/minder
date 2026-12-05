#!/usr/bin/env bash
set -euo pipefail

KDIR="${1:-/lib/modules/$(uname -r)/build}"
ARCH_ARG="${ARCH:-}"
CROSS_ARG="${CROSS_COMPILE:-}"
CC_ARG="${CC:-}"
CXX_ARG="${MINDER_CXX:-}"
LLVM_ARG="${LLVM:-}"
JOBS="${JOBS:-$(nproc 2>/dev/null || echo 1)}"

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"

if [ ! -d "${KDIR}" ]; then
	echo "error: kernel build directory not found: ${KDIR}" >&2
	exit 1
fi

MAKE_ARGS=(-C "${ROOT_DIR}" KDIR="${KDIR}" -j"${JOBS}")
[ -n "${ARCH_ARG}" ] && MAKE_ARGS+=(ARCH="${ARCH_ARG}")
[ -n "${CROSS_ARG}" ] && MAKE_ARGS+=(CROSS_COMPILE="${CROSS_ARG}")
[ -n "${LLVM_ARG}" ] && MAKE_ARGS+=(LLVM="${LLVM_ARG}")
[ -n "${CC_ARG}" ] && MAKE_ARGS+=(CC="${CC_ARG}")
[ -n "${CXX_ARG}" ] && MAKE_ARGS+=(MINDER_CXX="${CXX_ARG}")

make "${MAKE_ARGS[@]}" modules

echo "Built ${ROOT_DIR}/minder.ko against ${KDIR}"
if command -v modinfo >/dev/null 2>&1; then
	modinfo "${ROOT_DIR}/minder.ko"
fi
