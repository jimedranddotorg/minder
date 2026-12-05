/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Minder Binder IPC - FreeBSD PAL Internal Declarations
 */

#ifndef _MINDER_FREEBSD_PRIV_H_
#define _MINDER_FREEBSD_PRIV_H_

#include <sys/types.h>
#include <sys/param.h>
#include <sys/selinfo.h>
#include <sys/event.h>
#include <vm/vm.h>
#include <vm/vm_object.h>

#include "minder_core.h"

struct minder_bsd_file_priv {
	minder_process_t *proc;
	struct minder_pal_poll *poll;
	uint32_t fflags;
};

struct minder_freebsd_vm_ctx {
	vm_object_t obj;
	struct cdev *cdev;
	struct minder_pal_page_range *pr;
};

void minder_freebsd_poll_wakeup(struct minder_pal_poll *poll);
struct selinfo *minder_freebsd_poll_selinfo(struct minder_pal_poll *poll);
struct knlist *minder_freebsd_poll_knlist(struct minder_pal_poll *poll);

int minder_freebsd_mmap_single_impl(minder_process_t *proc,
				    vm_ooffset_t *offset,
				    vm_size_t size,
				    vm_object_t *object,
				    int nprot);

#endif /* _MINDER_FREEBSD_PRIV_H_ */
