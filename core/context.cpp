// SPDX-License-Identifier: (GPL-2.0-only OR BSD-3-Clause)
/*
 * Minder Binder IPC - Binder Context Implementation
 */

#include "context.hpp"
#include "process.hpp"

namespace minder {

namespace {

alignas(Mutex) uint8_t g_contexts_lock_buf[sizeof(Mutex)];
alignas(KVec<RefPtr<Context>>) uint8_t g_contexts_buf[sizeof(KVec<RefPtr<Context>>)];
bool g_contexts_initialized = false;

inline Mutex &contexts_lock() noexcept
{
	return *reinterpret_cast<Mutex *>(g_contexts_lock_buf);
}

inline KVec<RefPtr<Context>> &contexts_list() noexcept
{
	return *reinterpret_cast<KVec<RefPtr<Context>> *>(g_contexts_buf);
}

} /* namespace */

int contexts_init() noexcept
{
	if (g_contexts_initialized)
		return 0;
	Mutex *lk = new (g_contexts_lock_buf, PlacementTag{}) Mutex();
	new (g_contexts_buf, PlacementTag{}) KVec<RefPtr<Context>>();
	if (!lk->init()) {
		contexts_list().~KVec<RefPtr<Context>>();
		lk->~Mutex();
		return -MINDER_ENOMEM;
	}
	g_contexts_initialized = true;
	return 0;
}

void contexts_exit() noexcept
{
	if (!g_contexts_initialized)
		return;
	KVec<RefPtr<Context>> to_drop;
	{
		MutexGuard guard(contexts_lock());
		to_drop = move(contexts_list());
	}
	to_drop.reset();
	contexts_list().~KVec<RefPtr<Context>>();
	contexts_lock().~Mutex();
	g_contexts_initialized = false;
}

int get_all_contexts(KVec<RefPtr<Context>> &out) noexcept
{
	if (!g_contexts_initialized)
		return 0;
	MutexGuard guard(contexts_lock());
	const auto &list = contexts_list();
	if (!out.reserve_exact(out.len() + list.len()))
		return -MINDER_ENOMEM;
	for (size_t i = 0; i < list.len(); ++i) {
		if (!out.push_within_capacity(list[i]))
			return -MINDER_ENOMEM;
	}
	return 0;
}

RefPtr<Context> Context::create(const char *name) noexcept
{
	if (!g_contexts_initialized)
		return RefPtr<Context>();

	RefPtr<Context> ctx = RefPtr<Context>::adopt(knew<Context>());
	if (!ctx)
		return RefPtr<Context>();

	if (!ctx->manager_lock_.init())
		return RefPtr<Context>();

	size_t nlen = kstrlen(name);
	ctx->name_ = static_cast<char *>(
		minder_pal_alloc(nlen + 1, MINDER_ALLOC_SLEEP));
	if (!ctx->name_)
		return RefPtr<Context>();
	kmemcpy(ctx->name_, name, nlen + 1);

	{
		MutexGuard guard(contexts_lock());
		if (!contexts_list().push(ctx))
			return RefPtr<Context>();
	}

	return ctx;
}

Context::~Context() noexcept
{
	unset_manager_node();
	all_procs_.reset();
	manager_lock_.destroy();
	if (name_) {
		minder_pal_free(name_);
		name_ = nullptr;
	}
}

void Context::deregister() noexcept
{
	if (!g_contexts_initialized)
		return;
	KVec<RefPtr<Context>> removed;
	{
		MutexGuard guard(contexts_lock());
		auto &list = contexts_list();
		for (size_t i = 0; i < list.len();) {
			if (list[i].get() == this)
				(void)removed.push(list.remove(i));
			else
				++i;
		}
	}
	removed.reset();
}

int Context::register_process(RefPtr<Process> proc) noexcept
{
	if (proc->ctx.get() != this) {
		minder_pal_log(MINDER_LOG_ERR,
			       "Context::register_process called on wrong context\n");
		return -MINDER_EINVAL;
	}
	MutexGuard guard(manager_lock_);
	if (!all_procs_.push(move(proc)))
		return -MINDER_ENOMEM;
	return 0;
}

void Context::deregister_process(const Process *proc) noexcept
{
	if (proc->ctx.get() != this) {
		minder_pal_log(MINDER_LOG_ERR,
			       "Context::deregister_process called on wrong context\n");
		return;
	}

	KVec<RefPtr<Process>> to_drop;
	{
		MutexGuard guard(manager_lock_);
		for (size_t i = 0; i < all_procs_.len();) {
			if (all_procs_[i].get() == proc) {
				to_drop.push(all_procs_.remove(i));
			} else {
				++i;
			}
		}
		size_t len = all_procs_.len();
		size_t cap = all_procs_.capacity();
		if (len < cap / 4)
			(void)all_procs_.shrink_to(len * 2);
	}
	/* Drop removed RefPtr<Process> outside manager_lock_ */
	to_drop.reset();
}

int Context::set_manager_node(NodeRef &&node_ref) noexcept
{
	/* Ensure node_ref is dropped outside manager_lock_ if we return an error. */
	Optional<NodeRef> held(move(node_ref));
	MutexGuard guard(manager_lock_);
	if (manager_node_.has_value()) {
		minder_pal_log(MINDER_LOG_WARN,
			       "BINDER_SET_CONTEXT_MGR already set\n");
		guard.unlock();
		held.reset();
		return -MINDER_EBUSY;
	}

	int sec_rc = minder_pal_sec_set_context_mgr(
		held->node->owner->cred.raw());
	if (sec_rc != 0) {
		guard.unlock();
		held.reset();
		return sec_rc;
	}

	uint32_t caller_uid = minder_pal_current_euid();
	if (manager_uid_.has_value() && *manager_uid_ != caller_uid) {
		guard.unlock();
		held.reset();
		return -MINDER_EPERM;
	}

	manager_node_.emplace(held.take());
	manager_uid_.emplace(caller_uid);
	return 0;
}

void Context::unset_manager_node() noexcept
{
	Optional<NodeRef> old_node;
	{
		MutexGuard guard(manager_lock_);
		if (manager_node_.has_value())
			old_node.emplace(manager_node_.take());
	}
	old_node.reset();
}

int Context::get_manager_node(bool strong, Optional<NodeRef> &out,
			      BinderError *out_err) noexcept
{
	MutexGuard guard(manager_lock_);
	if (!manager_node_.has_value()) {
		*out_err = BinderError::dead();
		return -MINDER_ESRCH;
	}
	int rc = manager_node_->clone(strong, out);
	if (rc != 0) {
		*out_err = BinderError::from_errno(rc);
		return rc;
	}
	return 0;
}

int Context::get_all_procs(KVec<RefPtr<Process>> &out) noexcept
{
	MutexGuard guard(manager_lock_);
	if (!out.reserve_exact(out.len() + all_procs_.len()))
		return -MINDER_ENOMEM;
	for (size_t i = 0; i < all_procs_.len(); ++i) {
		if (!out.push_within_capacity(all_procs_[i]))
			return -MINDER_ENOMEM;
	}
	return 0;
}

int Context::get_procs_with_pid(int32_t pid, KVec<RefPtr<Process>> &out) noexcept
{
	MutexGuard guard(manager_lock_);
	for (size_t i = 0; i < all_procs_.len(); ++i) {
		if (all_procs_[i]->task.pid() == pid) {
			if (!out.push(all_procs_[i]))
				return -MINDER_ENOMEM;
		}
	}
	return 0;
}

} /* namespace minder */
