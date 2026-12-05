// SPDX-License-Identifier: (GPL-2.0-only OR BSD-3-Clause)
/*
 * Minder Binder IPC - Process Implementation (from process.rs)
 */

#include "process.hpp"
#include "thread.hpp"
#include "trace.hpp"

namespace minder {

namespace {

inline Thread *thread_from_ready_link(IntrusiveLink *lnk) noexcept
{
	const uintptr_t off = reinterpret_cast<uintptr_t>(
		&(reinterpret_cast<Thread *>(0)->ready_links));
	return reinterpret_cast<Thread *>(
		reinterpret_cast<uintptr_t>(lnk) - off);
}

inline void ready_list_push_front(IntrusiveLink *head,
				  IntrusiveLink *lnk) noexcept
{
	lnk->next = head->next;
	lnk->prev = head;
	head->next->prev = lnk;
	head->next = lnk;
}

inline void ready_list_unlink(IntrusiveLink *lnk) noexcept
{
	if (!lnk->prev || !lnk->next)
		return;
	lnk->prev->next = lnk->next;
	lnk->next->prev = lnk->prev;
	lnk->prev = nullptr;
	lnk->next = nullptr;
}

} /* namespace */

/* -------------------------------------------------------------------------
 * NodeRefInfo & ProcessNodeRefs
 * ------------------------------------------------------------------------- */
NodeRefInfo::NodeRefInfo(RefPtr<Process> proc) noexcept
	: debug_id(next_debug_id()),
	  handle(0),
	  process(move(proc))
{
}

NodeRefInfo::~NodeRefInfo() noexcept = default;

RefPtr<NodeRefInfo> NodeRefInfo::prealloc(RefPtr<Process> proc) noexcept
{
	return RefPtr<NodeRefInfo>::adopt(knew<NodeRefInfo>(move(proc)));
}

ProcessNodeRefs::~ProcessNodeRefs() noexcept = default;

/* -------------------------------------------------------------------------
 * ProcessInner
 * ------------------------------------------------------------------------- */
ProcessInner::ProcessInner() noexcept
{
	ready_threads_head.prev = &ready_threads_head;
	ready_threads_head.next = &ready_threads_head;
}

ProcessInner::~ProcessInner() noexcept
{
	if (proc_log_handle) {
		minder_pal_proc_log_destroy(proc_log_handle);
		proc_log_handle = nullptr;
	}
	while (ready_threads_head.next != &ready_threads_head) {
		RefPtr<Thread> t = pop_ready_thread_locked();
		t.reset();
	}
	while (!delivered_deaths.empty()) {
		NodeDeath *raw = delivered_deaths.pop_front();
		raw->release_delivered_slot();
		RefPtr<NodeDeath>::adopt(raw).reset();
	}
}

bool ProcessInner::ready_threads_empty() const noexcept
{
	return ready_threads_head.next == &ready_threads_head;
}

void ProcessInner::push_ready_thread_locked(RefPtr<Thread> thread) noexcept
{
	bool expected = false;
	if (!thread->in_ready_list.compare_exchange_strong(
		    expected, true, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
		minder_pal_log(MINDER_LOG_ERR,
			       "Same thread registered with ready_threads twice.\n");
		return;
	}
	Thread *raw = thread.detach();
	ready_list_push_front(&ready_threads_head, &raw->ready_links);
}

RefPtr<Thread> ProcessInner::remove_ready_thread_locked(Thread *thread) noexcept
{
	if (thread && thread->ready_links.is_linked()) {
		ready_list_unlink(&thread->ready_links);
		thread->in_ready_list.store(false, __ATOMIC_RELEASE);
		return RefPtr<Thread>::adopt(thread);
	}
	return RefPtr<Thread>();
}

RefPtr<Thread> ProcessInner::pop_ready_thread_locked() noexcept
{
	if (ready_threads_empty())
		return RefPtr<Thread>();
	IntrusiveLink *lnk = ready_threads_head.next;
	ready_list_unlink(lnk);
	Thread *t = thread_from_ready_link(lnk);
	t->in_ready_list.store(false, __ATOMIC_RELEASE);
	return RefPtr<Thread>::adopt(t);
}

PushWorkResult ProcessInner::push_work(Process &proc, WorkPtr work) noexcept
{
	PushWorkResult res;
	bool sync = work_should_sync_wakeup(*work.get());

	RefPtr<Thread> thread = pop_ready_thread_locked();
	if (thread) {
		res = thread->push_work_inner(move(work), sync);
		if (res.kind == PushWorkResultKind::OkNotifyPoll) {
			proc.notify_poll(sync);
			res.kind = PushWorkResultKind::Ok;
		}
		return res;
	}

	if (is_dead) {
		res.kind = PushWorkResultKind::FailedDead;
		res.rejected.emplace(move(work));
		return res;
	}

	this->work.push_back(move(work));
	proc.notify_poll(sync);
	res.kind = PushWorkResultKind::Ok;
	return res;
}

void ProcessInner::remove_node(uint64_t ptr) noexcept
{
	nodes.remove(ptr);
}

void ProcessInner::update_node_refcount(const RefPtr<Node> &node,
					bool inc, bool strong, size_t count,
					Thread *othread,
					Process &fallback_proc) noexcept
{
	Optional<WorkPtr> push = node->update_refcount_locked(
		inc, strong, count, *this);
	if (push.has_value()) {
		if (othread) {
			othread->push_work_deferred(move(*push));
		} else {
			PushWorkResult res = push_work(fallback_proc, move(*push));
			res.rejected.reset();
		}
	}
}

NodeRef ProcessInner::new_node_ref(RefPtr<Node> node, bool strong,
				   Thread *thread,
				   Process &fallback_proc) noexcept
{
	update_node_refcount(node, true, strong, 1, thread, fallback_proc);
	size_t sc = strong ? 1 : 0;
	return NodeRef(move(node), sc, 1 - sc);
}

int ProcessInner::new_node_ref_with_thread(RefPtr<Node> node, bool strong,
					   Thread &thread,
					   Optional<CritIncrWrapper> &wrapper,
					   Optional<NodeRef> &out) noexcept
{
	Optional<WorkPtr> push;
	if (!wrapper.has_value()) {
		int rc = node->incr_refcount_allow_zero2one(strong, *this, &push);
		if (rc != 0)
			return rc;
	} else {
		push = node->incr_refcount_allow_zero2one_with_wrapper(
			strong, *wrapper, *this);
	}
	if (push.has_value())
		thread.push_work_deferred(move(*push));

	size_t sc = strong ? 1 : 0;
	out.emplace(move(node), sc, 1 - sc);
	return 0;
}

int ProcessInner::get_existing_node(uint64_t ptr, uint64_t cookie,
				    RefPtr<Node> &out) const noexcept
{
	const RefPtr<Node> *found = nodes.find(ptr);
	if (!found) {
		out.reset();
		return 0;
	}
	if ((*found)->cookie != cookie)
		return -MINDER_EINVAL;
	out = *found;
	return 0;
}

bool ProcessInner::register_thread() noexcept
{
	if (requested_thread_count == 0)
		return false;
	requested_thread_count -= 1;
	started_thread_count += 1;
	return true;
}

RefPtr<NodeDeath> ProcessInner::pull_delivered_death(uint64_t cookie) noexcept
{
	for (NodeDeath *d = delivered_deaths.front(); d;
	     d = delivered_deaths.next_of(d)) {
		if (d->cookie == cookie) {
			delivered_deaths.remove(d);
			d->release_delivered_slot();
			return RefPtr<NodeDeath>::adopt(d);
		}
	}
	return RefPtr<NodeDeath>();
}

void ProcessInner::death_delivered(RefPtr<NodeDeath> death) noexcept
{
	if (death->try_acquire_delivered_slot()) {
		delivered_deaths.push_back(death.detach());
	} else {
		minder_pal_log(MINDER_LOG_WARN,
			       "Notification added to delivered_deaths twice.\n");
	}
}

bool ProcessInner::txns_pending_locked() const noexcept
{
	if (outstanding_txns > 0)
		return true;
	for (auto *n = threads.front_node(); n;
	     n = decltype(threads)::next_node(n)) {
		if (n->val()->has_current_transaction())
			return true;
	}
	return false;
}

/* -------------------------------------------------------------------------
 * Process
 * ------------------------------------------------------------------------- */
Process::Process(RefPtr<Context> c, TaskHandle t, CredHandle cr) noexcept
	: ctx(move(c)), task(move(t)), cred(move(cr)) {}

Process::~Process() noexcept
{
	if (defer_work_obj) {
		minder_pal_work_destroy(defer_work_obj);
		defer_work_obj = nullptr;
	}
	if (poll_wait) {
		minder_pal_poll_destroy(poll_wait);
		poll_wait = nullptr;
	}
	if (pages) {
		minder_pal_page_range_destroy(pages);
		pages = nullptr;
	}
	freeze_wait.destroy();
	node_refs_lock.destroy();
	inner_lock.destroy();
}

int Process::init_resources() noexcept
{
	if (!task || !cred)
		return -MINDER_ESRCH;
	if (!inner_lock.init() || !node_refs_lock.init() || !freeze_wait.init())
		return -MINDER_ENOMEM;
	pages = minder_pal_page_range_create();
	poll_wait = minder_pal_poll_create();
	defer_work_obj = minder_pal_work_create(Process::deferred_work_cb, this);
	if (!pages || !poll_wait || !defer_work_obj)
		return -MINDER_ENOMEM;
	return 0;
}

int Process::open(RefPtr<Context> c, void *os_file, void *os_inode,
		  RefPtr<Process> &out) noexcept
{
	TaskHandle t = TaskHandle::current_group_leader();
	CredHandle cr = CredHandle::from_file(os_file);
	RefPtr<Process> proc = RefPtr<Process>::adopt(
		knew<Process>(c, move(t), move(cr)));
	if (!proc)
		return -MINDER_ENOMEM;

	int rc = proc->init_resources();
	if (rc != 0)
		return rc;

	rc = proc->ctx->register_process(proc);
	if (rc != 0)
		return rc;

	if (os_inode) {
		void *log_h = minder_pal_proc_log_create(
			os_inode, proc->task.pid());
		if (log_h) {
			SpinLockGuard guard(proc->inner_lock);
			proc->inner.proc_log_handle = log_h;
		}
	}

	MINDER_DEBUG(DBG_OPEN_CLOSE, "opened process");
	out = move(proc);
	return 0;
}

int Process::debug_print_stats(void *seq) noexcept
{
	minder_pal_seq_printf(seq, "proc %d\n", pid_in_current_ns());
	minder_pal_seq_printf(seq, "context %s\n", ctx->name());

	{
		SpinLockGuard guard(inner_lock);
		minder_pal_seq_printf(seq, "  threads: %zu\n", inner.threads.size());
		minder_pal_seq_printf(
			seq, "  requested threads: %u+%u/%u\n",
			inner.requested_thread_count,
			inner.started_thread_count,
			inner.max_threads);
		if (inner.mapping.has_value()) {
			minder_pal_seq_printf(
				seq, "  free oneway space: %zu\n",
				inner.mapping->alloc.free_oneway_space());
			minder_pal_seq_printf(
				seq, "  buffers: %zu\n",
				inner.mapping->alloc.count_buffers());
		}
		minder_pal_seq_printf(
			seq, "  outstanding transactions: %u\n",
			inner.outstanding_txns);
		minder_pal_seq_printf(seq, "  nodes: %zu\n", inner.nodes.size());
	}

	{
		SpinLockGuard nr_guard(node_refs_lock);
		size_t count = 0;
		size_t weak = 0;
		size_t strong = 0;
		for (auto *n = node_refs.by_handle.front_node(); n;
		     n = decltype(node_refs.by_handle)::next_node(n)) {
			size_t ns = 0, nw = 0;
			n->val()->node_ref->get_count(&ns, &nw);
			++count;
			strong += ns;
			weak += nw;
		}
		minder_pal_seq_printf(
			seq, "  refs: %zu s %zu w %zu\n", count, strong, weak);
	}

	stats.debug_print("  ", seq);
	return 0;
}

int Process::debug_print(void *seq, bool print_all) noexcept
{
	minder_pal_seq_printf(seq, "proc %d\n", pid_in_current_ns());
	minder_pal_seq_printf(seq, "context %s\n", ctx->name());

	KVec<RefPtr<Thread>> all_threads;
	KVec<RefPtr<Node>> all_nodes;

	{
		SpinLockGuard guard(inner_lock);
		for (;;) {
			size_t nt = inner.threads.size();
			size_t nn = inner.nodes.size();
			if (all_threads.capacity() < nt ||
			    all_nodes.capacity() < nn) {
				guard.unlock();
				if (!all_threads.reserve_exact(nt) ||
				    !all_nodes.reserve_exact(nn))
					return -MINDER_ENOMEM;
				guard.relock();
				continue;
			}
			for (auto *n = inner.threads.front_node(); n;
			     n = decltype(inner.threads)::next_node(n))
				all_threads.push_within_capacity(n->val());
			for (auto *n = inner.nodes.front_node(); n;
			     n = decltype(inner.nodes)::next_node(n))
				all_nodes.push_within_capacity(n->val());
			break;
		}
	}

	for (size_t i = 0; i < all_threads.len(); ++i)
		all_threads[i]->debug_print(seq, print_all);

	{
		SpinLockGuard guard(inner_lock);
		for (size_t i = 0; i < all_nodes.len(); ++i) {
			if (print_all || all_nodes[i]->has_oneway_txn_locked())
				all_nodes[i]->full_debug_print(seq);
		}
	}

	if (print_all) {
		SpinLockGuard nr_guard(node_refs_lock);
		for (auto *n = node_refs.by_handle.front_node(); n;
		     n = decltype(node_refs.by_handle)::next_node(n)) {
			const RefPtr<NodeRefInfo> &r = n->val();
			bool dead = false;
			{
				SpinLockGuard og(r->node_ref->node->owner->inner_lock);
				dead = r->node_ref->node->owner->inner.is_dead;
			}
			size_t strong = 0, weak = 0;
			r->node_ref->get_count(&strong, &weak);
			minder_pal_seq_printf(
				seq,
				"  ref %zu: desc %u %snode %zu s %zu w %zu\n",
				r->debug_id, r->handle,
				dead ? "dead " : "",
				r->node_ref->node->debug_id,
				strong, weak);
		}
	}

	{
		SpinLockGuard guard(inner_lock);
		for (WorkItem *w = inner.work.front(); w;
		     w = inner.work.next_of(w)) {
			work_debug_print(*w, seq, "  ", "  pending transaction ");
		}
		for (NodeDeath *d = inner.delivered_deaths.front(); d;
		     d = inner.delivered_deaths.next_of(d)) {
			(void)d;
			minder_pal_seq_printf(seq, "  has delivered dead binder\n");
		}
		if (inner.mapping.has_value())
			inner.mapping->alloc.debug_print(seq);
	}

	return 0;
}

Optional<WorkPtr> Process::get_work() noexcept
{
	SpinLockGuard guard(inner_lock);
	return inner.work.pop_front();
}

bool Process::get_work_or_register(const RefPtr<Thread> &thread,
				   Optional<WorkPtr> *out_work) noexcept
{
	SpinLockGuard guard(inner_lock);
	Optional<WorkPtr> w = inner.work.pop_front();
	if (w.has_value()) {
		*out_work = move(w);
		return true;
	}
	inner.push_ready_thread_locked(thread);
	return false;
}

void Process::unregister_ready_thread(Thread *thread) noexcept
{
	RefPtr<Thread> dropped;
	{
		SpinLockGuard guard(inner_lock);
		dropped = inner.remove_ready_thread_locked(thread);
	}
	dropped.reset();
}

int Process::get_current_thread(RefPtr<Thread> &out) noexcept
{
	if (!task.is_current_group_leader()) {
		minder_pal_log(MINDER_LOG_ERR,
			       "get_current_thread called from wrong process.\n");
		return -MINDER_EINVAL;
	}
	int32_t id = minder_pal_current_pid();

	{
		SpinLockGuard guard(inner_lock);
		RefPtr<Thread> *found = inner.threads.find(id);
		if (found) {
			out = *found;
			return 0;
		}
	}

	RBNodeReservation<int32_t, RefPtr<Thread>> res;
	if (!decltype(res)::create(res))
		return -MINDER_ENOMEM;
	RefPtr<Thread> ta = Thread::create(id, RefPtr<Process>::retain(this));
	if (!ta)
		return -MINDER_ENOMEM;

	SpinLockGuard guard(inner_lock);
	if (inner.threads.find_node(id)) {
		guard.unlock();
		minder_pal_log(MINDER_LOG_ERR,
			       "Cannot create two threads with same id.\n");
		return -MINDER_EINVAL;
	}
	inner.threads.insert_with(res, id, ta);
	out = move(ta);
	return 0;
}

int Process::push_work(WorkPtr work, BinderError *out_err) noexcept
{
	PushWorkResult res;
	{
		SpinLockGuard guard(inner_lock);
		res = inner.push_work(*this, move(work));
	}
	res.rejected.reset();
	if (res.kind == PushWorkResultKind::FailedDead) {
		*out_err = BinderError::dead();
		return -MINDER_ESRCH;
	}
	return 0;
}

int Process::set_as_manager(const struct minder_flat_binder_object *info,
			    Thread &thread) noexcept
{
	uint64_t ptr = info ? info->binder : 0;
	uint64_t cookie = info ? info->cookie : 0;
	uint32_t flags = info ? info->flags : 0;

	Optional<NodeRef> node_ref;
	int rc = get_node(ptr, cookie, flags, true, thread, node_ref);
	if (rc != 0)
		return rc;

	RefPtr<Node> node = node_ref->node;
	rc = ctx->set_manager_node(node_ref.take());
	if (rc != 0)
		return rc;

	{
		SpinLockGuard guard(inner_lock);
		inner.is_manager = true;
	}
	{
		SpinLockGuard owner_guard(node->owner->inner_lock);
		node->force_has_count();
	}
	return 0;
}

int Process::get_node_inner(uint64_t ptr, uint64_t cookie, uint32_t flags,
			    bool strong, Thread &thread,
			    Optional<CritIncrWrapper> &wrapper,
			    Optional<NodeRef> &out) noexcept
{
	{
		SpinLockGuard guard(inner_lock);
		RefPtr<Node> existing;
		int rc = inner.get_existing_node(ptr, cookie, existing);
		if (rc != 0)
			return rc;
		if (existing) {
			return inner.new_node_ref_with_thread(
				move(existing), strong, thread, wrapper, out);
		}
	}

	RefPtr<Node> new_node = Node::create(
		ptr, cookie, flags, RefPtr<Process>::retain(this));
	if (!new_node)
		return -MINDER_ENOMEM;
	RBNodeReservation<uint64_t, RefPtr<Node>> res;
	if (!decltype(res)::create(res))
		return -MINDER_ENOMEM;

	SpinLockGuard guard(inner_lock);
	RefPtr<Node> existing;
	int rc = inner.get_existing_node(ptr, cookie, existing);
	if (rc != 0) {
		guard.unlock();
		return rc;
	}
	if (existing) {
		return inner.new_node_ref_with_thread(
			move(existing), strong, thread, wrapper, out);
	}

	inner.nodes.insert_with(res, ptr, new_node);
	return inner.new_node_ref_with_thread(
		move(new_node), strong, thread, wrapper, out);
}

int Process::get_node(uint64_t ptr, uint64_t cookie, uint32_t flags,
		      bool strong, Thread &thread,
		      Optional<NodeRef> &out) noexcept
{
	Optional<CritIncrWrapper> wrapper;
	for (int attempt = 0; attempt < 2; ++attempt) {
		int rc = get_node_inner(
			ptr, cookie, flags, strong, thread, wrapper, out);
		if (rc != -MINDER_EAGAIN)
			return rc;
		CritIncrWrapper w;
		if (!CritIncrWrapper::create(w))
			return -MINDER_ENOMEM;
		wrapper.emplace(move(w));
	}
	return -MINDER_EINVAL;
}

int Process::insert_or_update_handle(NodeRef &&node_ref, bool is_manager,
				     uint32_t *out_handle) noexcept
{
	Optional<NodeRef> held(move(node_ref));
	uint64_t node_gid = held->node->global_id();

	{
		SpinLockGuard nr_guard(node_refs_lock);
		uint32_t *found = node_refs.by_node.find(node_gid);
		if (found) {
			uint32_t h = *found;
			auto *ref_ptr = node_refs.by_handle.find(h);
			if (ref_ptr)
				(*ref_ptr)->node_ref->absorb(held.take());
			*out_handle = h;
			return 0;
		}
	}

	RBNodeReservation<uint64_t, uint32_t> res1;
	RBNodeReservation<uint32_t, RefPtr<NodeRefInfo>> res2;
	RefPtr<NodeRefInfo> info = NodeRefInfo::prealloc(
		RefPtr<Process>::retain(this));
	if (!decltype(res1)::create(res1) || !decltype(res2)::create(res2) || !info) {
		held.reset();
		info.reset();
		return -MINDER_ENOMEM;
	}

	IdPool::BitmapAlloc grow_alloc;
	SpinLockGuard nr_guard(node_refs_lock);

	uint32_t handle = 0;
	for (;;) {
		uint32_t start = is_manager ? 0U : 1U;
		if (node_refs.handle_is_present.find_unused_id(start, &handle)) {
			if (node_refs.by_handle.find_node(handle)) {
				minder_pal_log(MINDER_LOG_ERR,
					       "Mismatch between handle_is_present and by_handle\n");
				node_refs.handle_is_present.acquire(handle);
				nr_guard.unlock();
				held.reset();
				info.reset();
				return -MINDER_EINVAL;
			}
			break;
		}
		Optional<size_t> grow_req =
			node_refs.handle_is_present.grow_request();
		if (!grow_req.has_value()) {
			nr_guard.unlock();
			held.reset();
			info.reset();
			return -MINDER_ENOMEM;
		}
		nr_guard.unlock();
		if (!IdPool::BitmapAlloc::create(*grow_req, grow_alloc)) {
			held.reset();
			info.reset();
			return -MINDER_ENOMEM;
		}
		nr_guard.relock();
		node_refs.handle_is_present.grow(move(grow_alloc));
	}

	uint32_t *raced = node_refs.by_node.find(node_gid);
	if (raced) {
		uint32_t h = *raced;
		auto *ref_ptr = node_refs.by_handle.find(h);
		if (ref_ptr)
			(*ref_ptr)->node_ref->absorb(held.take());
		*out_handle = h;
		nr_guard.unlock();
		info.reset();
		return 0;
	}

	bool dead = false;
	{
		SpinLockGuard inner_guard(inner_lock);
		dead = inner.is_dead;
	}
	if (dead) {
		nr_guard.unlock();
		held.reset();
		info.reset();
		return -MINDER_ESRCH;
	}

	RefPtr<Node> node_raw = held->node;
	info->handle = handle;
	info->node_ref.emplace(held.take());
	node_raw->insert_node_info(info.get());
	node_refs.by_node.insert_with(res1, node_gid, handle);
	node_refs.by_handle.insert_with(res2, handle, move(info));
	node_refs.handle_is_present.acquire(handle);
	*out_handle = handle;
	return 0;
}

int Process::get_transaction_node(uint32_t handle, Optional<NodeRef> &out,
				  BinderError *out_err) noexcept
{
	if (handle == 0) {
		int rc = ctx->get_manager_node(true, out, out_err);
		if (rc != 0)
			return rc;
		if (out->node->owner.get() == this) {
			out.reset();
			*out_err = BinderError::from_errno(-MINDER_EINVAL);
			return -MINDER_EINVAL;
		}
		return 0;
	}

	int rc = get_node_from_handle(handle, true, out);
	if (rc != 0) {
		MINDER_DEBUG(DBG_USER_ERROR,
			     "got transaction to invalid handle %u", handle);
		*out_err = BinderError::from_errno(rc);
		return rc;
	}
	return 0;
}

int Process::get_node_from_handle(uint32_t handle, bool strong,
				  Optional<NodeRef> &out) noexcept
{
	SpinLockGuard nr_guard(node_refs_lock);
	auto *ref_ptr = node_refs.by_handle.find(handle);
	if (!ref_ptr)
		return -MINDER_ENOENT;
	return (*ref_ptr)->node_ref->clone(strong, out);
}

void Process::remove_from_delivered_deaths(NodeDeath *death) noexcept
{
	RefPtr<NodeDeath> dropped;
	{
		SpinLockGuard guard(inner_lock);
		if (inner.delivered_deaths.remove(death)) {
			death->release_delivered_slot();
			dropped = RefPtr<NodeDeath>::adopt(death);
		}
	}
	dropped.reset();
}

int Process::update_ref(uint32_t handle, bool inc, bool strong) noexcept
{
	if (inc && handle == 0) {
		Optional<NodeRef> mgr;
		BinderError dummy;
		if (ctx->get_manager_node(strong, mgr, &dummy) == 0) {
			if (mgr->node->owner.get() == this) {
				mgr.reset();
				return -MINDER_EINVAL;
			}
			uint32_t dummy_h = 0;
			(void)insert_or_update_handle(mgr.take(), true, &dummy_h);
			return 0;
		}
	}

	RBNodeHandle<uint32_t, RefPtr<NodeRefInfo>> to_free_by_handle;
	RBNodeHandle<uint64_t, uint32_t> to_free_by_node;
	RBNodeHandle<FreezeCookie, FreezeListener> to_free_freeze;
	KVec<RefPtr<Process>> to_free_freeze_cleanup;

	{
		SpinLockGuard nr_guard(node_refs_lock);
		auto *ref_ptr = node_refs.by_handle.find(handle);
		if (ref_ptr) {
			NodeRefInfo *info = ref_ptr->get();
			if (info->node_ref->update(inc, strong)) {
				if (info->death) {
					info->death->set_cleared(true);
					remove_from_delivered_deaths(info->death.get());
				}

				info->node_ref->node->remove_node_info(info);
				uint64_t id = info->node_ref->node->global_id();

				if (info->freeze.has_value()) {
					to_free_freeze =
						node_refs.freeze_listeners.remove(
							*info->freeze);
					if (to_free_freeze) {
						to_free_freeze_cleanup =
							to_free_freeze.val().on_process_cleanup(this);
					}
				}

				to_free_by_handle = node_refs.by_handle.remove(handle);
				to_free_by_node = node_refs.by_node.remove(id);
				node_refs.handle_is_present.release_id(handle);

				Optional<size_t> shrink =
					node_refs.handle_is_present.shrink_request();
				if (shrink.has_value()) {
					nr_guard.unlock();
					IdPool::BitmapAlloc new_bm;
					if (IdPool::BitmapAlloc::create(*shrink, new_bm)) {
						nr_guard.relock();
						node_refs.handle_is_present.shrink(
							move(new_bm));
					}
				}
			}
		} else {
			nr_guard.unlock();
			bool dead = false;
			{
				SpinLockGuard guard(inner_lock);
				dead = inner.is_dead;
			}
			if (!dead) {
				MINDER_DEBUG(DBG_USER_ERROR,
					     "no such ref %u", handle);
			}
		}
	}

	to_free_freeze_cleanup.reset();
	to_free_freeze.reset();
	to_free_by_node.reset();
	to_free_by_handle.reset();
	return 0;
}

void Process::update_node(uint64_t ptr, uint64_t cookie, bool strong) noexcept
{
	SpinLockGuard guard(inner_lock);
	RefPtr<Node> node;
	if (inner.get_existing_node(ptr, cookie, node) == 0 && node)
		inner.update_node_refcount(node, false, strong, 1, nullptr, *this);
}

int Process::inc_ref_done(UserSliceReader &reader, bool strong) noexcept
{
	uint64_t ptr = 0;
	uint64_t cookie = 0;
	int rc = reader.read(&ptr);
	if (rc != 0)
		return rc;
	rc = reader.read(&cookie);
	if (rc != 0)
		return rc;

	Optional<WorkPtr> rejected;
	{
		SpinLockGuard guard(inner_lock);
		RefPtr<Node> node;
		if (inner.get_existing_node(ptr, cookie, node) == 0 && node) {
			Optional<WorkPtr> work =
				node->inc_ref_done_locked(strong, inner);
			if (work.has_value()) {
				PushWorkResult res =
					inner.push_work(*this, move(*work));
				if (res.rejected.has_value())
					rejected.emplace(res.rejected.take());
			}
		}
	}
	rejected.reset();
	return 0;
}

int Process::buffer_alloc(size_t debug_id, size_t size,
			  TransactionInfo &info,
			  Optional<NewAllocation> &out,
			  BinderError *out_err) noexcept
{
	ReserveNewArgs<AllocationInfo> args;
	args.debug_id = debug_id;
	args.size = size;
	args.is_oneway = info.is_oneway();
	args.pid = info.from_pid;

	ReserveNewOutcome<AllocationInfo> outcome;
	uint64_t addr = 0;
	for (;;) {
		SpinLockGuard guard(inner_lock);
		if (!inner.mapping.has_value()) {
			*out_err = BinderError::dead();
			return -MINDER_ESRCH;
		}
		outcome = inner.mapping->alloc.reserve_new(args);
		if (outcome.kind == decltype(outcome)::Success) {
			addr = inner.mapping->address;
			break;
		}
		if (outcome.kind == decltype(outcome)::Error) {
			*out_err = BinderError::from_errno(outcome.err);
			return outcome.err;
		}
		guard.unlock();
		if (!outcome.make_alloc(args)) {
			*out_err = BinderError::from_errno(-MINDER_ENOMEM);
			return -MINDER_ENOMEM;
		}
	}

	info.oneway_spam_suspect = outcome.oneway_spam_detected;
	Allocation alloc(RefPtr<Process>::retain(this), debug_id,
			 outcome.offset, size,
			 static_cast<size_t>(addr) + outcome.offset);

	size_t page_sz = minder_pal_page_size();
	size_t start_page = outcome.offset / page_sz;
	size_t end_page = div_ceil(outcome.offset + size, page_sz);
	int rc = minder_pal_page_range_use(pages, start_page, end_page);
	if (rc != 0) {
		minder_pal_log(MINDER_LOG_WARN,
			       "page_range_use failure: %d\n", rc);
		*out_err = BinderError::from_errno(rc);
		return rc;
	}

	out.emplace(move(alloc));
	return 0;
}

Optional<Allocation> Process::buffer_get(size_t ptr) noexcept
{
	SpinLockGuard guard(inner_lock);
	if (!inner.mapping.has_value())
		return Optional<Allocation>();
	if (ptr < static_cast<size_t>(inner.mapping->address))
		return Optional<Allocation>();
	size_t offset = ptr - static_cast<size_t>(inner.mapping->address);
	size_t sz = 0;
	size_t dbg_id = 0;
	Optional<AllocationInfo> odata;
	if (inner.mapping->alloc.reserve_existing(offset, &sz, &dbg_id, odata) != 0)
		return Optional<Allocation>();

	Allocation alloc(RefPtr<Process>::retain(this), dbg_id, offset, sz, ptr);
	if (odata.has_value())
		alloc.set_info(odata.take());
	return Optional<Allocation>(move(alloc));
}

void Process::buffer_raw_free(size_t ptr) noexcept
{
	SpinLockGuard guard(inner_lock);
	if (!inner.mapping.has_value())
		return;
	if (ptr < static_cast<size_t>(inner.mapping->address))
		return;
	size_t offset = ptr - static_cast<size_t>(inner.mapping->address);
	FreedRange freed{};
	if (inner.mapping->alloc.reservation_abort(
		    offset, minder_pal_page_size(), &freed) != 0) {
		minder_pal_log(MINDER_LOG_WARN,
			       "Pointer %zx failed to free, base = %llx\n",
			       ptr,
			       static_cast<unsigned long long>(inner.mapping->address));
		return;
	}
	minder_pal_page_range_stop_using(
		pages, freed.start_page_idx, freed.end_page_idx);
}

void Process::buffer_make_freeable(size_t offset,
				    Optional<AllocationInfo> &data) noexcept
{
	SpinLockGuard guard(inner_lock);
	if (!inner.mapping.has_value())
		return;
	if (inner.mapping->alloc.reservation_commit(offset, data) != 0) {
		minder_pal_log(MINDER_LOG_WARN,
			       "Offset %zu failed to be marked freeable\n",
			       offset);
	}
}

int Process::create_mapping(void *os_vma) noexcept
{
	uint64_t addr = 0;
	size_t size = 0;
	int rc = minder_pal_page_range_register_vma(pages, os_vma, &addr, &size);
	if (rc != 0)
		return rc;
	if (addr == 0 || size == 0)
		return -MINDER_EINVAL;

	SpinLockGuard guard(inner_lock);
	inner.mapping.emplace(addr, size);
	return 0;
}

bool Process::register_thread() noexcept
{
	SpinLockGuard guard(inner_lock);
	return inner.register_thread();
}

void Process::remove_thread(const RefPtr<Thread> &thread) noexcept
{
	RBNodeHandle<int32_t, RefPtr<Thread>> removed;
	{
		SpinLockGuard guard(inner_lock);
		removed = inner.threads.remove(thread->id);
	}
	removed.reset();
	thread->release();
}

void Process::set_max_threads(uint32_t max) noexcept
{
	SpinLockGuard guard(inner_lock);
	inner.max_threads = max;
}

void Process::set_oneway_spam_detection_enabled(uint32_t enabled) noexcept
{
	SpinLockGuard guard(inner_lock);
	inner.oneway_spam_detection_enabled = (enabled != 0);
}

bool Process::is_oneway_spam_detection_enabled() noexcept
{
	SpinLockGuard guard(inner_lock);
	return inner.oneway_spam_detection_enabled;
}

bool Process::needs_thread() noexcept
{
	SpinLockGuard guard(inner_lock);
	bool ret = inner.requested_thread_count == 0 &&
		   inner.ready_threads_empty() &&
		   inner.started_thread_count < inner.max_threads;
	if (ret)
		inner.requested_thread_count += 1;
	return ret;
}

int Process::get_node_debug_info(struct minder_node_debug_info *info) noexcept
{
	uint64_t start_ptr = info->ptr;
	*info = {};

	SpinLockGuard guard(inner_lock);
	for (auto *n = inner.nodes.front_node(); n;
	     n = decltype(inner.nodes)::next_node(n)) {
		if (n->key() > start_ptr) {
			n->val()->populate_debug_info(info);
			break;
		}
	}
	return 0;
}

int Process::get_node_info_for_ref(
	struct minder_node_info_for_ref *info) noexcept
{
	if (info->strong_count != 0 || info->weak_count != 0 ||
	    info->reserved1 != 0 || info->reserved2 != 0 ||
	    info->reserved3 != 0)
		return -MINDER_EINVAL;

	{
		SpinLockGuard guard(inner_lock);
		if (!inner.is_manager)
			return -MINDER_EPERM;
	}

	SpinLockGuard nr_guard(node_refs_lock);
	auto *ref_ptr = node_refs.by_handle.find(info->handle);
	if (!ref_ptr)
		return -MINDER_ENOENT;
	const RefPtr<Node> &target = (*ref_ptr)->node_ref->node;
	SpinLockGuard owner_guard(target->owner->inner_lock);
	target->populate_counts(info);
	return 0;
}

int Process::request_death(UserSliceReader &reader, Thread &thread) noexcept
{
	uint32_t handle = 0;
	uint64_t cookie = 0;
	int rc = reader.read(&handle);
	if (rc != 0)
		return rc;
	rc = reader.read(&cookie);
	if (rc != 0)
		return rc;

	SpinLockGuard nr_guard(node_refs_lock);
	auto *ref_ptr = node_refs.by_handle.find(handle);
	if (!ref_ptr) {
		MINDER_DEBUG(DBG_USER_ERROR,
			     "BC_REQUEST_DEATH_NOTIFICATION invalid ref %u",
			     handle);
		return 0;
	}
	NodeRefInfo *info = ref_ptr->get();
	if (info->death) {
		MINDER_DEBUG(DBG_USER_ERROR,
			     "BC_REQUEST_DEATH_NOTIFICATION death notification already set");
		return 0;
	}

	RefPtr<Node> target_node = info->node_ref->node;
	nr_guard.unlock();

	RefPtr<NodeDeath> death = NodeDeath::create(
		target_node, RefPtr<Process>::retain(this), cookie);
	if (!death) {
		thread.push_return_work(MINDER_BR_ERROR);
		MINDER_DEBUG(DBG_DEATH_NOTIFICATION,
			     "BC_REQUEST_DEATH_NOTIFICATION failed due to memory allocation failure");
		return -MINDER_ENOMEM;
	}

	nr_guard.relock();
	ref_ptr = node_refs.by_handle.find(handle);
	if (!ref_ptr) {
		nr_guard.unlock();
		death.reset();
		return 0;
	}
	info = ref_ptr->get();
	if (info->death) {
		nr_guard.unlock();
		death.reset();
		return 0;
	}

	info->death = death;
	bool owner_dead = false;
	{
		SpinLockGuard owner_guard(target_node->owner->inner_lock);
		owner_dead = target_node->owner->inner.is_dead;
		if (!owner_dead)
			target_node->add_death_locked(death);
	}
	nr_guard.unlock();

	if (owner_dead)
		death->set_dead();

	MINDER_DEBUG(DBG_DEATH_NOTIFICATION,
		     "BC_REQUEST_DEATH_NOTIFICATION handle %u cookie %016llx",
		     handle, static_cast<unsigned long long>(cookie));
	return 0;
}

int Process::clear_death(UserSliceReader &reader, Thread &thread) noexcept
{
	uint32_t handle = 0;
	uint64_t cookie = 0;
	int rc = reader.read(&handle);
	if (rc != 0)
		return rc;
	rc = reader.read(&cookie);
	if (rc != 0)
		return rc;

	RefPtr<NodeDeath> death;
	{
		SpinLockGuard nr_guard(node_refs_lock);
		auto *ref_ptr = node_refs.by_handle.find(handle);
		if (!ref_ptr) {
			MINDER_DEBUG(DBG_USER_ERROR,
				     "BC_CLEAR_DEATH_NOTIFICATION invalid ref %u",
				     handle);
			return 0;
		}
		NodeRefInfo *info = ref_ptr->get();
		if (!info->death) {
			MINDER_DEBUG(DBG_USER_ERROR,
				     "BC_CLEAR_DEATH_NOTIFICATION death notification not active");
			return 0;
		}
		if (info->death->cookie != cookie) {
			MINDER_DEBUG(DBG_USER_ERROR,
				     "BC_CLEAR_DEATH_NOTIFICATION death notification cookie mismatch");
			return 0;
		}
		death = move(info->death);
	}

	bool should_schedule = death->set_cleared(false);
	if (should_schedule) {
		Optional<WorkPtr> wp = WorkPtr::try_from_derived(move(death));
		if (wp.has_value()) {
			BinderError dummy;
			(void)thread.push_work_if_looper(move(*wp), &dummy);
		}
	}

	MINDER_DEBUG(DBG_DEATH_NOTIFICATION,
		     "BC_CLEAR_DEATH_NOTIFICATION handle %u cookie %016llx",
		     handle, static_cast<unsigned long long>(cookie));
	return 0;
}

void Process::dead_binder_done(uint64_t cookie, Thread &thread) noexcept
{
	RefPtr<NodeDeath> death;
	{
		SpinLockGuard guard(inner_lock);
		death = inner.pull_delivered_death(cookie);
	}
	if (death)
		death->set_notification_done(thread);
}

void Process::drop_outstanding_txn() noexcept
{
	bool wake = false;
	{
		SpinLockGuard guard(inner_lock);
		if (inner.outstanding_txns == 0) {
			minder_pal_log(MINDER_LOG_ERR,
				       "outstanding_txns underflow\n");
			return;
		}
		inner.outstanding_txns -= 1;
		wake = frozen_rejects_txns(inner.is_frozen) &&
		       inner.outstanding_txns == 0;
	}
	if (wake)
		freeze_wait.notify_all();
}

int Process::ioctl_freeze_self(const struct minder_freeze_info &info) noexcept
{
	if (info.enable == 0) {
		FreezeMessages msgs;
		int rc = prepare_freeze_messages(msgs);
		if (rc != 0)
			return rc;
		{
			SpinLockGuard guard(inner_lock);
			inner.sync_recv = false;
			inner.async_recv = false;
			inner.is_frozen = IsFrozen::No;
		}
		msgs.send_messages();
		return 0;
	}

	SpinLockGuard guard(inner_lock);
	inner.sync_recv = false;
	inner.async_recv = false;
	inner.is_frozen = IsFrozen::InProgress;

	if (info.timeout_ms > 0) {
		uint32_t rem_ms = info.timeout_ms;
		while (rem_ms > 0) {
			if (inner.outstanding_txns == 0)
				break;
			uint32_t next_rem = 0;
			enum minder_wait_result wr =
				freeze_wait.wait_interruptible_timeout(
					guard, rem_ms, &next_rem);
			if (wr == MINDER_WAIT_SIGNAL) {
				inner.is_frozen = IsFrozen::No;
				return -MINDER_ERESTARTSYS;
			} else if (wr == MINDER_WAIT_TIMEOUT) {
				rem_ms = 0;
			} else {
				rem_ms = next_rem;
			}
		}
	}

	if (inner.txns_pending_locked()) {
		inner.is_frozen = IsFrozen::No;
		return -MINDER_EAGAIN;
	}

	guard.unlock();
	FreezeMessages batch;
	int rc = prepare_freeze_messages(batch);
	if (rc != 0) {
		SpinLockGuard re_guard(inner_lock);
		inner.is_frozen = IsFrozen::No;
		return rc;
	}

	{
		SpinLockGuard re_guard(inner_lock);
		inner.is_frozen = IsFrozen::Yes;
	}
	batch.send_messages();
	return 0;
}

void Process::notify_poll(bool sync) noexcept
{
	if (poll_wait)
		minder_pal_poll_notify(poll_wait, sync);
}

void Process::deferred_work_cb(void *ctx_ptr) noexcept
{
	RefPtr<Process> me = RefPtr<Process>::adopt(
		static_cast<Process *>(ctx_ptr));
	uint8_t defer = 0;
	{
		SpinLockGuard guard(me->inner_lock);
		defer = me->inner.defer_work;
		me->inner.defer_work = DEFER_NONE;
	}
	if ((defer & DEFER_FLUSH) != 0)
		me->deferred_flush();
	if ((defer & DEFER_RELEASE) != 0)
		me->deferred_release();
	me.reset();
}

void Process::deferred_flush() noexcept
{
	MINDER_DEBUG_PID(task.pid(), DBG_OPEN_CLOSE, "flushing process");
	SpinLockGuard guard(inner_lock);
	for (auto *n = inner.threads.front_node(); n;
	     n = decltype(inner.threads)::next_node(n)) {
		n->val()->exit_looper();
	}
}

void Process::deferred_release() noexcept
{
	MINDER_DEBUG_PID(task.pid(), DBG_OPEN_CLOSE, "releasing process");

	bool is_mgr = false;
	{
		SpinLockGuard guard(inner_lock);
		inner.is_dead = true;
		inner.is_frozen = IsFrozen::No;
		inner.sync_recv = false;
		inner.async_recv = false;
		is_mgr = inner.is_manager;
	}

	if (is_mgr)
		ctx->unset_manager_node();

	ctx->deregister_process(this);

	void *log_h = nullptr;
	{
		SpinLockGuard guard(inner_lock);
		log_h = inner.proc_log_handle;
		inner.proc_log_handle = nullptr;
	}
	if (log_h)
		minder_pal_proc_log_destroy(log_h);

	RBTree<int32_t, RefPtr<Thread>> threads_map;
	KVec<RefPtr<Thread>> ready_to_drop;
	{
		SpinLockGuard guard(inner_lock);
		threads_map = move(inner.threads);
		while (!inner.ready_threads_empty())
			(void)ready_to_drop.push(inner.pop_ready_thread_locked());
	}
	ready_to_drop.reset();

	for (auto *n = threads_map.front_node(); n;
	     n = decltype(threads_map)::next_node(n)) {
		n->val()->release();
	}

	for (;;) {
		RBNodeHandle<uint64_t, RefPtr<Node>> nh;
		{
			SpinLockGuard guard(inner_lock);
			nh = inner.nodes.pop_front();
		}
		if (!nh)
			break;
		nh.val()->release();
		nh.reset();
	}

	{
		SpinLockGuard nr_guard(node_refs_lock);
		for (auto *n = node_refs.by_handle.front_node(); n;
		     n = decltype(node_refs.by_handle)::next_node(n)) {
			NodeRefInfo *info = n->val().get();
			info->node_ref->node->remove_node_info(info);
			if (info->death)
				info->death->set_cleared(false);
		}
	}

	RBTree<FreezeCookie, FreezeListener> freeze_listeners;
	{
		SpinLockGuard nr_guard(node_refs_lock);
		freeze_listeners = move(node_refs.freeze_listeners);
	}
	for (auto *n = freeze_listeners.front_node(); n;
	     n = decltype(freeze_listeners)::next_node(n)) {
		n->val().on_process_cleanup(this);
	}
	freeze_listeners.clear();

	{
		RBTree<uint32_t, RefPtr<NodeRefInfo>> by_h;
		RBTree<uint64_t, uint32_t> by_n;
		{
			SpinLockGuard nr_guard(node_refs_lock);
			by_h = move(node_refs.by_handle);
			by_n = move(node_refs.by_node);
		}
		by_n.clear();
		by_h.clear();
	}

	while (auto w = get_work()) {
		work_cancel(w->into_ref());
	}

	for (;;) {
		RefPtr<NodeDeath> d;
		{
			SpinLockGuard guard(inner_lock);
			if (inner.delivered_deaths.empty())
				break;
			NodeDeath *raw = inner.delivered_deaths.pop_front();
			raw->release_delivered_slot();
			d = RefPtr<NodeDeath>::adopt(raw);
		}
		d.reset();
	}

	Optional<Mapping> omapping;
	{
		SpinLockGuard guard(inner_lock);
		if (inner.mapping.has_value())
			omapping.emplace(inner.mapping.take());
	}
	if (omapping.has_value()) {
		uint64_t address = omapping->address;
		omapping->alloc.take_for_each(
			[this, address](size_t offset, size_t size,
					size_t dbg_id,
					Optional<AllocationInfo> odata) {
				size_t ptr = offset + static_cast<size_t>(address);
				Allocation alloc(RefPtr<Process>::retain(this),
						 dbg_id, offset, size, ptr);
				if (odata.has_value())
					alloc.set_info(odata.take());
			});
	}

	threads_map.clear();
}

void Process::on_release() noexcept
{
	void *log_h = nullptr;
	bool should_schedule = false;
	{
		SpinLockGuard guard(inner_lock);
		should_schedule = (inner.defer_work == DEFER_NONE);
		inner.defer_work |= DEFER_RELEASE;
		log_h = inner.proc_log_handle;
		inner.proc_log_handle = nullptr;
	}
	if (should_schedule) {
		add_ref();
		if (!minder_pal_work_schedule(defer_work_obj))
			(void)release_ref();
	}
	if (log_h)
		minder_pal_proc_log_destroy(log_h);
}

int Process::on_flush() noexcept
{
	bool should_schedule = false;
	{
		SpinLockGuard guard(inner_lock);
		should_schedule = (inner.defer_work == DEFER_NONE);
		inner.defer_work |= DEFER_FLUSH;
	}
	if (should_schedule) {
		add_ref();
		if (!minder_pal_work_schedule(defer_work_obj))
			(void)release_ref();
	}
	return 0;
}

int Process::on_ioctl(void *os_file, enum minder_ioctl_op op, uint32_t raw_cmd,
		      void *karg, size_t karg_size, uint64_t raw_arg) noexcept
{
	trace_ioctl(raw_cmd, raw_arg);

	int rc = 0;
	bool blocking = !minder_pal_file_is_nonblock(os_file);

	if (op == MINDER_OP_FREEZE) {
		if (!karg || karg_size < sizeof(struct minder_freeze_info)) {
			rc = -MINDER_EINVAL;
		} else {
			rc = ioctl_freeze_all(
				*static_cast<const struct minder_freeze_info *>(karg));
		}
		trace_ioctl_done(rc);
		return rc;
	}

	if (op == MINDER_OP_GET_FROZEN_INFO) {
		if (!karg || karg_size < sizeof(struct minder_frozen_status_info)) {
			rc = -MINDER_EINVAL;
		} else {
			rc = get_frozen_status(
				static_cast<struct minder_frozen_status_info *>(karg));
		}
		trace_ioctl_done(rc);
		return rc;
	}

	if (op == MINDER_OP_VERSION) {
		if (!karg || karg_size < sizeof(struct minder_version)) {
			rc = -MINDER_EINVAL;
		} else {
			static_cast<struct minder_version *>(karg)->protocol_version =
				MINDER_CURRENT_PROTOCOL_VERSION;
			rc = 0;
		}
		trace_ioctl_done(rc);
		return rc;
	}

	if (op == MINDER_OP_GET_NODE_DEBUG_INFO) {
		if (!karg || karg_size < sizeof(struct minder_node_debug_info)) {
			rc = -MINDER_EINVAL;
		} else {
			rc = get_node_debug_info(
				static_cast<struct minder_node_debug_info *>(karg));
		}
		trace_ioctl_done(rc);
		return rc;
	}

	if (op == MINDER_OP_GET_NODE_INFO_FOR_REF) {
		if (!karg || karg_size < sizeof(struct minder_node_info_for_ref)) {
			rc = -MINDER_EINVAL;
		} else {
			rc = get_node_info_for_ref(
				static_cast<struct minder_node_info_for_ref *>(karg));
		}
		trace_ioctl_done(rc);
		return rc;
	}

	RefPtr<Thread> thread;
	rc = get_current_thread(thread);
	if (rc != 0) {
		trace_ioctl_done(rc);
		return rc;
	}

	switch (op) {
	case MINDER_OP_WRITE_READ:
		if (!karg || karg_size < sizeof(struct minder_write_read))
			rc = -MINDER_EINVAL;
		else
			rc = thread->write_read(
				static_cast<struct minder_write_read *>(karg),
				blocking);
		break;
	case MINDER_OP_SET_MAX_THREADS:
		if (!karg || karg_size < sizeof(uint32_t))
			rc = -MINDER_EINVAL;
		else
			set_max_threads(*static_cast<const uint32_t *>(karg));
		break;
	case MINDER_OP_THREAD_EXIT:
		remove_thread(thread);
		break;
	case MINDER_OP_SET_CONTEXT_MGR:
		rc = set_as_manager(nullptr, *thread);
		break;
	case MINDER_OP_SET_CONTEXT_MGR_EXT:
		if (!karg || karg_size < sizeof(struct minder_flat_binder_object))
			rc = -MINDER_EINVAL;
		else
			rc = set_as_manager(
				static_cast<const struct minder_flat_binder_object *>(karg),
				*thread);
		break;
	case MINDER_OP_ENABLE_ONEWAY_SPAM_DETECTION:
		if (!karg || karg_size < sizeof(uint32_t))
			rc = -MINDER_EINVAL;
		else
			set_oneway_spam_detection_enabled(
				*static_cast<const uint32_t *>(karg));
		break;
	case MINDER_OP_GET_EXTENDED_ERROR:
		if (!karg || karg_size < sizeof(struct minder_extended_error))
			rc = -MINDER_EINVAL;
		else
			thread->get_extended_error(
				static_cast<struct minder_extended_error *>(karg));
		break;
	case MINDER_OP_SET_IDLE_TIMEOUT:
	case MINDER_OP_SET_IDLE_PRIORITY:
	default:
		rc = -MINDER_EINVAL;
		break;
	}

	trace_ioctl_done(rc);
	return rc;
}

int Process::on_mmap(void *os_vma) noexcept
{
	if (!task.is_current_group_leader())
		return -MINDER_EINVAL;
	return create_mapping(os_vma);
}

uint32_t Process::on_poll(void *os_file, void *os_poll_table) noexcept
{
	RefPtr<Thread> thread;
	if (get_current_thread(thread) != 0)
		return MINDER_POLLERR;

	if (poll_wait)
		minder_pal_poll_register(poll_wait, os_file, os_poll_table);

	bool from_proc = false;
	uint32_t mask = 0;
	thread->poll_state(&from_proc, &mask);
	if (mask == 0 && from_proc) {
		SpinLockGuard guard(inner_lock);
		if (!inner.work.empty())
			mask |= MINDER_POLLIN;
	}
	return mask;
}

int get_frozen_status(struct minder_frozen_status_info *info) noexcept
{
	info->sync_recv = 0;
	info->async_recv = 0;
	bool found = false;

	KVec<RefPtr<Context>> ctxs;
	int rc = get_all_contexts(ctxs);
	if (rc != 0)
		return rc;

	for (size_t i = 0; i < ctxs.len(); ++i) {
		KVec<RefPtr<Process>> procs;
		rc = ctxs[i]->get_procs_with_pid(static_cast<int32_t>(info->pid), procs);
		if (rc != 0)
			return rc;
		for (size_t j = 0; j < procs.len(); ++j) {
			found = true;
			SpinLockGuard guard(procs[j]->inner_lock);
			bool pending = procs[j]->inner.txns_pending_locked();
			if (procs[j]->inner.async_recv)
				info->async_recv |= 1U;
			if (procs[j]->inner.sync_recv)
				info->sync_recv |= 1U;
			if (pending)
				info->sync_recv |= (1U << 1);
		}
	}

	return found ? 0 : -MINDER_EINVAL;
}

int ioctl_freeze_all(const struct minder_freeze_info &info) noexcept
{
	KVec<RefPtr<Process>> procs;
	(void)procs.reserve_exact(3);

	KVec<RefPtr<Context>> ctxs;
	int rc = get_all_contexts(ctxs);
	if (rc != 0)
		return rc;

	for (size_t i = 0; i < ctxs.len(); ++i) {
		rc = ctxs[i]->get_procs_with_pid(
			static_cast<int32_t>(info.pid), procs);
		if (rc != 0)
			return rc;
	}

	for (size_t i = 0; i < procs.len(); ++i) {
		rc = procs[i]->ioctl_freeze_self(info);
		if (rc != 0)
			return rc;
	}
	return 0;
}

} /* namespace minder */
