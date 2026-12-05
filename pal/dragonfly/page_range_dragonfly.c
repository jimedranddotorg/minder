/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Minder Binder IPC - DragonFly BSD vm_object Page Range Backing
 */

#include "minder_pal.h"
#include "bsd_priv.h"

#include <sys/types.h>
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/malloc.h>
#include <sys/lock.h>
#include <sys/mman.h>

#include <vm/vm.h>
#include <vm/pmap.h>
#include <vm/vm_object.h>
#include <vm/vm_page.h>
#include <vm/vm_page2.h>
#include <vm/vm_kern.h>

MALLOC_DECLARE(M_MINDER);

struct minder_pal_page_range {
	struct lock lk;
	vm_object_t vm_obj;
	vm_offset_t scratch_kva;
	size_t size;
	size_t num_pages;
	vm_page_t *pages;
	uint32_t *use_counts;
};

size_t minder_pal_page_size(void)
{
	return PAGE_SIZE;
}

minder_pal_page_range_t *minder_pal_page_range_create(void)
{
	struct minder_pal_page_range *pr =
		kmalloc(sizeof(*pr), M_MINDER, M_WAITOK | M_ZERO);
	if (pr) {
		lockinit(&pr->lk, "minderpr", 0, 0);
		pr->scratch_kva = kmem_alloc_nofault(&kernel_map, 1);
	}
	return pr;
}

void minder_pal_page_range_destroy(minder_pal_page_range_t *pr)
{
	size_t i;

	if (!pr)
		return;

	if (pr->pages) {
		for (i = 0; i < pr->num_pages; ++i) {
			if (pr->pages[i]) {
				vm_page_busy_wait(pr->pages[i], FALSE,
						  "mndunw");
				vm_page_unwire(pr->pages[i], 0);
				vm_page_free(pr->pages[i]);
				pr->pages[i] = NULL;
			}
		}
		kfree(pr->pages, M_MINDER);
		pr->pages = NULL;
	}
	if (pr->use_counts) {
		kfree(pr->use_counts, M_MINDER);
		pr->use_counts = NULL;
	}
	if (pr->vm_obj) {
		vm_object_deallocate(pr->vm_obj);
		pr->vm_obj = NULL;
	}
	if (pr->scratch_kva) {
		kmem_free(&kernel_map, pr->scratch_kva, PAGE_SIZE);
		pr->scratch_kva = 0;
	}
	lockuninit(&pr->lk);
	kfree(pr, M_MINDER);
}

int minder_pal_page_range_register_vma(minder_pal_page_range_t *pr,
				       void *os_vma,
				       uint64_t *out_addr,
				       size_t *out_size)
{
	struct minder_df_vm_ctx *vctx = (struct minder_df_vm_ctx *)os_vma;
	size_t len, npages;
	vm_object_t obj;

	if (!pr || !vctx || !pr->scratch_kva)
		return -EINVAL;

	len = vctx->req_size ? vctx->req_size : MINDER_SZ_4M;
	if (len > MINDER_SZ_4M)
		len = MINDER_SZ_4M;
	npages = len / PAGE_SIZE;
	if (npages == 0)
		return -EINVAL;

	lockmgr(&pr->lk, LK_EXCLUSIVE);
	if (pr->pages) {
		lockmgr(&pr->lk, LK_RELEASE);
		return -EBUSY;
	}

	obj = vm_object_allocate(OBJT_DEFAULT, npages);
	if (!obj) {
		lockmgr(&pr->lk, LK_RELEASE);
		return -ENOMEM;
	}

	pr->pages = kmalloc(sizeof(vm_page_t) * npages, M_MINDER,
			    M_WAITOK | M_ZERO);
	pr->use_counts = kmalloc(sizeof(uint32_t) * npages, M_MINDER,
				 M_WAITOK | M_ZERO);
	pr->vm_obj = obj;
	pr->num_pages = npages;
	pr->size = npages * PAGE_SIZE;
	lockmgr(&pr->lk, LK_RELEASE);

	vm_object_reference(obj);
	vctx->obj = obj;
	vctx->pr = pr;

	*out_addr = PAGE_SIZE;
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
		vm_page_t pg;

		lockmgr(&pr->lk, LK_EXCLUSIVE);
		if (!pr->pages || !pr->vm_obj || i >= pr->num_pages) {
			lockmgr(&pr->lk, LK_RELEASE);
			return -EINVAL;
		}
		pg = pr->pages[i];
		if (!pg) {
			vm_object_hold(pr->vm_obj);
			pg = vm_page_grab(pr->vm_obj, (vm_pindex_t)i,
					  VM_ALLOC_NORMAL | VM_ALLOC_ZERO);
			if (pg) {
				vm_page_wire(pg);
				vm_page_wakeup(pg);
			}
			vm_object_drop(pr->vm_obj);
			if (!pg) {
				lockmgr(&pr->lk, LK_RELEASE);
				return -ENOMEM;
			}
			pr->pages[i] = pg;
		}
		pr->use_counts[i]++;
		lockmgr(&pr->lk, LK_RELEASE);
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

	lockmgr(&pr->lk, LK_EXCLUSIVE);
	if (!pr->pages) {
		lockmgr(&pr->lk, LK_RELEASE);
		return;
	}
	if (end_page > pr->num_pages)
		end_page = pr->num_pages;
	for (i = start_page; i < end_page; ++i) {
		if (pr->use_counts[i] > 0)
			pr->use_counts[i]--;
	}
	lockmgr(&pr->lk, LK_RELEASE);
}

static int df_page_rw(struct minder_pal_page_range *pr,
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

	if (!pr || !pr->scratch_kva)
		return -EINVAL;

	while (rem > 0) {
		size_t idx = off / PAGE_SIZE;
		size_t pg_off = off % PAGE_SIZE;
		size_t chunk = szmin(rem, PAGE_SIZE - pg_off);
		vm_page_t pg;
		int rc = 0;

		lockmgr(&pr->lk, LK_EXCLUSIVE);
		if (!pr->pages || idx >= pr->num_pages || !pr->pages[idx]) {
			lockmgr(&pr->lk, LK_RELEASE);
			return -EFAULT;
		}
		pg = pr->pages[idx];

		pmap_qenter(pr->scratch_kva, &pg, 1);
		if (zero)
			memset((char *)pr->scratch_kva + pg_off, 0, chunk);
		else if (from_user)
			rc = copyin((const void *)p,
				    (char *)pr->scratch_kva + pg_off, chunk);
		else if (is_write)
			memcpy((char *)pr->scratch_kva + pg_off, p, chunk);
		else
			memcpy(p, (const char *)pr->scratch_kva + pg_off, chunk);
		pmap_qremove(pr->scratch_kva, 1);

		lockmgr(&pr->lk, LK_RELEASE);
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
	return df_page_rw(pr, offset, (void *)(uintptr_t)user_addr, len,
			  true, true, false);
}

int minder_pal_page_range_read(minder_pal_page_range_t *pr,
			       size_t offset,
			       void *dst,
			       size_t len)
{
	return df_page_rw(pr, offset, dst, len, false, false, false);
}

int minder_pal_page_range_write(minder_pal_page_range_t *pr,
				size_t offset,
				const void *src,
				size_t len)
{
	return df_page_rw(pr, offset, (void *)(uintptr_t)src, len,
			  true, false, false);
}

int minder_pal_page_range_zero(minder_pal_page_range_t *pr,
			       size_t offset,
			       size_t len)
{
	return df_page_rw(pr, offset, NULL, len, true, false, true);
}
