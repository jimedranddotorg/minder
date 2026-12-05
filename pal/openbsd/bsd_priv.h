/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Minder Binder IPC - OpenBSD PAL Internal Declarations
 */

#ifndef _MINDER_OPENBSD_PRIV_H_
#define _MINDER_OPENBSD_PRIV_H_

#include <sys/types.h>
#include <sys/param.h>
#include <sys/event.h>
#include <uvm/uvm_extern.h>

#include "minder_core.h"

struct minder_ob_file_priv {
	minder_process_t *proc;
	struct minder_pal_poll *poll;
	struct minder_pal_page_range *pr;
	pid_t pid;
	unsigned int unit;
	uint32_t fflags;
};

struct minder_ob_vm_ctx {
	size_t req_size;
	struct minder_ob_file_priv *priv;
	struct minder_pal_page_range *pr;
};

int minder_openbsd_pal_init(void);
void minder_openbsd_pal_fini(void);

struct klist *minder_openbsd_poll_klist(struct minder_pal_poll *poll);
paddr_t minder_openbsd_page_range_mmap_pa(struct minder_pal_page_range *pr,
					  off_t offset);

#endif /* _MINDER_OPENBSD_PRIV_H_ */
