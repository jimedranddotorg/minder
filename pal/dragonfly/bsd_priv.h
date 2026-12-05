/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Minder Binder IPC - DragonFly BSD PAL Internal Declarations
 */

#ifndef _MINDER_DRAGONFLY_PRIV_H_
#define _MINDER_DRAGONFLY_PRIV_H_

#include <sys/types.h>
#include <sys/param.h>
#include <sys/event.h>
#include <vm/vm.h>
#include <vm/vm_object.h>

#include "minder_core.h"

struct minder_df_file_priv {
	minder_process_t *proc;
	struct minder_pal_poll *poll;
	uint32_t fflags;
};

struct minder_df_vm_ctx {
	vm_object_t obj;
	size_t req_size;
	struct minder_pal_page_range *pr;
};

struct kqinfo *minder_dragonfly_poll_kqinfo(struct minder_pal_poll *poll);

#endif /* _MINDER_DRAGONFLY_PRIV_H_ */
