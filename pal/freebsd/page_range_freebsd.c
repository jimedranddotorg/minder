/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Minder Binder IPC - FreeBSD Page Range & cdev_pager VM Backing
 */

#include "minder_pal.h"
#include "bsd_priv.h"

#include <sys/types.h>
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/malloc.h>
#include <sys/lock.h>
#include <sys/mutex.h>
#include <sys/proc.h>
#include <sys/mman.h>
#include <sys/uio.h>

#include <vm/vm.h>
#include <vm/pmap.h>
#include <vm/vm_map.h>
#include <vm/vm_object.h>
#include <vm/vm_page.h>
#include <vm/vm_pager.h>
#include <vm/vm_kern.h>

MALLOC_DECLARE(M_MINDER);

struct minder_pal_page_range {
	struct mtx lock;
	vm_object_t vm_obj;
	struct vmspace *vmspace;
	vm_offset_t vma_addr;
	size_t size;
	size_t num_pages;
	vm_page_t *pages;
	uint32_t *use_counts;
};

static int minder_cdev_pg_fault(vm_object_t vm_obj,
				vm_ooffset_t offset,
				int prot,
				vm_page_t *mres)
{
	struct minder_pal_page_range *pr =
		(struct minder_pal_page_range *)vm_obj->handle;
	vm_pindex_t pidx = OFF_TO_IDX(offset);
	vm_page_t pg;

	(void)prot;
	if (!pr || pidx >= pr->num_pages)
		return VM_PAGER_FAIL;

	mtx_lock(&pr->lock);
	pg = pr->pages[pidx];
	mtx_unlock(&pr->lock);
	if (!pg)
		return VM_PAGER_FAIL;

	vm_page_busy_acquire(pg, VM_ALLOC_WAITFAIL);
	vm_page_replace(pg, vm_obj, pidx, *mres);
	*mres = pg;
	vm_page_valid(pg);
	return VM_PAGER_OK;
}

static int minder_cdev_pg_ctor(void *handle,
			       vm_ooffset_t size,
			       vm_prot_t prot,
			       vm_ooffset_t foff,
			       struct ucred *cred,
			       u_short *color)
{
	(void)handle;
	(void)size;
	(void)prot;
	(void)foff;
	(void)cred;
	if (color)
		*color = 0;
	return 0;
}

static void minder_cdev_pg_dtor(void *handle)
{
	struct minder_pal_page_range *pr =
		(struct minder_pal_page_range *)handle;
	if (!pr)
		return;
	mtx_lock(&pr->lock);
	pr->vm_obj = NULL;
	mtx_unlock(&pr->lock);
}

static const struct cdev_pager_ops minder_cdev_pager_ops = {
	.cdev_pg_fault = minder_cdev_pg_fault,
	.cdev_pg_ctor = minder_cdev_pg_ctor,
	.cdev_pg_dtor = minder_cdev_pg_dtor,
};

size_t minder_pal_page_size(void)
{
	return PAGE_SIZE;
}

minder_pal_page_range_t *minder_pal_page_range_create(void)
{
	struct minder_pal_page_range *pr =
		malloc(sizeof(*pr), M_MINDER, M_WAITOK | M_ZERO);
	if (pr)
		mtx_init(&pr->lock, "minder_pr", NULL, MTX_DEF);
	return pr;
}

void minder_pal_page_range_destroy(minder_pal_page_range_t *pr)
{
	size_t i;

	if (!pr)
		return;

	if (pr->vm_obj) {
		vm_object_deallocate(pr->vm_obj);
		pr->vm_obj = NULL;
	}

	if (pr->pages) {
		for (i = 0; i < pr->num_pages; ++i) {
			if (pr->pages[i]) {
				vm_page_unwire_noq(pr->pages[i]);
				vm_page_free(pr->pages[i]);
				pr->pages[i] = NULL;
			}
		}
		free(pr->pages, M_MINDER);
		pr->pages = NULL;
	}
	if (pr->use_counts) {
		free(pr->use_counts, M_MINDER);
		pr->use_counts = NULL;
	}
	mtx_destroy(&pr->lock);
	free(pr, M_MINDER);
}

int minder_pal_page_range_register_vma(minder_pal_page_range_t *pr,
				       void *os_vma,
				       uint64_t *out_addr,
				       size_t *out_size)
{
	struct minder_freebsd_vm_ctx *vctx =
		(struct minder_freebsd_vm_ctx *)os_vma;
	size_t len, npages;
	vm_object_t obj;

	if (!pr || !vctx)
		return -EINVAL;
	len = vctx->obj ? vctx->obj->size * PAGE_SIZE : MINDER_SZ_4M;
	if (len == 0)
		len = MINDER_SZ_4M;
	if (len > MINDER_SZ_4M)
		len = MINDER_SZ_4M;
	npages = len / PAGE_SIZE;

	mtx_lock(&pr->lock);
	if (pr->pages) {
		mtx_unlock(&pr->lock);
		return -EBUSY;
	}

	pr->pages = malloc(sizeof(vm_page_t) * npages, M_MINDER,
			   M_WAITOK | M_ZERO);
	pr->use_counts = malloc(sizeof(uint32_t) * npages, M_MINDER,
				M_WAITOK | M_ZERO);
	pr->num_pages = npages;
	pr->size = npages * PAGE_SIZE;
	pr->vmspace = curproc->p_vmspace;
	mtx_unlock(&pr->lock);

	obj = cdev_pager_allocate(pr, OBJT_DEVICE, &minder_cdev_pager_ops,
				  pr->size, VM_PROT_READ, 0,
				  curthread->td_ucred);
	if (!obj)
		return -ENOMEM;

	mtx_lock(&pr->lock);
	pr->vm_obj = obj;
	/* Resolved against curproc->p_vmspace once kern_mmap inserts the mapping. */
	pr->vma_addr = PAGE_SIZE;
	mtx_unlock(&pr->lock);

	vctx->obj = obj;
	vctx->pr = pr;
	*out_addr = (uint64_t)pr->vma_addr;
	*out_size = pr->size;
	return 0;
}

int minder_pal_page_range_use(minder_pal_page_range_t *pr,
			      size_t start_page,
			      size_t end_page)
{
	size_t i;

	if (!pr)
		return -EINVAL;

	for (i = start_page; i < end_page; ++i) {
		vm_page_t pg = NULL;

		mtx_lock(&pr->lock);
		if (!pr->pages || i >= pr->num_pages) {
			mtx_unlock(&pr->lock);
			return -EINVAL;
		}
		pg = pr->pages[i];
		if (!pg) {
			mtx_unlock(&pr->lock);
			pg = vm_page_alloc_noobj(VM_ALLOC_WIRED | VM_ALLOC_ZERO);
			if (!pg)
				return -ENOMEM;
			mtx_lock(&pr->lock);
			if (!pr->pages[i]) {
				pr->pages[i] = pg;
			} else {
				vm_page_unwire_noq(pg);
				vm_page_free(pg);
			}
		}
		pr->use_counts[i]++;
		mtx_unlock(&pr->lock);
	}
	return 0;
}

void minder_pal_page_range_stop_using(minder_pal_page_range_t *pr,
				      size_t start_page,
				      size_t end_page)
{
	size_t i;

	if (!pr || start_page >= end_page)
		return;

	mtx_lock(&pr->lock);
	if (!pr->pages) {
		mtx_unlock(&pr->lock);
		return;
	}
	if (end_page > pr->num_pages)
		end_page = pr->num_pages;
	for (i = start_page; i < end_page; ++i) {
		if (pr->use_counts[i] > 0)
			pr->use_counts[i]--;
	}
	mtx_unlock(&pr->lock);
}

static int bsd_page_rw(struct minder_pal_page_range *pr,
		       size_t offset,
		       void *buf,
		       size_t len,
		       bool is_write,
		       bool from_user,
		       bool zero)
{
	size_t rem = len;
	size_t off = offset;
	char *p = (char *)buf;

	while (rem > 0) {
		size_t idx = off / PAGE_SIZE;
		size_t pg_off = off % PAGE_SIZE;
		size_t chunk = min(rem, PAGE_SIZE - pg_off);
		vm_page_t pg;
		void *va;
		int rc = 0;

		mtx_lock(&pr->lock);
		if (!pr->pages || idx >= pr->num_pages || !pr->pages[idx]) {
			mtx_unlock(&pr->lock);
			return -EFAULT;
		}
		pg = pr->pages[idx];
		mtx_unlock(&pr->lock);

		va = (void *)pmap_quick_enter_page(pg);
		if (zero)
			memset((char *)va + pg_off, 0, chunk);
		else if (from_user)
			rc = copyin((const void *)p, (char *)va + pg_off, chunk);
		else if (is_write)
			memcpy((char *)va + pg_off, p, chunk);
		else
			memcpy(p, (const char *)va + pg_off, chunk);
		pmap_quick_remove_page((vm_offset_t)va);
		if (rc != 0)
			return -EFAULT;

		rem -= chunk;
		off += chunk;
		if (!zero)
			p += chunk;
	}
	return 0;
}

int minder_pal_page_range_copy_from_user(minder_pal_page_range_t *pr,
					 size_t offset,
					 uint64_t user_addr,
					 size_t len)
{
	return bsd_page_rw(pr, offset, (void *)(uintptr_t)user_addr, len,
			   true, true, false);
}

int minder_pal_page_range_read(minder_pal_page_range_t *pr,
			       size_t offset,
			       void *dst,
			       size_t len)
{
	return bsd_page_rw(pr, offset, dst, len, false, false, false);
}

int minder_pal_page_range_write(minder_pal_page_range_t *pr,
				size_t offset,
				const void *src,
				size_t len)
{
	return bsd_page_rw(pr, offset, (void *)(uintptr_t)src, len,
			   true, false, false);
}

int minder_pal_page_range_zero(minder_pal_page_range_t *pr,
			       size_t offset,
			       size_t len)
{
	return bsd_page_rw(pr, offset, NULL, len, true, false, true);
}
