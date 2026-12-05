# SPDX-License-Identifier: BSD-3-Clause
#
# Minder Binder IPC - DragonFly BSD Kernel Module Makefile (<bsd.kmod.mk>)

.PATH: ${.CURDIR} ${.CURDIR}/../../core

KMOD=	minder
SRCS=	pal_dragonfly.c page_range_dragonfly.c minder_dragonfly.c

CFLAGS+= -std=gnu11 -DMINDER_KERNEL=1 -DMINDER_OS_DRAGONFLY=1 \
	 -I${.CURDIR}/../../include -I${.CURDIR}

MINDER_CORE_SRCS= \
	debug.cpp \
	stats.cpp \
	work_item.cpp \
	node.cpp \
	context.cpp \
	freeze.cpp \
	allocation.cpp \
	transaction.cpp \
	process.cpp \
	thread.cpp \
	core_api.cpp

OBJS+=	${MINDER_CORE_SRCS:R:S/$/.o/}

MINDER_CXX?=	c++
MINDER_CXX_INC!= ${MINDER_CXX} -print-file-name=include

# Strip C-only flags while preserving DragonFly kernel ABI/codegen flags
MINDER_CXXFLAGS= ${CFLAGS:N-std=*:N-Wstrict-prototypes:N-Wmissing-prototypes:N-Wold-style-definition:N-Wnested-externs:N-Wredundant-decls:N-Werror=strict-prototypes:N-nostdinc:N-isystem*:N-I*} \
	-std=gnu++17 -ffreestanding -fno-exceptions -fno-rtti \
	-fno-threadsafe-statics -fno-use-cxa-atexit \
	-fno-unwind-tables -fno-asynchronous-unwind-tables -fno-common \
	-nostdinc -isystem ${MINDER_CXX_INC} \
	-I${.CURDIR}/../../include -I${.CURDIR}/../../core \
	-DMINDER_KERNEL=1 -DMINDER_OS_DRAGONFLY=1 -DMINDER_KERNEL_BUILD=1 \
	-Wall -Wextra -Wno-unused-parameter

.for _src in ${MINDER_CORE_SRCS}
${_src:R}.o: ${_src}
	${MINDER_CXX} ${MINDER_CXXFLAGS} -c ${.IMPSRC} -o ${.TARGET}
.endfor

.include <bsd.kmod.mk>
