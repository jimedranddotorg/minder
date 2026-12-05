// SPDX-License-Identifier: GPL-2.0-only
/*
 * Minder Binder IPC - Shrinkable Page Range & Shrinker (page_range.rs)
 */

#define pr_fmt(fmt) "minder: " fmt

#include "minder_pal.h"
#include "compat.h"
#include "kdeps.h"
#include "linux_priv.h"

#include <linux/highmem.h>
#include <linux/list_lru.h>
#include <linux/mm.h>
#include <linux/sched/mm.h>
#include <linux/shrinker.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/uaccess.h>
#include <linux/vmalloc.h>

struct minder_lru_page {
	struct list_head lru;
	struct page *page;
	struct minder_pal_page_range *range;
	size_t page_index;
	unsigned int use_count;
};

struct minder_pal_page_range {
	spinlock_t lock;
	struct mm_struct *mm;
	struct vm_area_struct *vma;
	unsigned long vma_addr;
	size_t size;
	size_t num_pages;
	struct minder_lru_page *pages;
	struct rcu_head rcu;
};

static struct list_lru g_minder_lru;
static bool g_lru_inited;
#if MINDER_HAS_SHRINKER_ALLOC
static struct shrinker *g_minder_shrinker;
#else
static struct shrinker g_minder_shrinker;
static bool g_shrinker_registered;
#endif

static void minder_vma_open(struct vm_area_struct *vma)
{
	(void)vma;
}

static void minder_vma_close(struct vm_area_struct *vma)
{
	struct minder_pal_page_range *pr = vma->vm_private_data;
	if (!pr)
		return;
	spin_lock(&pr->lock);
	pr->vma = NULL;
	spin_unlock(&pr->lock);
}

static vm_fault_t minder_vma_fault(struct vm_fault *vmf)
{
	(void)vmf;
	return VM_FAULT_SIGBUS;
}

static const struct vm_operations_struct minder_vm_ops = {
	.open = minder_vma_open,
	.close = minder_vma_close,
	.fault = minder_vma_fault,
};

static enum lru_status minder_lru_free_page(struct list_head *item,
					    struct list_lru_one *lru,
#if !MINDER_LRU_ISOLATE_3ARG
					    spinlock_t *lock,
#endif
					    void *cb_arg)
{
	struct minder_lru_page *lp =
		container_of(item, struct minder_lru_page, lru);
	struct minder_pal_page_range *pr = lp->range;
	struct page *page = NULL;
	struct vm_area_struct *vma = NULL;
	struct mm_struct *mm = NULL;
	unsigned long addr = 0;

	(void)cb_arg;

	if (!spin_trylock(&pr->lock))
		return LRU_SKIP;

	if (lp->use_count > 0 || !lp->page) {
		spin_unlock(&pr->lock);
		return LRU_SKIP;
	}

	page = lp->page;
	lp->page = NULL;
	mm = pr->mm;
	if (mm && !mmget_not_zero(mm))
		mm = NULL;
	addr = pr->vma_addr + lp->page_index * PAGE_SIZE;

	list_lru_isolate(lru, item);
	spin_unlock(&pr->lock);

	/*
	 * Must drop LRU lock before mmap_read_trylock + zap.
	 * On >= 6.13, caller expects LRU lock unlocked on LRU_REMOVED_RETRY.
	 * On < 6.13, caller expects LRU lock re-locked before returning.
	 */
#if MINDER_LRU_ISOLATE_3ARG
	spin_unlock(&lru->lock);
#else
	spin_unlock(lock);
#endif

	if (mm) {
		if (mmap_read_trylock(mm)) {
			vma = vma_lookup(mm, addr);
			if (vma && vma->vm_ops == &minder_vm_ops) {
				minder_kdep_zap_page_range_single(
					vma, addr, PAGE_SIZE);
			}
			mmap_read_unlock(mm);
		}
		minder_kdep_mmput_async(mm);
	}

	__free_page(page);

#if !MINDER_LRU_ISOLATE_3ARG
	spin_lock(lock);
#endif
	return LRU_REMOVED_RETRY;
}

static unsigned long minder_shrink_count(struct shrinker *shrink,
					 struct shrink_control *sc)
{
	(void)shrink;
	return list_lru_shrink_count(&g_minder_lru, sc);
}

static unsigned long minder_shrink_scan(struct shrinker *shrink,
					struct shrink_control *sc)
{
	(void)shrink;
	return list_lru_shrink_walk(&g_minder_lru, sc,
				    minder_lru_free_page, NULL);
}

int minder_page_range_subsystem_init(void)
{
	int rc = list_lru_init(&g_minder_lru);
	if (rc != 0)
		return rc;
	g_lru_inited = true;

#if MINDER_HAS_SHRINKER_ALLOC
	g_minder_shrinker = shrinker_alloc(0, "minder-binder");
	if (!g_minder_shrinker) {
		list_lru_destroy(&g_minder_lru);
		g_lru_inited = false;
		return -ENOMEM;
	}
	g_minder_shrinker->count_objects = minder_shrink_count;
	g_minder_shrinker->scan_objects = minder_shrink_scan;
	g_minder_shrinker->seeks = DEFAULT_SEEKS;
	shrinker_register(g_minder_shrinker);
#else
	g_minder_shrinker.count_objects = minder_shrink_count;
	g_minder_shrinker.scan_objects = minder_shrink_scan;
	g_minder_shrinker.seeks = DEFAULT_SEEKS;
	rc = register_shrinker(&g_minder_shrinker, "minder-binder");
	if (rc != 0) {
		list_lru_destroy(&g_minder_lru);
		g_lru_inited = false;
		return rc;
	}
	g_shrinker_registered = true;
#endif
	return 0;
}

void minder_page_range_subsystem_exit(void)
{
#if MINDER_HAS_SHRINKER_ALLOC
	if (g_minder_shrinker) {
		shrinker_free(g_minder_shrinker);
		g_minder_shrinker = NULL;
	}
#else
	if (g_shrinker_registered) {
		unregister_shrinker(&g_minder_shrinker);
		g_shrinker_registered = false;
	}
#endif
	if (g_lru_inited) {
		list_lru_destroy(&g_minder_lru);
		g_lru_inited = false;
	}
}

size_t minder_pal_page_size(void)
{
	return PAGE_SIZE;
}

minder_pal_page_range_t *minder_pal_page_range_create(void)
{
	struct minder_pal_page_range *pr = kzalloc(sizeof(*pr), GFP_KERNEL);
	if (pr)
		spin_lock_init(&pr->lock);
	return pr;
}

void minder_pal_page_range_destroy(minder_pal_page_range_t *pr)
{
	size_t i;

	if (!pr)
		return;

	if (pr->pages) {
		for (i = 0; i < pr->num_pages; ++i) {
			if (pr->pages[i].page) {
				if (g_lru_inited)
					minder_list_lru_del(&g_minder_lru,
							    &pr->pages[i].lru);
				__free_page(pr->pages[i].page);
				pr->pages[i].page = NULL;
			}
		}
		kvfree(pr->pages);
		pr->pages = NULL;
	}

	if (pr->mm) {
		mmdrop(pr->mm);
		pr->mm = NULL;
	}

	kfree(pr);
}

int minder_pal_page_range_register_vma(minder_pal_page_range_t *pr,
				       void *os_vma,
				       uint64_t *out_addr,
				       size_t *out_size)
{
	struct vm_area_struct *vma = (struct vm_area_struct *)os_vma;
	unsigned long len;
	size_t npages, i;
	struct minder_lru_page *pages;

	if (!pr || !vma)
		return -EINVAL;
	if (vma->vm_flags & VM_WRITE)
		return -EPERM;
	if (vma->vm_pgoff != 0)
		return -EINVAL;

	len = vma->vm_end - vma->vm_start;
	if (len == 0)
		return -EINVAL;
	if (len > MINDER_SZ_4M)
		len = MINDER_SZ_4M;

	npages = len / PAGE_SIZE;
	if (npages == 0)
		return -EINVAL;

	pages = kvcalloc(npages, sizeof(*pages), GFP_KERNEL);
	if (!pages)
		return -ENOMEM;

	for (i = 0; i < npages; ++i) {
		INIT_LIST_HEAD(&pages[i].lru);
		pages[i].range = pr;
		pages[i].page_index = i;
	}

	spin_lock(&pr->lock);
	if (pr->pages) {
		spin_unlock(&pr->lock);
		kvfree(pages);
		return -EBUSY;
	}

	minder_vm_flags_set(vma, VM_DONTCOPY | VM_MIXEDMAP);
	minder_vm_flags_clear(vma, VM_MAYWRITE);
	vma->vm_ops = &minder_vm_ops;
	vma->vm_private_data = pr;

	mmgrab(vma->vm_mm);
	pr->mm = vma->vm_mm;
	pr->vma = vma;
	pr->vma_addr = vma->vm_start;
	pr->size = npages * PAGE_SIZE;
	pr->num_pages = npages;
	pr->pages = pages;
	spin_unlock(&pr->lock);

	*out_addr = (uint64_t)pr->vma_addr;
	*out_size = pr->size;
	return 0;
}

static int ensure_page_mapped(struct minder_pal_page_range *pr,
			      size_t page_idx,
			      struct page **out_page)
{
	struct page *pg;
	struct mm_struct *mm = NULL;
	unsigned long addr;
	int rc;

	spin_lock(&pr->lock);
	if (!pr->pages || page_idx >= pr->num_pages) {
		spin_unlock(&pr->lock);
		return -EINVAL;
	}
	if (pr->pages[page_idx].page) {
		*out_page = pr->pages[page_idx].page;
		if (pr->pages[page_idx].use_count == 0 && g_lru_inited)
			minder_list_lru_del(&g_minder_lru,
					    &pr->pages[page_idx].lru);
		pr->pages[page_idx].use_count++;
		spin_unlock(&pr->lock);
		return 0;
	}
	mm = pr->mm;
	if (mm && !mmget_not_zero(mm))
		mm = NULL;
	addr = pr->vma_addr + page_idx * PAGE_SIZE;
	spin_unlock(&pr->lock);

	if (!mm)
		return -ESRCH;

	pg = alloc_page(GFP_KERNEL | __GFP_HIGHMEM | __GFP_ZERO);
	if (!pg) {
		mmput(mm);
		return -ENOMEM;
	}

	mmap_read_lock(mm);
	{
		struct vm_area_struct *vma = vma_lookup(mm, addr);
		if (!vma || vma->vm_ops != &minder_vm_ops) {
			mmap_read_unlock(mm);
			mmput(mm);
			__free_page(pg);
			return -EFAULT;
		}

		spin_lock(&pr->lock);
		if (pr->pages[page_idx].page) {
			/* Lost race to another thread; discard our page and reuse. */
			*out_page = pr->pages[page_idx].page;
			if (pr->pages[page_idx].use_count == 0 && g_lru_inited)
				minder_list_lru_del(&g_minder_lru,
						    &pr->pages[page_idx].lru);
			pr->pages[page_idx].use_count++;
			spin_unlock(&pr->lock);
			mmap_read_unlock(mm);
			mmput(mm);
			__free_page(pg);
			return 0;
		}

		rc = vm_insert_page(vma, addr, pg);
		if (rc != 0) {
			spin_unlock(&pr->lock);
			mmap_read_unlock(mm);
			mmput(mm);
			__free_page(pg);
			return rc;
		}

		pr->pages[page_idx].page = pg;
		pr->pages[page_idx].use_count++;
		*out_page = pg;
		spin_unlock(&pr->lock);
	}
	mmap_read_unlock(mm);
	mmput(mm);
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
		struct page *pg = NULL;
		int rc = ensure_page_mapped(pr, i, &pg);
		if (rc != 0) {
			minder_pal_page_range_stop_using(pr, start_page, i);
			return rc;
		}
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

	spin_lock(&pr->lock);
	if (!pr->pages) {
		spin_unlock(&pr->lock);
		return;
	}
	if (end_page > pr->num_pages)
		end_page = pr->num_pages;

	for (i = start_page; i < end_page; ++i) {
		if (pr->pages[i].use_count > 0) {
			pr->pages[i].use_count--;
			if (pr->pages[i].use_count == 0 &&
			    pr->pages[i].page && g_lru_inited) {
				minder_list_lru_add(&g_minder_lru,
						    &pr->pages[i].lru);
			}
		}
	}
	spin_unlock(&pr->lock);
}

static struct page *get_page_ref(struct minder_pal_page_range *pr,
				 size_t page_idx)
{
	struct page *pg = NULL;
	spin_lock(&pr->lock);
	if (pr->pages && page_idx < pr->num_pages) {
		pg = pr->pages[page_idx].page;
		if (pg)
			get_page(pg);
	}
	spin_unlock(&pr->lock);
	return pg;
}

int minder_pal_page_range_copy_from_user(minder_pal_page_range_t *pr,
					 size_t offset,
					 uint64_t user_addr,
					 size_t len)
{
	size_t rem = len;
	size_t cur_off = offset;
	const char __user *uptr = (const char __user *)(uintptr_t)user_addr;

	if (!pr)
		return -EINVAL;

	while (rem > 0) {
		size_t pg_idx = cur_off / PAGE_SIZE;
		size_t pg_off = cur_off % PAGE_SIZE;
		size_t chunk = min_t(size_t, rem, PAGE_SIZE - pg_off);
		struct page *pg = get_page_ref(pr, pg_idx);
		void *kaddr;
		unsigned long not_copied;

		if (!pg)
			return -EFAULT;
		kaddr = kmap_local_page(pg);
		not_copied = copy_from_user((char *)kaddr + pg_off, uptr, chunk);
		kunmap_local(kaddr);
		put_page(pg);
		if (not_copied != 0)
			return -EFAULT;

		rem -= chunk;
		cur_off += chunk;
		uptr += chunk;
	}
	return 0;
}

int minder_pal_page_range_read(minder_pal_page_range_t *pr,
			       size_t offset,
			       void *dst,
			       size_t len)
{
	size_t rem = len;
	size_t cur_off = offset;
	char *d = (char *)dst;

	if (!pr)
		return -EINVAL;

	while (rem > 0) {
		size_t pg_idx = cur_off / PAGE_SIZE;
		size_t pg_off = cur_off % PAGE_SIZE;
		size_t chunk = min_t(size_t, rem, PAGE_SIZE - pg_off);
		struct page *pg = get_page_ref(pr, pg_idx);
		void *kaddr;

		if (!pg)
			return -EFAULT;
		kaddr = kmap_local_page(pg);
		memcpy(d, (const char *)kaddr + pg_off, chunk);
		kunmap_local(kaddr);
		put_page(pg);

		rem -= chunk;
		cur_off += chunk;
		d += chunk;
	}
	return 0;
}

int minder_pal_page_range_write(minder_pal_page_range_t *pr,
				size_t offset,
				const void *src,
				size_t len)
{
	size_t rem = len;
	size_t cur_off = offset;
	const char *s = (const char *)src;

	if (!pr)
		return -EINVAL;

	while (rem > 0) {
		size_t pg_idx = cur_off / PAGE_SIZE;
		size_t pg_off = cur_off % PAGE_SIZE;
		size_t chunk = min_t(size_t, rem, PAGE_SIZE - pg_off);
		struct page *pg = get_page_ref(pr, pg_idx);
		void *kaddr;

		if (!pg)
			return -EFAULT;
		kaddr = kmap_local_page(pg);
		memcpy((char *)kaddr + pg_off, s, chunk);
		kunmap_local(kaddr);
		put_page(pg);

		rem -= chunk;
		cur_off += chunk;
		s += chunk;
	}
	return 0;
}

int minder_pal_page_range_zero(minder_pal_page_range_t *pr,
			       size_t offset,
			       size_t len)
{
	size_t rem = len;
	size_t cur_off = offset;

	if (!pr)
		return -EINVAL;

	while (rem > 0) {
		size_t pg_idx = cur_off / PAGE_SIZE;
		size_t pg_off = cur_off % PAGE_SIZE;
		size_t chunk = min_t(size_t, rem, PAGE_SIZE - pg_off);
		struct page *pg = get_page_ref(pr, pg_idx);
		void *kaddr;

		if (!pg)
			return -EFAULT;
		kaddr = kmap_local_page(pg);
		memset((char *)kaddr + pg_off, 0, chunk);
		kunmap_local(kaddr);
		put_page(pg);

		rem -= chunk;
		cur_off += chunk;
	}
	return 0;
}
