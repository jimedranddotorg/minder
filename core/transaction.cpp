// SPDX-License-Identifier: (GPL-2.0-only OR BSD-3-Clause)
/*
 * Minder Binder IPC - Transaction Implementation (from transaction.rs)
 */

#include "transaction.hpp"
#include "context.hpp"
#include "netlink.hpp"
#include "process.hpp"
#include "thread.hpp"
#include "trace.hpp"

namespace minder {

void TransactionInfo::report_netlink(uint32_t reply_code,
				     const Context &ctx) const noexcept
{
	if (!netlink_has_listeners())
		return;

	struct minder_nl_report rep{};
	rep.error = reply_code;
	rep.context = ctx.name();
	rep.from_pid = static_cast<uint32_t>(from_pid);
	rep.from_tid = static_cast<uint32_t>(from_tid);
	if (to_pid != 0) {
		rep.has_to_pid = true;
		rep.to_pid = static_cast<uint32_t>(to_pid);
	}
	if (to_tid != 0) {
		rep.has_to_tid = true;
		rep.to_tid = static_cast<uint32_t>(to_tid);
	}
	rep.is_reply = is_reply;
	rep.flags = flags;
	rep.code = code;
	rep.data_size = static_cast<uint32_t>(data_size);

	int rc = netlink_send_report(rep);
	if (rc != 0) {
		minder_pal_log(MINDER_LOG_WARN,
			       "%d:%d netlink report failed: %d\n",
			       from_pid, from_tid, rc);
	}
}

Transaction::~Transaction() noexcept
{
	drop_outstanding_txn();
	allocation_.reset();
	alloc_lock_.destroy();
}

int Transaction::create(NodeRef &&node_ref,
			RefPtr<Transaction> from_parent,
			RefPtr<Thread> from,
			TransactionInfo &info,
			Optional<WorkPtr> *out_work,
			BinderError *out_err) noexcept
{
	bool allow_fds = (node_ref.node->flags & MINDER_FLAT_BINDER_FLAG_ACCEPTS_FDS) != 0;
	bool want_secctx = (node_ref.node->flags & MINDER_FLAT_BINDER_FLAG_TXN_SECURITY_CTX) != 0;
	size_t secctx_off_val = 0;
	size_t *secctx_off_ptr = want_secctx ? &secctx_off_val : nullptr;

	RefPtr<Process> to = node_ref.node->owner;
	Optional<NewAllocation> new_alloc;
	int rc = from->copy_transaction_data(
		to, info, info.debug_id, allow_fds, secctx_off_ptr,
		new_alloc, out_err);
	if (rc != 0) {
		if (!out_err->is_dead()) {
			minder_pal_log(MINDER_LOG_WARN,
				       "Failure in copy_transaction_data: %s (%d)\n",
				       out_err->debug_name(), rc);
		}
		return rc;
	}

	if (info.is_oneway()) {
		if (from_parent) {
			minder_pal_log(MINDER_LOG_WARN,
				       "Oneway transaction should not be in a transaction stack.\n");
			*out_err = BinderError::from_errno(-MINDER_EINVAL);
			return -MINDER_EINVAL;
		}
		new_alloc->inner.set_info_oneway_node(node_ref.node);
	}
	if ((info.flags & MINDER_TF_CLEAR_BUF) != 0)
		new_alloc->inner.set_info_clear_on_drop();

	RefPtr<Node> tnode = node_ref.node;
	new_alloc->inner.set_info_target_node(move(node_ref));
	size_t data_addr = new_alloc->inner.ptr;

	RefPtr<Transaction> txn = RefPtr<Transaction>::adopt(knew<Transaction>());
	if (!txn || !txn->alloc_lock_.init()) {
		*out_err = BinderError::from_errno(-MINDER_ENOMEM);
		return -MINDER_ENOMEM;
	}

	txn->debug_id = info.debug_id;
	txn->target_node = move(tnode);
	txn->from_parent = move(from_parent);
	txn->from = move(from);
	txn->to = move(to);
	txn->code = info.code;
	txn->flags = info.flags;
	txn->data_size = info.data_size;
	txn->offsets_size = info.offsets_size;
	txn->data_address = data_addr;
	txn->sender_euid = minder_pal_current_euid();
	if (want_secctx)
		txn->txn_security_ctx_off.emplace(secctx_off_val);
	txn->start_time_ms = minder_pal_monotonic_ms();
	txn->allocation_.emplace(new_alloc->success());

	Optional<WorkPtr> wp = WorkPtr::try_from_derived(move(txn));
	if (!wp.has_value()) {
		*out_err = BinderError::from_errno(-MINDER_ENOMEM);
		return -MINDER_ENOMEM;
	}
	*out_work = move(wp);
	return 0;
}

int Transaction::create_reply(RefPtr<Thread> from,
			      RefPtr<Process> to,
			      TransactionInfo &info,
			      bool allow_fds,
			      Optional<WorkPtr> *out_work,
			      BinderError *out_err) noexcept
{
	Optional<NewAllocation> new_alloc;
	int rc = from->copy_transaction_data(
		to, info, info.debug_id, allow_fds, nullptr,
		new_alloc, out_err);
	if (rc != 0) {
		minder_pal_log(MINDER_LOG_WARN,
			       "Failure in copy_transaction_data: %s (%d)\n",
			       out_err->debug_name(), rc);
		return rc;
	}

	if ((info.flags & MINDER_TF_CLEAR_BUF) != 0)
		new_alloc->inner.set_info_clear_on_drop();

	RefPtr<Transaction> txn = RefPtr<Transaction>::adopt(knew<Transaction>());
	if (!txn || !txn->alloc_lock_.init()) {
		*out_err = BinderError::from_errno(-MINDER_ENOMEM);
		return -MINDER_ENOMEM;
	}

	txn->debug_id = info.debug_id;
	txn->from = move(from);
	txn->to = move(to);
	txn->code = info.code;
	txn->flags = info.flags;
	txn->data_size = info.data_size;
	txn->offsets_size = info.offsets_size;
	txn->data_address = new_alloc->inner.ptr;
	txn->sender_euid = minder_pal_current_euid();
	txn->start_time_ms = minder_pal_monotonic_ms();
	txn->allocation_.emplace(new_alloc->success());

	Optional<WorkPtr> wp = WorkPtr::try_from_derived(move(txn));
	if (!wp.has_value()) {
		*out_err = BinderError::from_errno(-MINDER_ENOMEM);
		return -MINDER_ENOMEM;
	}
	*out_work = move(wp);
	return 0;
}

void Transaction::debug_print_inner(void *seq, const char *prefix) const noexcept
{
	uint64_t now_ms = minder_pal_monotonic_ms();
	uint64_t elapsed = now_ms >= start_time_ms ? (now_ms - start_time_ms) : 0;
	minder_pal_seq_printf(
		seq,
		"%s%zu: from %d:%d to %d code %x flags %x elapsed %llums",
		prefix, debug_id,
		from->process->task.pid(), from->id,
		to->task.pid(),
		code, flags,
		static_cast<unsigned long long>(elapsed));
	if (target_node)
		minder_pal_seq_printf(seq, " node %zu", target_node->debug_id);
	minder_pal_seq_printf(seq, " size %zu:%zu\n", data_size, offsets_size);
}

bool Transaction::is_stacked_on(const RefPtr<Transaction> &onext) const noexcept
{
	return from_parent.get() == onext.get();
}

RefPtr<Thread> Transaction::find_target_thread() const noexcept
{
	const Transaction *it = from_parent.get();
	while (it) {
		if (it->from->process.ptr_eq(to))
			return it->from;
		it = it->from_parent.get();
	}
	return RefPtr<Thread>();
}

RefPtr<Transaction> Transaction::find_from(const Thread *thread) const noexcept
{
	const Transaction *it = from_parent.get();
	while (it) {
		if (it->from.get() == thread)
			return RefPtr<Transaction>::retain(const_cast<Transaction *>(it));
		it = it->from_parent.get();
	}
	return RefPtr<Transaction>();
}

void Transaction::set_outstanding(ProcessInner &to_process) noexcept
{
	if (!is_outstanding_.load(__ATOMIC_RELAXED)) {
		is_outstanding_.store(true, __ATOMIC_RELAXED);
		to_process.add_outstanding_txn();
	}
}

void Transaction::drop_outstanding_txn() noexcept
{
	if (is_outstanding_.load(__ATOMIC_RELAXED)) {
		is_outstanding_.store(false, __ATOMIC_RELAXED);
		if (to)
			to->drop_outstanding_txn();
	}
}

RefPtr<Node> Transaction::take_allocation_oneway_node() noexcept
{
	SpinLockGuard guard(alloc_lock_);
	if (!allocation_.has_value())
		return RefPtr<Node>();
	return allocation_->take_oneway_node();
}

bool Transaction::can_replace(const Transaction &old) const noexcept
{
	if (from->process->task.pid() != old.from->process->task.pid())
		return false;

	constexpr uint32_t required = MINDER_TF_ONE_WAY | MINDER_TF_UPDATE_TXN;
	if ((flags & required) != required || (old.flags & required) != required)
		return false;

	return code == old.code && flags == old.flags &&
	       target_node.get() == old.target_node.get();
}

int Transaction::submit(WorkPtr self_work, TransactionInfo &info,
			BinderError *out_err) noexcept
{
	/* Defined before proc_guard so drops happen after releasing lock. */
	Optional<WorkPtr> t_outdated;
	RefPtr<Node> oneway_node_to_drop;
	Optional<WorkPtr> rejected_work;

	bool oneway = is_oneway();
	RefPtr<Process> process = to;
	SpinLockGuard proc_guard(process->inner_lock);

	set_outstanding(process->inner);

	if (oneway) {
		if (target_node) {
			RefPtr<Node> tnode = target_node;
			trace_transaction(false, static_cast<int32_t>(debug_id),
					  static_cast<int32_t>(tnode->debug_id),
					  process->task.pid(), 0, code, flags);

			if (frozen_rejects_txns(process->inner.is_frozen)) {
				process->inner.async_recv = true;
				if ((flags & MINDER_TF_UPDATE_TXN) != 0) {
					t_outdated = tnode->take_outdated_transaction(*this);
					if (t_outdated.has_value() &&
					    t_outdated->get()->kind == WorkKind::Transaction) {
						oneway_node_to_drop =
							static_cast<Transaction *>(t_outdated->get())
								->take_allocation_oneway_node();
					}
				}
			}

			int rc = tnode->submit_oneway(
				move(self_work), process->inner, &rejected_work);
			bool was_frozen = frozen_rejects_txns(process->inner.is_frozen);
			proc_guard.unlock();

			t_outdated.reset();
			oneway_node_to_drop.reset();
			rejected_work.reset();

			if (rc != 0) {
				*out_err = BinderError::dead();
				return rc;
			}
			if (was_frozen) {
				*out_err = BinderError::frozen_oneway();
				return -MINDER_EAGAIN;
			}
			return 0;
		}
		minder_pal_log(MINDER_LOG_ERR,
			       "Failed to submit oneway transaction to node.\n");
	}

	if (frozen_rejects_txns(process->inner.is_frozen)) {
		process->inner.sync_recv = true;
		proc_guard.unlock();
		*out_err = BinderError::frozen();
		return -MINDER_EAGAIN;
	}

	PushWorkResult res;
	RefPtr<Thread> target_thread = find_target_thread();
	if (target_thread) {
		info.to_tid = target_thread->id;
		trace_transaction(false, static_cast<int32_t>(debug_id),
				  target_node ? static_cast<int32_t>(target_node->debug_id) : 0,
				  process->task.pid(), target_thread->task.pid(),
				  code, flags);
		res = target_thread->push_work(move(self_work));
		if (res.kind == PushWorkResultKind::OkNotifyPoll)
			process->notify_poll(true);
	} else {
		trace_transaction(false, static_cast<int32_t>(debug_id),
				  target_node ? static_cast<int32_t>(target_node->debug_id) : 0,
				  process->task.pid(), 0, code, flags);
		res = process->inner.push_work(*process, move(self_work));
	}
	proc_guard.unlock();

	if (res.kind == PushWorkResultKind::FailedDead) {
		res.rejected.reset();
		*out_err = BinderError::dead();
		return -MINDER_ESRCH;
	}
	return 0;
}

int Transaction::prepare_file_list(TranslatedFds &out) noexcept
{
	Optional<Allocation> alloc;
	{
		SpinLockGuard guard(alloc_lock_);
		if (!allocation_.has_value())
			return -MINDER_ESRCH;
		alloc.emplace(allocation_.take());
	}

	int rc = alloc->translate_fds(out);
	if (rc == 0) {
		SpinLockGuard guard(alloc_lock_);
		allocation_.emplace(alloc.take());
		return 0;
	}
	/* Eagerly free alloc on failure */
	alloc.reset();
	return rc;
}

int Transaction::do_work(Thread &thread, BinderReturnWriter &writer,
			 bool *out_continue) noexcept
{
	auto send_failed_reply = make_scope_guard([this]() {
		if (target_node && !is_oneway())
			from->deliver_reply(false, Optional<WorkPtr>(),
					    MINDER_BR_FAILED_REPLY, this, nullptr);
		drop_outstanding_txn();
	});

	TranslatedFds files;
	if (prepare_file_list(files) != 0) {
		MINDER_DEBUG(DBG_FAILED_TRANSACTION,
			     "transaction %zu to %d failed, fd fixups failed, size %zu-%zu",
			     debug_id, to->task.pid(), data_size, offsets_size);
		*out_continue = true;
		return 0;
	}

	struct minder_transaction_data_secctx tr_sec{};
	auto &tr = tr_sec.transaction_data;
	if (target_node) {
		uint64_t nptr = 0;
		uint64_t ncookie = 0;
		target_node->get_id(&nptr, &ncookie);
		tr.target.ptr = static_cast<minder_uintptr_t>(nptr);
		tr.cookie = static_cast<minder_uintptr_t>(ncookie);
	}
	tr.code = code;
	tr.flags = flags;
	tr.data_size = static_cast<minder_size_t>(data_size);
	tr.data.ptr.buffer = static_cast<minder_uintptr_t>(data_address);
	tr.offsets_size = static_cast<minder_size_t>(offsets_size);
	if (tr.offsets_size > 0) {
		size_t aligned = 0;
		(void)ptr_align(data_size, &aligned);
		tr.data.ptr.offsets = static_cast<minder_uintptr_t>(
			data_address + aligned);
	}
	tr.sender_euid = minder_pal_uid_in_current_ns(sender_euid);
	tr.sender_pid = 0;
	if (target_node && !is_oneway())
		tr.sender_pid = from->process->pid_in_current_ns();

	uint32_t ret_code = MINDER_BR_TRANSACTION;
	if (!target_node)
		ret_code = MINDER_BR_REPLY;
	else if (txn_security_ctx_off.has_value())
		ret_code = MINDER_BR_TRANSACTION_SEC_CTX;

	int rc = writer.write_code(ret_code);
	if (rc != 0)
		return rc;
	if (txn_security_ctx_off.has_value()) {
		tr_sec.secctx = static_cast<minder_uintptr_t>(
			data_address + *txn_security_ctx_off);
		rc = writer.write_payload(tr_sec);
	} else {
		rc = writer.write_payload(tr);
	}
	if (rc != 0)
		return rc;

	Optional<Allocation> alloc;
	{
		SpinLockGuard guard(alloc_lock_);
		if (!allocation_.has_value())
			return -MINDER_ESRCH;
		alloc.emplace(allocation_.take());
	}

	/* Dismiss failure reply — no error paths allowed from here on out. */
	send_failed_reply.dismiss();

	KVec<uint32_t> cof = files.commit();
	alloc->set_info_close_on_free(move(cof));
	alloc->keep_alive();
	alloc.reset();

	drop_outstanding_txn();
	trace_transaction_received(static_cast<int32_t>(debug_id));

	if (target_node && !is_oneway())
		thread.set_current_transaction(RefPtr<Transaction>::retain(this));

	*out_continue = false;
	return 0;
}

void Transaction::cancel() noexcept
{
	Optional<Allocation> alloc;
	{
		SpinLockGuard guard(alloc_lock_);
		if (allocation_.has_value())
			alloc.emplace(allocation_.take());
	}
	alloc.reset();

	if (target_node && !is_oneway()) {
		from->deliver_reply(false, Optional<WorkPtr>(),
				    MINDER_BR_DEAD_REPLY, this, nullptr);
	} else {
		MINDER_DEBUG_PID(to->task.pid(), DBG_DEAD_TRANSACTION,
				 "undelivered transaction %zu, process died",
				 debug_id);
	}

	drop_outstanding_txn();
}

void Transaction::debug_print(void *seq, const char *,
			      const char *tprefix) const noexcept
{
	debug_print_inner(seq, tprefix);
}

} /* namespace minder */
