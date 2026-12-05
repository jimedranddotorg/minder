/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Minder Binder IPC - NetBSD PAL Internal Declarations
 */

#ifndef _MINDER_NETBSD_PRIV_H_
#define _MINDER_NETBSD_PRIV_H_

#include <sys/types.h>
#include <sys/param.h>
#include <sys/select.h>
#include <sys/event.h>
#include <uvm/uvm_extern.h>
#include <uvm/uvm_object.h>

#include "minder_core.h"

struct minder_nb_file_priv {
	minder_process_t *proc;
	struct minder_pal_poll *poll;
	uint32_t fflags;
};

struct minder_nb_vm_ctx {
	struct uvm_object *uobj;
	size_t req_size;
	struct minder_pal_page_range *pr;
};

int minder_netbsd_pal_init(void);
void minder_netbsd_pal_fini(void);

struct selinfo *minder_netbsd_poll_selinfo(struct minder_pal_poll *poll);
struct klist *minder_netbsd_poll_klist(struct minder_pal_poll *poll);

#endif /* _MINDER_NETBSD_PRIV_H_ */
