/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Minder Binder IPC - NetBSD UVM Anonymous Object (uao) Page Range Backing
 */

#include "minder_pal.h"
#include "bsd_priv.h"

#include <sys/types.h>
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/kmem.h>
#include <sys/mutex.h>
#include <sys/rwlock.h>

#include <uvm/uvm_extern.h>
#include <uvm/uvm_object.h>
#include <uvm/uvm_page.h>
#include <uvm/uvm_aobj.h>

struct minder_pal_page_range {
	kmutex_t lock;
	struct uvm_object *uobj;
	vaddr_t scratch_kva;
	size_t size;
	size_t num_pages;
	struct vm_page **pages;
	uint32_t *use_counts;
};

size_t minder_pal_page_size(void)
{
	return PAGE_SIZE;
}

minder_pal_page_range_t *minder_pal_page_range_create(void)
{
	struct minder_pal_page_range *pr = kmem_zalloc(sizeof(*pr), KM_SLEEP);
	if (pr) {
		mutex_init(&pr->lock, MUTEX_DEFAULT, IPL_NONE);
		pr->scratch_kva = uvm_km_alloc(kernel_map, PAGE_SIZE, 0,
					       UVM_KMF_VAONLY);
	}
	return pr;
}

void minder_pal_page_range_destroy(minder_pal_page_range_t *pr)
{
	if (!pr)
		return;

	if (pr->pages && pr->uobj) {
		size_t i;
		rw_enter(pr->uobj->vmobjlock, RW_WRITER);
		for (i = 0; i < pr->num_pages; ++i) {
			if (pr->pages[i]) {
				uvm_pageunwire(pr->pages[i]);
				pr->pages[i] = NULL;
			}
		}
		rw_exit(pr->uobj->vmobjlock);
	}

	if (pr->uobj) {
		uao_detach(pr->uobj);
		pr->uobj = NULL;
	}
	if (pr->pages)
		kmem_free(pr->pages, sizeof(struct vm_page *) * pr->num_pages);
	if (pr->use_counts)
		kmem_free(pr->use_counts, sizeof(uint32_t) * pr->num_pages);
	if (pr->scratch_kva)
		uvm_km_free(kernel_map, pr->scratch_kva, PAGE_SIZE,
			    UVM_KMF_VAONLY);
	mutex_destroy(&pr->lock);
	kmem_free(pr, sizeof(*pr));
}

int minder_pal_page_range_register_vma(minder_pal_page_range_t *pr,
				       void *os_vma,
				       uint64_t *out_addr,
				       size_t *out_size)
{
	struct minder_nb_vm_ctx *vctx = (struct minder_nb_vm_ctx *)os_vma;
	size_t len, npages;
	struct uvm_object *uobj;

	if (!pr || !vctx || !pr->scratch_kva)
		return -EINVAL;

	len = vctx->req_size ? vctx->req_size : MINDER_SZ_4M;
	if (len > MINDER_SZ_4M)
		len = MINDER_SZ_4M;
	npages = len / PAGE_SIZE;
	if (npages == 0)
		return -EINVAL;

	mutex_enter(&pr->lock);
	if (pr->pages) {
		mutex_exit(&pr->lock);
		return -EBUSY;
	}

	uobj = uao_create((vsize_t)(npages * PAGE_SIZE), 0);
	if (!uobj) {
		mutex_exit(&pr->lock);
		return -ENOMEM;
	}

	pr->pages = kmem_zalloc(sizeof(struct vm_page *) * npages, KM_SLEEP);
	pr->use_counts = kmem_zalloc(sizeof(uint32_t) * npages, KM_SLEEP);
	if (!pr->pages || !pr->use_counts) {
		if (pr->pages)
			kmem_free(pr->pages, sizeof(struct vm_page *) * npages);
		if (pr->use_counts)
			kmem_free(pr->use_counts, sizeof(uint32_t) * npages);
		pr->pages = NULL;
		pr->use_counts = NULL;
		mutex_exit(&pr->lock);
		uao_detach(uobj);
		return -ENOMEM;
	}

	pr->uobj = uobj;
	pr->num_pages = npages;
	pr->size = npages * PAGE_SIZE;
	mutex_exit(&pr->lock);

	uao_reference(uobj);
	vctx->uobj = uobj;
	vctx->pr = pr;

	/* Actual userspace VA is assigned by uvm_mmap() after fo_mmap returns. */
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
		struct vm_page *pg;

		mutex_enter(&pr->lock);
		if (!pr->pages || !pr->uobj || i >= pr->num_pages) {
			mutex_exit(&pr->lock);
			return -EINVAL;
		}
		pg = pr->pages[i];
		if (!pg) {
			rw_enter(pr->uobj->vmobjlock, RW_WRITER);
			pg = uvm_pagelookup(pr->uobj, (voff_t)i * PAGE_SIZE);
			if (!pg)
				pg = uvm_pagealloc(pr->uobj,
						   (voff_t)i * PAGE_SIZE,
						   NULL, UVM_PGA_ZERO);
			if (pg) {
				uvm_pagewire(pg);
				pg->flags &= ~PG_FAKE;
				uvm_page_unbusy(&pg, 1);
			}
			rw_exit(pr->uobj->vmobjlock);
			if (!pg) {
				mutex_exit(&pr->lock);
				return -ENOMEM;
			}
			pr->pages[i] = pg;
		}
		pr->use_counts[i]++;
		mutex_exit(&pr->lock);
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

	mutex_enter(&pr->lock);
	if (!pr->pages) {
		mutex_exit(&pr->lock);
		return;
	}
	if (end_page > pr->num_pages)
		end_page = pr->num_pages;
	for (i = start_page; i < end_page; ++i) {
		if (pr->use_counts[i] > 0)
			pr->use_counts[i]--;
	}
	mutex_exit(&pr->lock);
}

static int nb_page_rw(struct minder_pal_page_range *pr,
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
		size_t chunk = uimin(rem, PAGE_SIZE - pg_off);
		struct vm_page *pg;
		int rc = 0;

		mutex_enter(&pr->lock);
		if (!pr->pages || idx >= pr->num_pages || !pr->pages[idx]) {
			mutex_exit(&pr->lock);
			return -EFAULT;
		}
		pg = pr->pages[idx];

		pmap_kenter_pa(pr->scratch_kva, VM_PAGE_TO_PHYS(pg),
			       VM_PROT_READ | VM_PROT_WRITE, 0);
		pmap_update(pmap_kernel());

		if (zero)
			memset((char *)pr->scratch_kva + pg_off, 0, chunk);
		else if (from_user)
			rc = copyin((const void *)p,
				    (char *)pr->scratch_kva + pg_off, chunk);
		else if (is_write)
			memcpy((char *)pr->scratch_kva + pg_off, p, chunk);
		else
			memcpy(p, (const char *)pr->scratch_kva + pg_off, chunk);

		pmap_kremove(pr->scratch_kva, PAGE_SIZE);
		pmap_update(pmap_kernel());
		mutex_exit(&pr->lock);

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
	return nb_page_rw(pr, offset, (void *)(uintptr_t)user_addr, len,
			  true, true, false);
}

int minder_pal_page_range_read(minder_pal_page_range_t *pr,
			       size_t offset,
			       void *dst,
			       size_t len)
{
	return nb_page_rw(pr, offset, dst, len, false, false, false);
}

int minder_pal_page_range_write(minder_pal_page_range_t *pr,
				size_t offset,
				const void *src,
				size_t len)
{
	return nb_page_rw(pr, offset, (void *)(uintptr_t)src, len,
			  true, false, false);
}

int minder_pal_page_range_zero(minder_pal_page_range_t *pr,
			       size_t offset,
			       size_t len)
{
	return nb_page_rw(pr, offset, NULL, len, true, false, true);
}
