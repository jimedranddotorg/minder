# SPDX-License-Identifier: GPL-2.0-only
#
# Minder Binder IPC - Linux Kbuild Integration
#
# Builds pure C11 Linux PAL (pal/linux/*.c) + freestanding C++17 core (core/*.cpp)
# into minder.ko (with MODULE_ALIAS("binder_linux")), supporting GCC and Clang.

obj-m := minder.o

minder-y := \
	pal/linux/kdeps.o \
	pal/linux/pal_linux.o \
	pal/linux/page_range.o \
	pal/linux/binderfs.o \
	pal/linux/netlink.o \
	pal/linux/trace.o \
	pal/linux/module.o \
	core/debug.o \
	core/stats.o \
	core/work_item.o \
	core/node.o \
	core/context.o \
	core/freeze.o \
	core/allocation.o \
	core/transaction.o \
	core/process.o \
	core/thread.o \
	core/core_api.o

ccflags-y += -std=gnu11 -DMINDER_KERNEL=1 -DMINDER_OS_LINUX=1 \
	     -I$(src)/include -I$(src)/pal/linux

# Select C++ compiler matching the kernel's C compiler.
ifneq ($(or $(CONFIG_CC_IS_CLANG),$(LLVM)),)
MINDER_CXX ?= $(if $(LLVM_PREFIX),$(LLVM_PREFIX)clang++,clang++$(LLVM_SUFFIX))
else
MINDER_CXX ?= $(CROSS_COMPILE)g++
endif

# Find compiler's own freestanding headers (stddef.h, stdint.h, stdarg.h, stdbool.h)
MINDER_CXX_INC := $(shell $(MINDER_CXX) -print-file-name=include)

# Filter out C-only warnings, std, GCC plugins, and kernel header includes (-I/-isystem/-include)
# while preserving architecture/ABI/mitigation codegen flags (-mcmodel=kernel, -mno-red-zone,
# -mfunction-return=*, -mindirect-branch=*, -fcf-protection=*, -O*, etc.).
MINDER_FILTERED_CFLAGS := $(filter-out \
	-std=% \
	-Wstrict-prototypes -Werror=strict-prototypes \
	-Werror=implicit-int -Werror=implicit-function-declaration \
	-Wimplicit-int -Wimplicit-function-declaration \
	-Wdeclaration-after-statement -Werror=declaration-after-statement \
	-Wdesignated-init -Werror=designated-init \
	-Wno-pointer-sign -Wpointer-sign \
	-Wold-style-definition -Wold-style-declaration -Wmissing-prototypes \
	-Wmissing-parameter-type -Wjump-misses-init -Werror=implicit -Wno-override-init \
	-Wnested-externs -fconserve-stack \
	-Werror=incompatible-pointer-types -Werror=int-conversion \
	-Werror=return-type \
	-Wno-unterminated-string-initialization -Wunterminated-string-initialization \
	-fno-builtin-wcslen \
	-fzero-init-padding-bits=% \
	-fstrict-flex-arrays=% \
	-ftrivial-auto-var-init=% \
	-fplugin=% -fplugin-arg-% \
	-pg -mfentry -mrecord-mcount -mnop-mcount -fpatchable-function-entry=% \
	-g -g% \
	$(CC_FLAGS_FTRACE) \
	-nostdinc -include% -I% -isystem%, \
	$(KBUILD_CFLAGS) $(KBUILD_CPPFLAGS) $(ccflags-y))

# Also drop standalone "-include <file>" / "-isystem <dir>" pairs cleanly via patsubst/python-free trick
MINDER_CXXFLAGS := $(MINDER_FILTERED_CFLAGS) \
	-std=gnu++17 \
	-ffreestanding \
	-fno-exceptions \
	-fno-rtti \
	-fno-threadsafe-statics \
	-fno-use-cxa-atexit \
	-fno-unwind-tables \
	-fno-asynchronous-unwind-tables \
	-fno-common \
	-nostdinc \
	-isystem $(MINDER_CXX_INC) \
	-I$(src)/include \
	-I$(src)/core \
	-DMINDER_KERNEL=1 \
	-DMINDER_OS_LINUX=1 \
	-DMINDER_KERNEL_BUILD=1 \
	-Wall -Wextra -Wno-unused-parameter

# Note: if KBUILD_CPPFLAGS contains "-include .../kconfig.h" as two tokens, strip the next arg safely in shell
quiet_cmd_cxx_o_cpp = CXX $(quiet_modtag)  $@
      cmd_cxx_o_cpp = \
	cxx_flags=""; skip=0; \
	for tok in $(MINDER_CXXFLAGS); do \
		if [ $$skip -eq 1 ]; then skip=0; continue; fi; \
		case "$$tok" in \
			-include|-isystem|-I) skip=1; continue ;; \
		esac; \
		cxx_flags="$$cxx_flags $$tok"; \
	done; \
	$(MINDER_CXX) -Wp,-MMD,$(depfile) \
		-nostdinc -isystem $(MINDER_CXX_INC) \
		-I$(src)/include -I$(src)/core \
		$$cxx_flags -c -o $@ $< \
		$(cmd_ld_single) $(cmd_objtool)

$(obj)/core/%.o: $(src)/core/%.cpp FORCE
	$(call if_changed_dep,cxx_o_cpp)
