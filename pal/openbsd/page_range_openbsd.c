/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Minder Binder IPC - OpenBSD UVM Wired Kernel Page Range Backing
 */

#include "minder_pal.h"
#include "bsd_priv.h"

#include <sys/types.h>
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/malloc.h>
#include <sys/rwlock.h>
#include <sys/proc.h>
#include <uvm/uvm_extern.h>

struct minder_pal_page_range {
	struct rwlock lock;
	vaddr_t *kvas;
	uint32_t *use_counts;
	size_t size;
	size_t num_pages;
};

size_t minder_pal_page_size(void)
{
	return PAGE_SIZE;
}

minder_pal_page_range_t *minder_pal_page_range_create(void)
{
	struct minder_pal_page_range *pr =
		malloc(sizeof(*pr), M_DEVBUF, M_WAITOK | M_ZERO);
	if (pr)
		rw_init(&pr->lock, "minderpr");
	return pr;
}

void minder_pal_page_range_destroy(minder_pal_page_range_t *pr)
{
	size_t i;

	if (!pr)
		return;

	if (pr->kvas) {
		for (i = 0; i < pr->num_pages; ++i) {
			if (pr->kvas[i]) {
				uvm_km_free(kernel_map, pr->kvas[i], PAGE_SIZE);
				pr->kvas[i] = 0;
			}
		}
		free(pr->kvas, M_DEVBUF, sizeof(vaddr_t) * pr->num_pages);
		pr->kvas = NULL;
	}
	if (pr->use_counts) {
		free(pr->use_counts, M_DEVBUF,
		     sizeof(uint32_t) * pr->num_pages);
		pr->use_counts = NULL;
	}
	free(pr, M_DEVBUF, sizeof(*pr));
}

int minder_pal_page_range_register_vma(minder_pal_page_range_t *pr,
				       void *os_vma,
				       uint64_t *out_addr,
				       size_t *out_size)
{
	struct minder_ob_vm_ctx *vctx = (struct minder_ob_vm_ctx *)os_vma;
	size_t len, npages;

	if (!pr || !vctx)
		return -EINVAL;

	len = vctx->req_size ? vctx->req_size : MINDER_SZ_4M;
	if (len > MINDER_SZ_4M)
		len = MINDER_SZ_4M;
	npages = len / PAGE_SIZE;
	if (npages == 0)
		return -EINVAL;

	rw_enter_write(&pr->lock);
	if (pr->kvas) {
		rw_exit_write(&pr->lock);
		return -EBUSY;
	}

	pr->kvas = mallocarray(npages, sizeof(vaddr_t), M_DEVBUF,
			       M_WAITOK | M_ZERO);
	pr->use_counts = mallocarray(npages, sizeof(uint32_t), M_DEVBUF,
				     M_WAITOK | M_ZERO);
	pr->num_pages = npages;
	pr->size = npages * PAGE_SIZE;
	rw_exit_write(&pr->lock);

	vctx->pr = pr;
	if (vctx->priv)
		vctx->priv->pr = pr;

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
		vaddr_t va;

		rw_enter_write(&pr->lock);
		if (!pr->kvas || i >= pr->num_pages) {
			rw_exit_write(&pr->lock);
			return -EINVAL;
		}
		if (!pr->kvas[i]) {
			rw_exit_write(&pr->lock);
			va = uvm_km_alloc(kernel_map, PAGE_SIZE, 0,
					  UVM_KMF_WIRED | UVM_KMF_ZERO);
			if (!va)
				return -ENOMEM;
			rw_enter_write(&pr->lock);
			if (!pr->kvas[i])
				pr->kvas[i] = va;
			else
				uvm_km_free(kernel_map, va, PAGE_SIZE);
		}
		pr->use_counts[i]++;
		rw_exit_write(&pr->lock);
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

	rw_enter_write(&pr->lock);
	if (!pr->kvas) {
		rw_exit_write(&pr->lock);
		return;
	}
	if (end_page > pr->num_pages)
		end_page = pr->num_pages;
	for (i = start_page; i < end_page; ++i) {
		if (pr->use_counts[i] > 0)
			pr->use_counts[i]--;
	}
	rw_exit_write(&pr->lock);
}

paddr_t minder_openbsd_page_range_mmap_pa(struct minder_pal_page_range *pr,
					  off_t offset)
{
	size_t idx;
	vaddr_t va;
	paddr_t pa = 0;

	if (!pr || offset < 0)
		return -1;
	idx = (size_t)offset / PAGE_SIZE;

	rw_enter_write(&pr->lock);
	if (!pr->kvas || idx >= pr->num_pages) {
		rw_exit_write(&pr->lock);
		return -1;
	}
	va = pr->kvas[idx];
	rw_exit_write(&pr->lock);

	if (!va) {
		if (minder_pal_page_range_use(pr, idx, idx + 1) != 0)
			return -1;
		rw_enter_write(&pr->lock);
		va = pr->kvas[idx];
		rw_exit_write(&pr->lock);
	}
	if (!va || !pmap_extract(pmap_kernel(), va, &pa))
		return -1;
	return atop(pa);
}

static int ob_page_rw(struct minder_pal_page_range *pr,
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
		size_t chunk = ulmin(rem, PAGE_SIZE - pg_off);
		vaddr_t va;
		int rc = 0;

		rw_enter_write(&pr->lock);
		if (!pr->kvas || idx >= pr->num_pages || !pr->kvas[idx]) {
			rw_exit_write(&pr->lock);
			return -EFAULT;
		}
		va = pr->kvas[idx];
		rw_exit_write(&pr->lock);

		if (zero)
			memset((char *)va + pg_off, 0, chunk);
		else if (from_user)
			rc = copyin((const void *)p, (char *)va + pg_off, chunk);
		else if (is_write)
			memcpy((char *)va + pg_off, p, chunk);
		else
			memcpy(p, (const char *)va + pg_off, chunk);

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
	return ob_page_rw(pr, offset, (void *)(uintptr_t)user_addr, len,
			  true, true, false);
}

int minder_pal_page_range_read(minder_pal_page_range_t *pr,
			       size_t offset,
			       void *dst,
			       size_t len)
{
	return ob_page_rw(pr, offset, dst, len, false, false, false);
}

int minder_pal_page_range_write(minder_pal_page_range_t *pr,
				size_t offset,
				const void *src,
				size_t len)
{
	return ob_page_rw(pr, offset, (void *)(uintptr_t)src, len,
			  true, false, false);
}

int minder_pal_page_range_zero(minder_pal_page_range_t *pr,
			       size_t offset,
			       size_t len)
{
	return ob_page_rw(pr, offset, NULL, len, true, false, true);
}
