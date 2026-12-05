// SPDX-License-Identifier: (GPL-2.0-only OR BSD-3-Clause)
/*
 * Minder Binder IPC - Thread, Object Translation & Command Loop (from thread.rs)
 */

#include "thread.hpp"
#include "trace.hpp"

namespace minder {

namespace {

inline bool is_aligned_sz(size_t value, size_t align) noexcept
{
	return (value % align) == 0;
}

class ReadyThreadRegistration {
public:
	ReadyThreadRegistration(Process *proc, Thread *t) noexcept
		: proc_(proc), thread_(t) {}
	ReadyThreadRegistration(const ReadyThreadRegistration &) = delete;
	ReadyThreadRegistration &operator=(const ReadyThreadRegistration &) = delete;

	~ReadyThreadRegistration() noexcept { unregister(); }

	void unregister() noexcept
	{
		if (proc_ && thread_) {
			proc_->unregister_ready_thread(thread_);
			proc_ = nullptr;
			thread_ = nullptr;
		}
	}

private:
	Process *proc_;
	Thread *thread_;
};

} /* namespace */

/* -------------------------------------------------------------------------
 * Scatter-Gather State
 * ------------------------------------------------------------------------- */
struct PointerFixupEntry {
	enum Kind { Fixup, Skip } kind = Fixup;
	uint64_t pointer_value = 0;
	size_t skip = 0;
	size_t target_offset = 0;

	static PointerFixupEntry make_fixup(uint64_t ptr_val, size_t target_off) noexcept
	{
		PointerFixupEntry e;
		e.kind = Fixup;
		e.pointer_value = ptr_val;
		e.target_offset = target_off;
		return e;
	}

	static PointerFixupEntry make_skip(size_t skip_bytes, size_t target_off) noexcept
	{
		PointerFixupEntry e;
		e.kind = Skip;
		e.skip = skip_bytes;
		e.target_offset = target_off;
		return e;
	}
};

struct ScatterGatherEntry {
	size_t obj_index = 0;
	size_t offset = 0;
	size_t sender_uaddr = 0;
	size_t length = 0;
	size_t fixup_min_offset = 0;
	KVec<PointerFixupEntry> pointer_fixups;
};

struct UnusedBufferSpace {
	size_t offset = 0;
	size_t limit = 0;

	int claim_next(size_t size, size_t *out_offset) noexcept
	{
		size_t aligned = 0;
		if (!ptr_align(size, &aligned))
			return -MINDER_EINVAL;
		size_t new_offset = 0;
		if (!checked_add(offset, aligned, &new_offset))
			return -MINDER_EINVAL;
		if (new_offset > limit)
			return -MINDER_EINVAL;
		*out_offset = offset;
		offset = new_offset;
		return 0;
	}
};

struct ParentFixupInfo {
	size_t parent_sg_index = 0;
	size_t num_ancestors = 0;
	size_t new_min_offset = 0;
	size_t target_offset = 0;
};

struct ScatterGatherState {
	UnusedBufferSpace unused_buffer_space;
	KVec<ScatterGatherEntry> sg_entries;
	KVec<size_t> ancestors;

	int validate_parent_fixup(size_t parent, size_t parent_offset,
				  size_t length, ParentFixupInfo *out) const noexcept
	{
		size_t ancestors_i = ancestors.len();
		bool found = false;
		while (ancestors_i > 0) {
			--ancestors_i;
			size_t idx = ancestors[ancestors_i];
			if (sg_entries[idx].obj_index == parent) {
				found = true;
				break;
			}
		}
		if (!found)
			return -MINDER_EINVAL;

		size_t sg_idx = ancestors[ancestors_i];
		if (sg_idx >= sg_entries.len()) {
			minder_pal_log(MINDER_LOG_ERR,
				       "ancestors[%zu]=%zu >= sg_entries.len()=%zu\n",
				       ancestors_i, sg_idx, sg_entries.len());
			return -MINDER_EINVAL;
		}

		const ScatterGatherEntry &entry = sg_entries[sg_idx];
		if (entry.fixup_min_offset > parent_offset) {
			minder_pal_log(MINDER_LOG_WARN,
				       "validate_parent_fixup: fixup_min_offset=%zu, parent_offset=%zu\n",
				       entry.fixup_min_offset, parent_offset);
			return -MINDER_EINVAL;
		}
		size_t new_min = 0;
		if (!checked_add(parent_offset, length, &new_min) ||
		    new_min > entry.length) {
			minder_pal_log(MINDER_LOG_WARN,
				       "validate_parent_fixup: new_min_offset=%zu, length=%zu\n",
				       new_min, entry.length);
			return -MINDER_EINVAL;
		}
		size_t target_off = 0;
		if (!checked_add(entry.offset, parent_offset, &target_off))
			return -MINDER_EINVAL;

		out->parent_sg_index = sg_idx;
		out->num_ancestors = ancestors_i + 1;
		out->new_min_offset = new_min;
		out->target_offset = target_off;
		return 0;
	}
};

/* -------------------------------------------------------------------------
 * ThreadError
 * ------------------------------------------------------------------------- */
int ThreadError::do_work(Thread &, BinderReturnWriter &writer,
			 bool *out_continue) noexcept
{
	uint32_t code = error_code_.load(__ATOMIC_RELAXED);
	error_code_.store(MINDER_BR_OK, __ATOMIC_RELAXED);
	int rc = writer.write_code(code);
	if (rc != 0)
		return rc;
	*out_continue = true;
	return 0;
}

void ThreadError::cancel() noexcept
{
	uint32_t code = error_code_.load(__ATOMIC_RELAXED);
	if (code != MINDER_BR_OK) {
		MINDER_DEBUG_PID(pid_, DBG_DEAD_TRANSACTION,
				 "undelivered TRANSACTION_ERROR: %u", code);
	}
}

void ThreadError::debug_print(void *seq, const char *prefix,
			      const char *) const noexcept
{
	minder_pal_seq_printf(seq, "%stransaction error: %u\n", prefix,
			      error_code_.load(__ATOMIC_RELAXED));
}

/* -------------------------------------------------------------------------
 * InnerThread
 * ------------------------------------------------------------------------- */
InnerThread::~InnerThread() noexcept = default;

bool InnerThread::init(int32_t pid) noexcept
{
	reply_work = ThreadError::create(pid);
	return_work = ThreadError::create(pid);
	if (!reply_work || !return_work)
		return false;
	extended_error.id = next_ee_id();
	extended_error.command = MINDER_BR_OK;
	extended_error.param = 0;
	return true;
}

Optional<WorkPtr> InnerThread::pop_work() noexcept
{
	if (!process_work_list)
		return Optional<WorkPtr>();
	Optional<WorkPtr> ret = work_list.pop_front();
	process_work_list = !work_list.empty();
	return ret;
}

PushWorkResultKind InnerThread::push_work(WorkPtr &work) noexcept
{
	if (is_dead)
		return PushWorkResultKind::FailedDead;
	work_list.push_back(move(work));
	process_work_list = true;
	return (looper_flags & LOOPER_POLL) != 0 ? PushWorkResultKind::OkNotifyPoll
						 : PushWorkResultKind::Ok;
}

PushWorkResultKind InnerThread::push_reply_work(uint32_t code) noexcept
{
	Optional<WorkPtr> wp = WorkPtr::try_from_derived(reply_work);
	if (!wp.has_value()) {
		minder_pal_log(MINDER_LOG_WARN,
			       "Thread reply work is already in use.\n");
		return PushWorkResultKind::Ok;
	}
	reply_work->set_error_code(code);
	return push_work(*wp);
}

PushWorkResultKind InnerThread::push_return_work(uint32_t reply) noexcept
{
	Optional<WorkPtr> wp = WorkPtr::try_from_derived(return_work);
	if (!wp.has_value()) {
		minder_pal_log(MINDER_LOG_WARN,
			       "Thread return work is already in use.\n");
		return PushWorkResultKind::Ok;
	}
	return_work->set_error_code(reply);
	return push_work(*wp);
}

void InnerThread::push_work_deferred(WorkPtr work) noexcept
{
	work_list.push_back(move(work));
}

int InnerThread::pop_transaction_to_reply(const Thread *thread,
					  RefPtr<Transaction> &out) noexcept
{
	if (!current_transaction)
		return -MINDER_EINVAL;
	RefPtr<Transaction> txn = move(current_transaction);
	if (txn->from.get() == thread) {
		current_transaction = move(txn);
		return -MINDER_EINVAL;
	}
	current_transaction = txn->find_from(thread);
	out = move(txn);
	return 0;
}

bool InnerThread::pop_transaction_replied(const Transaction *transaction) noexcept
{
	if (!current_transaction)
		return false;
	if (current_transaction.get() != transaction)
		return false;
	current_transaction = current_transaction->clone_next();
	return true;
}

void InnerThread::looper_enter() noexcept
{
	looper_flags |= LOOPER_ENTERED;
	if ((looper_flags & LOOPER_REGISTERED) != 0)
		looper_flags |= LOOPER_INVALID;
}

void InnerThread::looper_register(bool valid) noexcept
{
	looper_flags |= LOOPER_REGISTERED;
	if (!valid || (looper_flags & LOOPER_ENTERED) != 0)
		looper_flags |= LOOPER_INVALID;
}

void InnerThread::looper_exit() noexcept
{
	looper_flags |= LOOPER_EXITED;
}

bool InnerThread::is_looper() const noexcept
{
	return (looper_flags & (LOOPER_ENTERED | LOOPER_REGISTERED)) != 0;
}

bool InnerThread::should_use_process_work_queue() const noexcept
{
	return !current_transaction && !process_work_list && is_looper();
}

uint32_t InnerThread::poll() noexcept
{
	looper_flags |= LOOPER_POLL;
	if (process_work_list || looper_need_return)
		return MINDER_POLLIN;
	return 0;
}

/* -------------------------------------------------------------------------
 * Thread
 * ------------------------------------------------------------------------- */
Thread::Thread(int32_t tid, RefPtr<Process> proc, TaskHandle t) noexcept
	: id(tid), process(move(proc)), task(move(t)) {}

Thread::~Thread() noexcept
{
	work_condvar.destroy();
	inner_lock.destroy();
}

RefPtr<Thread> Thread::create(int32_t id, RefPtr<Process> proc) noexcept
{
	TaskHandle t = TaskHandle::current();
	if (!t)
		return RefPtr<Thread>();
	RefPtr<Thread> th = RefPtr<Thread>::adopt(
		knew<Thread>(id, proc, move(t)));
	if (!th)
		return RefPtr<Thread>();
	if (!th->inner_lock.init() || !th->work_condvar.init() ||
	    !th->inner.init(proc->task.pid()))
		return RefPtr<Thread>();
	return th;
}

void Thread::debug_print(void *seq, bool print_all) noexcept
{
	SpinLockGuard guard(inner_lock);
	if (print_all || inner.current_transaction || !inner.work_list.empty()) {
		minder_pal_seq_printf(
			seq, "  thread %d: l %02x need_return %d\n",
			id, inner.looper_flags,
			inner.looper_need_return ? 1 : 0);
	}

	RefPtr<Transaction> t_opt = inner.current_transaction;
	while (t_opt) {
		if (t_opt->from.get() == this) {
			t_opt->debug_print_inner(seq, "    outgoing transaction ");
			t_opt = t_opt->from_parent;
		} else if (t_opt->to.ptr_eq(process)) {
			t_opt->debug_print_inner(seq, "    incoming transaction ");
			t_opt = t_opt->find_from(this);
		} else {
			t_opt->debug_print_inner(seq, "    bad transaction ");
			t_opt.reset();
		}
	}

	for (WorkItem *w = inner.work_list.front(); w;
	     w = inner.work_list.next_of(w)) {
		work_debug_print(*w, seq, "    ", "    pending transaction ");
	}
}

void Thread::clear_extended_error(size_t debug_id) noexcept
{
	SpinLockGuard guard(inner_lock);
	inner.extended_error.id = static_cast<uint32_t>(debug_id);
	inner.extended_error.command = MINDER_BR_OK;
	inner.extended_error.param = 0;
}

void Thread::get_extended_error(struct minder_extended_error *out) noexcept
{
	SpinLockGuard guard(inner_lock);
	*out = inner.extended_error;
	inner.extended_error.id = 0;
	inner.extended_error.command = MINDER_BR_OK;
	inner.extended_error.param = 0;
}

void Thread::set_current_transaction(RefPtr<Transaction> transaction) noexcept
{
	SpinLockGuard guard(inner_lock);
	inner.current_transaction = move(transaction);
}

bool Thread::has_current_transaction() noexcept
{
	SpinLockGuard guard(inner_lock);
	return static_cast<bool>(inner.current_transaction);
}

int Thread::get_work_local(bool wait, Optional<WorkPtr> *out_work) noexcept
{
	{
		SpinLockGuard guard(inner_lock);
		if (inner.looper_need_return) {
			*out_work = inner.pop_work();
			return 0;
		}
	}

	if (!wait) {
		SpinLockGuard guard(inner_lock);
		Optional<WorkPtr> w = inner.pop_work();
		if (!w.has_value())
			return -MINDER_EAGAIN;
		*out_work = move(w);
		return 0;
	}

	SpinLockGuard guard(inner_lock);
	for (;;) {
		Optional<WorkPtr> w = inner.pop_work();
		if (w.has_value()) {
			*out_work = move(w);
			return 0;
		}
		inner.looper_flags |= LOOPER_WAITING;
		enum minder_wait_result wr =
			work_condvar.wait_interruptible_freezable(guard);
		inner.looper_flags &= ~LOOPER_WAITING;

		if (wr == MINDER_WAIT_SIGNAL)
			return -MINDER_EINTR;
		if (inner.looper_need_return) {
			out_work->reset();
			return 0;
		}
	}
}

int Thread::get_work(bool wait, Optional<WorkPtr> *out_work) noexcept
{
	{
		SpinLockGuard guard(inner_lock);
		Optional<WorkPtr> w = inner.pop_work();
		if (w.has_value()) {
			*out_work = move(w);
			return 0;
		}
		if (inner.looper_need_return) {
			guard.unlock();
			*out_work = process->get_work();
			return 0;
		}
	}

	if (!wait) {
		Optional<WorkPtr> w = process->get_work();
		if (!w.has_value())
			return -MINDER_EAGAIN;
		*out_work = move(w);
		return 0;
	}

	Optional<WorkPtr> immediate;
	if (process->get_work_or_register(RefPtr<Thread>::retain(this), &immediate)) {
		*out_work = move(immediate);
		return 0;
	}

	ReadyThreadRegistration reg(process.get(), this);

	SpinLockGuard guard(inner_lock);
	for (;;) {
		Optional<WorkPtr> w = inner.pop_work();
		if (w.has_value()) {
			*out_work = move(w);
			return 0;
		}

		inner.looper_flags |= (LOOPER_WAITING | LOOPER_WAITING_PROC);
		enum minder_wait_result wr =
			work_condvar.wait_interruptible_freezable(guard);
		inner.looper_flags &= ~(LOOPER_WAITING | LOOPER_WAITING_PROC);

		bool signal_pending = (wr == MINDER_WAIT_SIGNAL);
		if (signal_pending || inner.looper_need_return) {
			guard.unlock();
			reg.unregister();
			guard.relock();

			Optional<WorkPtr> final_w = inner.pop_work();
			if (final_w.has_value()) {
				*out_work = move(final_w);
				return 0;
			}
			if (signal_pending)
				return -MINDER_EINTR;
			out_work->reset();
			return 0;
		}
	}
}

PushWorkResult Thread::push_work(WorkPtr work) noexcept
{
	bool sync = work_should_sync_wakeup(*work.get());
	return push_work_inner(move(work), sync);
}

PushWorkResult Thread::push_work_inner(WorkPtr work, bool sync) noexcept
{
	PushWorkResult res;
	{
		SpinLockGuard guard(inner_lock);
		res.kind = inner.push_work(work);
	}
	if (res.kind == PushWorkResultKind::FailedDead) {
		res.rejected.emplace(move(work));
	} else {
		if (sync)
			work_condvar.notify_sync();
		else
			work_condvar.notify_one();
	}
	return res;
}

int Thread::push_work_if_looper(WorkPtr work, BinderError *out_err) noexcept
{
	PushWorkResultKind kind = PushWorkResultKind::Ok;
	{
		SpinLockGuard guard(inner_lock);
		if (inner.is_looper() && !inner.is_dead) {
			kind = inner.push_work(work);
			guard.unlock();
			if (kind == PushWorkResultKind::OkNotifyPoll)
				process->notify_poll(false);
			return 0;
		}
	}
	return process->push_work(move(work), out_err);
}

void Thread::push_work_deferred(WorkPtr work) noexcept
{
	SpinLockGuard guard(inner_lock);
	inner.push_work_deferred(move(work));
}

void Thread::push_return_work(uint32_t reply) noexcept
{
	PushWorkResultKind kind;
	{
		SpinLockGuard guard(inner_lock);
		kind = inner.push_return_work(reply);
	}
	if (kind == PushWorkResultKind::OkNotifyPoll)
		process->notify_poll(false);
}

Optional<WorkPtr> Thread::pop_work_even_if_deferred() noexcept
{
	SpinLockGuard guard(inner_lock);
	inner.process_work_list = true;
	return inner.pop_work();
}

int Thread::translate_object(size_t obj_index, size_t offset,
			     BinderObject &object, AllocationView &view,
			     bool allow_fds, ScatterGatherState &sg_state,
			     BinderError *out_err) noexcept
{
	switch (object.hdr.type) {
	case MINDER_TYPE_BINDER:
	case MINDER_TYPE_WEAK_BINDER: {
		bool strong = (object.hdr.type == MINDER_TYPE_BINDER);
		Optional<NodeRef> node_ref;
		int rc = process->get_node(
			object.fbo.binder, object.fbo.cookie, object.fbo.flags,
			strong, *this, node_ref);
		if (rc != 0) {
			*out_err = BinderError::from_errno(rc);
			return rc;
		}
		rc = minder_pal_sec_transfer_binder(
			process->cred.raw(), view.alloc.process->cred.raw());
		if (rc != 0) {
			*out_err = BinderError::from_errno(rc);
			return rc;
		}
		rc = view.transfer_binder_object(
			offset, object.fbo, strong, node_ref.take());
		if (rc != 0) {
			*out_err = BinderError::from_errno(rc);
			return rc;
		}
		return 0;
	}
	case MINDER_TYPE_HANDLE:
	case MINDER_TYPE_WEAK_HANDLE: {
		bool strong = (object.hdr.type == MINDER_TYPE_HANDLE);
		Optional<NodeRef> node_ref;
		int rc = process->get_node_from_handle(
			object.fbo.handle, strong, node_ref);
		if (rc != 0) {
			*out_err = BinderError::from_errno(rc);
			return rc;
		}
		rc = minder_pal_sec_transfer_binder(
			process->cred.raw(), view.alloc.process->cred.raw());
		if (rc != 0) {
			*out_err = BinderError::from_errno(rc);
			return rc;
		}
		rc = view.transfer_binder_object(
			offset, object.fbo, strong, node_ref.take());
		if (rc != 0) {
			*out_err = BinderError::from_errno(rc);
			return rc;
		}
		return 0;
	}
	case MINDER_TYPE_FD: {
		if (!allow_fds) {
			*out_err = BinderError::from_errno(-MINDER_EPERM);
			return -MINDER_EPERM;
		}
		uint32_t fd = object.fdo.fd;
		minder_pal_file_t *file = minder_pal_fget(fd);
		if (!file) {
			*out_err = BinderError::from_errno(-MINDER_EBADF);
			return -MINDER_EBADF;
		}
		int rc = minder_pal_sec_transfer_file(
			process->cred.raw(), view.alloc.process->cred.raw(), file);
		if (rc != 0) {
			minder_pal_fput(file);
			*out_err = BinderError::from_errno(rc);
			return rc;
		}

		struct minder_fd_object obj_write{};
		obj_write.hdr.type = MINDER_TYPE_FD;
		obj_write.fd = 0xFFFFFFFFU;
		obj_write.cookie = object.fdo.cookie;
		rc = view.write(offset, obj_write);
		if (rc != 0) {
			minder_pal_fput(file);
			*out_err = BinderError::from_errno(rc);
			return rc;
		}

		constexpr size_t fd_field_offset =
			offsetof(struct minder_fd_object, fd);
		size_t field_offset = offset + fd_field_offset;
		trace_transaction_fd_send(view.alloc.debug_id, fd, field_offset);

		rc = view.alloc.info_add_fd(file, field_offset, false);
		if (rc != 0) {
			*out_err = BinderError::from_errno(rc);
			return rc;
		}
		return 0;
	}
	case MINDER_TYPE_PTR: {
		if (object.bbo.length > static_cast<minder_size_t>(static_cast<size_t>(-1))) {
			*out_err = BinderError::from_errno(-MINDER_EINVAL);
			return -MINDER_EINVAL;
		}
		size_t obj_length = static_cast<size_t>(object.bbo.length);
		size_t alloc_offset = 0;
		int rc = sg_state.unused_buffer_space.claim_next(
			obj_length, &alloc_offset);
		if (rc != 0) {
			MINDER_DEBUG(DBG_USER_ERROR,
				     "failed to claim space for BINDER_TYPE_PTR (offset=%zu limit=%zu size=%zu)",
				     sg_state.unused_buffer_space.offset,
				     sg_state.unused_buffer_space.limit,
				     obj_length);
			*out_err = BinderError::from_errno(rc);
			return rc;
		}

		size_t sg_state_idx = sg_state.sg_entries.len();
		ScatterGatherEntry entry;
		entry.obj_index = obj_index;
		entry.offset = alloc_offset;
		entry.sender_uaddr = static_cast<size_t>(object.bbo.buffer);
		entry.length = obj_length;
		if (!sg_state.sg_entries.push(move(entry))) {
			*out_err = BinderError::from_errno(-MINDER_ENOMEM);
			return -MINDER_ENOMEM;
		}

		uint64_t buffer_ptr_in_user =
			static_cast<uint64_t>(view.alloc.ptr + alloc_offset);

		if ((object.bbo.flags & MINDER_BUFFER_FLAG_HAS_PARENT) == 0) {
			sg_state.ancestors.clear();
			if (!sg_state.ancestors.push(sg_state_idx)) {
				*out_err = BinderError::from_errno(-MINDER_ENOMEM);
				return -MINDER_ENOMEM;
			}
		} else {
			size_t p_index = static_cast<size_t>(object.bbo.parent);
			size_t p_offset = static_cast<size_t>(object.bbo.parent_offset);
			ParentFixupInfo pinfo{};
			rc = sg_state.validate_parent_fixup(
				p_index, p_offset, sizeof(uint64_t), &pinfo);
			if (rc != 0) {
				*out_err = BinderError::from_errno(rc);
				return rc;
			}
			sg_state.ancestors.truncate(pinfo.num_ancestors);
			if (!sg_state.ancestors.push(sg_state_idx)) {
				*out_err = BinderError::from_errno(-MINDER_ENOMEM);
				return -MINDER_ENOMEM;
			}
			ScatterGatherEntry &parent_entry =
				sg_state.sg_entries[pinfo.parent_sg_index];
			parent_entry.fixup_min_offset = pinfo.new_min_offset;
			if (!parent_entry.pointer_fixups.push(
				    PointerFixupEntry::make_fixup(
					    buffer_ptr_in_user,
					    pinfo.target_offset))) {
				*out_err = BinderError::from_errno(-MINDER_ENOMEM);
				return -MINDER_ENOMEM;
			}
		}

		struct minder_buffer_object obj_write{};
		obj_write.hdr.type = MINDER_TYPE_PTR;
		obj_write.flags = object.bbo.flags;
		obj_write.buffer = static_cast<minder_uintptr_t>(buffer_ptr_in_user);
		obj_write.length = object.bbo.length;
		obj_write.parent = object.bbo.parent;
		obj_write.parent_offset = object.bbo.parent_offset;
		rc = view.write(offset, obj_write);
		if (rc != 0) {
			*out_err = BinderError::from_errno(rc);
			return rc;
		}
		return 0;
	}
	case MINDER_TYPE_FDA: {
		if (!allow_fds) {
			*out_err = BinderError::from_errno(-MINDER_EPERM);
			return -MINDER_EPERM;
		}
		size_t p_index = static_cast<size_t>(object.fdao.parent);
		size_t p_offset = static_cast<size_t>(object.fdao.parent_offset);
		size_t num_fds = static_cast<size_t>(object.fdao.num_fds);
		size_t fds_len = 0;
		if (!checked_mul(num_fds, sizeof(uint32_t), &fds_len)) {
			*out_err = BinderError::from_errno(-MINDER_EINVAL);
			return -MINDER_EINVAL;
		}
		if (!is_aligned_sz(p_offset, sizeof(uint32_t))) {
			MINDER_DEBUG(DBG_USER_ERROR,
				     "FDA parent offset not aligned correctly");
			*out_err = BinderError::from_errno(-MINDER_EINVAL);
			return -MINDER_EINVAL;
		}

		ParentFixupInfo pinfo{};
		int rc = sg_state.validate_parent_fixup(
			p_index, p_offset, fds_len, &pinfo);
		if (rc != 0) {
			*out_err = BinderError::from_errno(rc);
			return rc;
		}

		rc = view.alloc.info_add_fd_reserve(num_fds);
		if (rc != 0) {
			*out_err = BinderError::from_errno(rc);
			return rc;
		}

		sg_state.ancestors.truncate(pinfo.num_ancestors);
		ScatterGatherEntry &parent_entry =
			sg_state.sg_entries[pinfo.parent_sg_index];

		if (!is_aligned_sz(parent_entry.sender_uaddr, sizeof(uint32_t))) {
			MINDER_DEBUG(DBG_USER_ERROR,
				     "FDA parent buffer not aligned correctly");
			*out_err = BinderError::from_errno(-MINDER_EINVAL);
			return -MINDER_EINVAL;
		}

		parent_entry.fixup_min_offset = pinfo.new_min_offset;
		if (!parent_entry.pointer_fixups.push(
			    PointerFixupEntry::make_skip(
				    fds_len, pinfo.target_offset))) {
			*out_err = BinderError::from_errno(-MINDER_ENOMEM);
			return -MINDER_ENOMEM;
		}

		size_t fda_uaddr = 0;
		if (!checked_add(parent_entry.sender_uaddr, p_offset, &fda_uaddr)) {
			*out_err = BinderError::from_errno(-MINDER_EINVAL);
			return -MINDER_EINVAL;
		}

		KVec<uint32_t> fda_fds;
		if (num_fds > 0) {
			if (!fda_fds.reserve_exact(num_fds)) {
				*out_err = BinderError::from_errno(-MINDER_ENOMEM);
				return -MINDER_ENOMEM;
			}
			for (size_t i = 0; i < num_fds; ++i) {
				uint32_t tmp_fd = 0;
				fda_fds.push_within_capacity(tmp_fd);
			}
			UserSliceReader fda_reader(fda_uaddr, fds_len);
			rc = fda_reader.read_raw(fda_fds.data(), fds_len);
			if (rc != 0) {
				*out_err = BinderError::from_errno(rc);
				return rc;
			}
		}

		for (size_t i = 0; i < num_fds; ++i) {
			uint32_t fd = fda_fds[i];
			minder_pal_file_t *file = minder_pal_fget(fd);
			if (!file) {
				*out_err = BinderError::from_errno(-MINDER_EBADF);
				return -MINDER_EBADF;
			}
			rc = minder_pal_sec_transfer_file(
				process->cred.raw(),
				view.alloc.process->cred.raw(), file);
			if (rc != 0) {
				minder_pal_fput(file);
				*out_err = BinderError::from_errno(rc);
				return rc;
			}
			rc = view.alloc.info_add_fd(
				file, pinfo.target_offset + i * sizeof(uint32_t), true);
			if (rc != 0) {
				*out_err = BinderError::from_errno(rc);
				return rc;
			}
		}

		struct minder_fd_array_object obj_write{};
		obj_write.hdr.type = MINDER_TYPE_FDA;
		obj_write.num_fds = object.fdao.num_fds;
		obj_write.parent = object.fdao.parent;
		obj_write.parent_offset = object.fdao.parent_offset;
		rc = view.write(offset, obj_write);
		if (rc != 0) {
			*out_err = BinderError::from_errno(rc);
			return rc;
		}
		return 0;
	}
	default:
		*out_err = BinderError::from_errno(-MINDER_EINVAL);
		return -MINDER_EINVAL;
	}
}

int Thread::apply_sg(Allocation &alloc, ScatterGatherState &sg_state,
		     BinderError *out_err) noexcept
{
	for (size_t i = 0; i < sg_state.sg_entries.len(); ++i) {
		ScatterGatherEntry &sg = sg_state.sg_entries[i];
		size_t end_of_prev = sg.offset;
		size_t offset_end = 0;
		if (!checked_add(sg.offset, sg.length, &offset_end)) {
			*out_err = BinderError::from_errno(-MINDER_EINVAL);
			return -MINDER_EINVAL;
		}

		UserSliceReader reader(sg.sender_uaddr, sg.length);
		for (size_t j = 0; j < sg.pointer_fixups.len(); ++j) {
			const PointerFixupEntry &fix = sg.pointer_fixups[j];
			size_t fix_len = (fix.kind == PointerFixupEntry::Fixup)
						 ? sizeof(uint64_t)
						 : fix.skip;
			size_t fix_off = fix.target_offset;
			size_t target_end = 0;
			if (!checked_add(fix_off, fix_len, &target_end) ||
			    fix_off < end_of_prev || offset_end < target_end) {
				MINDER_DEBUG(DBG_USER_ERROR,
					     "fixups oob %zu %zu %zu %zu",
					     fix_off, end_of_prev, offset_end,
					     target_end);
				*out_err = BinderError::from_errno(-MINDER_EINVAL);
				return -MINDER_EINVAL;
			}

			size_t copy_len = fix_off - end_of_prev;
			int rc = alloc.copy_into(reader, end_of_prev, copy_len);
			if (rc != 0) {
				*out_err = BinderError::from_errno(rc);
				return rc;
			}
			if (fix.kind == PointerFixupEntry::Fixup) {
				rc = alloc.write<uint64_t>(fix_off, fix.pointer_value);
				if (rc != 0) {
					*out_err = BinderError::from_errno(rc);
					return rc;
				}
			}
			rc = reader.skip(fix_len);
			if (rc != 0) {
				*out_err = BinderError::from_errno(rc);
				return rc;
			}
			end_of_prev = target_end;
		}

		int rc = alloc.copy_into(reader, end_of_prev, offset_end - end_of_prev);
		if (rc != 0) {
			*out_err = BinderError::from_errno(rc);
			return rc;
		}
	}
	return 0;
}

int Thread::copy_transaction_data(RefPtr<Process> to_process,
				  TransactionInfo &info,
				  size_t debug_id,
				  bool allow_fds,
				  size_t *txn_security_ctx_offset,
				  Optional<NewAllocation> &out_alloc,
				  BinderError *out_err) noexcept
{
	const char *secctx_ptr = nullptr;
	size_t secctx_len = 0;
	void *secctx_handle = nullptr;

	auto release_secctx = make_scope_guard([&secctx_handle]() {
		if (secctx_handle) {
			minder_pal_sec_release_secctx(secctx_handle);
			secctx_handle = nullptr;
		}
	});

	if (txn_security_ctx_offset) {
		int rc = minder_pal_sec_get_secctx(
			process->cred.raw(), &secctx_ptr, &secctx_len,
			&secctx_handle);
		if (rc != 0) {
			*out_err = BinderError::from_errno(rc);
			return rc;
		}
	}

	size_t data_size = info.data_size;
	size_t aligned_data_size = 0;
	if (!ptr_align(data_size, &aligned_data_size)) {
		*out_err = BinderError::from_errno(-MINDER_EINVAL);
		return -MINDER_EINVAL;
	}
	size_t offsets_size = info.offsets_size;
	size_t buffers_size = info.buffers_size;
	size_t aligned_secctx_size = 0;
	if (txn_security_ctx_offset) {
		if (!ptr_align(secctx_len, &aligned_secctx_size)) {
			*out_err = BinderError::from_errno(-MINDER_EINVAL);
			return -MINDER_EINVAL;
		}
	}

	if (!is_aligned_sz(offsets_size, sizeof(uint64_t)) ||
	    !is_aligned_sz(buffers_size, sizeof(uint64_t))) {
		*out_err = BinderError::from_errno(-MINDER_EINVAL);
		return -MINDER_EINVAL;
	}

	size_t sum1 = 0, sum2 = 0, total = 0;
	if (!checked_add(aligned_data_size, offsets_size, &sum1) ||
	    !checked_add(sum1, buffers_size, &sum2) ||
	    !checked_add(sum2, aligned_secctx_size, &total)) {
		*out_err = BinderError::from_errno(-MINDER_ENOMEM);
		return -MINDER_ENOMEM;
	}
	size_t len = kmax(total, sizeof(uint64_t));
	size_t secctx_off = sum2;

	Optional<NewAllocation> alloc;
	int rc = to_process->buffer_alloc(debug_id, len, info, alloc, out_err);
	if (rc != 0)
		return rc;

	UserSliceReader buffer_reader(info.data_ptr, data_size);
	size_t end_of_prev_obj = 0;
	Optional<ScatterGatherState> sg_state;

	if (offsets_size > 0) {
		UserSliceReader offsets_reader(info.offsets_ptr, offsets_size);
		size_t offsets_start = aligned_data_size;
		size_t offsets_end = aligned_data_size + offsets_size;

		ScatterGatherState &sg = sg_state.emplace();
		sg.unused_buffer_space.offset = offsets_end;
		sg.unused_buffer_space.limit = offsets_end + buffers_size;

		AllocationView view(alloc->inner, data_size);
		size_t index = 0;
		for (size_t index_offset = offsets_start;
		     index_offset < offsets_end;
		     index_offset += sizeof(uint64_t), ++index) {
			uint64_t off64 = 0;
			rc = offsets_reader.read(&off64);
			if (rc != 0) {
				*out_err = BinderError::from_errno(rc);
				return rc;
			}
			rc = view.alloc.write<uint64_t>(index_offset, off64);
			if (rc != 0) {
				*out_err = BinderError::from_errno(rc);
				return rc;
			}
			if (off64 > static_cast<uint64_t>(data_size)) {
				*out_err = BinderError::from_errno(-MINDER_EINVAL);
				return -MINDER_EINVAL;
			}
			size_t offset = static_cast<size_t>(off64);
			if (offset < end_of_prev_obj ||
			    !is_aligned_sz(offset, sizeof(uint32_t))) {
				MINDER_DEBUG(DBG_USER_ERROR,
					     "got transaction with invalid offset");
				*out_err = BinderError::from_errno(-MINDER_EINVAL);
				return -MINDER_EINVAL;
			}

			if (end_of_prev_obj < offset) {
				rc = view.copy_into(buffer_reader, end_of_prev_obj,
						    offset - end_of_prev_obj);
				if (rc != 0) {
					*out_err = BinderError::from_errno(rc);
					return rc;
				}
			}

			BinderObject object;
			rc = BinderObject::read_from(buffer_reader, &object);
			if (rc != 0) {
				*out_err = BinderError::from_errno(rc);
				return rc;
			}

			rc = translate_object(index, offset, object, view,
					      allow_fds, sg, out_err);
			if (rc != 0)
				return rc;

			end_of_prev_obj = offset + object.size();
			view.alloc.set_info_offsets(
				offsets_start, index_offset + sizeof(uint64_t));
		}
	}

	if (end_of_prev_obj > data_size) {
		*out_err = BinderError::from_errno(-MINDER_EINVAL);
		return -MINDER_EINVAL;
	}

	rc = alloc->inner.copy_into(buffer_reader, end_of_prev_obj,
				    data_size - end_of_prev_obj);
	if (rc != 0) {
		*out_err = BinderError::from_errno(rc);
		return rc;
	}

	if (sg_state.has_value()) {
		rc = apply_sg(alloc->inner, *sg_state, out_err);
		if (rc != 0)
			return rc;
	}

	if (txn_security_ctx_offset && secctx_ptr && secctx_len > 0) {
		rc = alloc->inner.write_raw(secctx_off, secctx_ptr, secctx_len);
		if (rc != 0) {
			*out_err = BinderError::from_errno(rc);
			return rc;
		}
		*txn_security_ctx_offset = secctx_off;
	}

	out_alloc = move(alloc);
	return 0;
}

void Thread::unwind_transaction_stack() noexcept
{
	RefPtr<Thread> th = RefPtr<Thread>::retain(this);
	for (;;) {
		RefPtr<Transaction> txn;
		{
			SpinLockGuard guard(th->inner_lock);
			if (th->inner.pop_transaction_to_reply(th.get(), txn) != 0)
				break;
		}
		MINDER_DEBUG(DBG_DEAD_TRANSACTION,
			     "release transaction %zu in, still active",
			     txn->debug_id);

		if (!txn->from->deliver_single_reply(
			    false, Optional<WorkPtr>(), MINDER_BR_DEAD_REPLY,
			    txn.get(), nullptr)) {
			break;
		}
		th = txn->from;
	}
}

void Thread::deliver_reply(bool has_reply,
			   Optional<WorkPtr> reply_txn,
			   uint32_t err_code,
			   const Transaction *transaction,
			   const struct minder_extended_error *ext_err) noexcept
{
	if (deliver_single_reply(has_reply, move(reply_txn), err_code,
				 transaction, ext_err)) {
		transaction->from->unwind_transaction_stack();
	}
}

bool Thread::deliver_single_reply(
	bool has_reply,
	Optional<WorkPtr> reply_txn,
	uint32_t err_code,
	const Transaction *transaction,
	const struct minder_extended_error *ext_err) noexcept
{
	if (has_reply && reply_txn.has_value()) {
		auto *tr = static_cast<Transaction *>(reply_txn->get());
		trace_transaction(true, static_cast<int32_t>(tr->debug_id),
				  0, process->task.pid(), task.pid(),
				  tr->code, tr->flags);
		SpinLockGuard proc_guard(process->inner_lock);
		tr->set_outstanding(process->inner);
	}

	PushWorkResultKind res_kind = PushWorkResultKind::Ok;
	{
		SpinLockGuard guard(inner_lock);
		if (!inner.pop_transaction_replied(transaction)) {
			guard.unlock();
			reply_txn.reset();
			return false;
		}
		if (inner.is_dead) {
			guard.unlock();
			reply_txn.reset();
			return true;
		}
		if (ext_err && inner.extended_error.command == MINDER_BR_OK)
			inner.extended_error = *ext_err;

		if (has_reply && reply_txn.has_value())
			res_kind = inner.push_work(*reply_txn);
		else
			res_kind = inner.push_reply_work(err_code);
	}

	work_condvar.notify_sync();
	if (res_kind == PushWorkResultKind::OkNotifyPoll)
		process->notify_poll(true);
	return false;
}

bool Thread::is_current_transaction(const Transaction *transaction) noexcept
{
	SpinLockGuard guard(inner_lock);
	return inner.current_transaction.get() == transaction;
}

int Thread::top_of_transaction_stack(RefPtr<Transaction> &out) noexcept
{
	SpinLockGuard guard(inner_lock);
	if (inner.current_transaction) {
		if (inner.current_transaction->from.get() == this) {
			minder_pal_log(MINDER_LOG_WARN,
				       "got new transaction with bad transaction stack\n");
			return -MINDER_EINVAL;
		}
		out = inner.current_transaction;
		return 0;
	}
	out.reset();
	return 0;
}

int Thread::read_transaction_info(uint32_t cmd, UserSliceReader &reader,
				  TransactionInfo &info) noexcept
{
	struct minder_transaction_data_sg td{};
	int rc = 0;
	if (cmd == MINDER_BC_TRANSACTION || cmd == MINDER_BC_REPLY) {
		rc = reader.read(&td.transaction_data);
		td.buffers_size = 0;
	} else if (cmd == MINDER_BC_TRANSACTION_SG || cmd == MINDER_BC_REPLY_SG) {
		rc = reader.read(&td);
	} else {
		return -MINDER_EINVAL;
	}
	if (rc != 0)
		return rc;

	info.is_reply = (cmd == MINDER_BC_REPLY || cmd == MINDER_BC_REPLY_SG);
	info.from_pid = process->task.pid();
	info.from_tid = id;
	info.code = td.transaction_data.code;
	info.flags = td.transaction_data.flags;
	info.data_ptr = static_cast<uint64_t>(td.transaction_data.data.ptr.buffer);
	info.data_size = static_cast<size_t>(td.transaction_data.data_size);
	info.offsets_ptr = static_cast<uint64_t>(td.transaction_data.data.ptr.offsets);
	info.offsets_size = static_cast<size_t>(td.transaction_data.offsets_size);
	info.buffers_size = static_cast<size_t>(td.buffers_size);
	info.target_handle = td.transaction_data.target.handle;
	info.debug_id = next_debug_id();
	return 0;
}

int Thread::handle_transaction(uint32_t cmd, UserSliceReader &reader) noexcept
{
	TransactionInfo info;
	int rc = read_transaction_info(cmd, reader, info);
	if (rc != 0)
		return rc;

	clear_extended_error(info.debug_id);

	BinderError berr;
	int ret = 0;
	if (info.is_reply)
		ret = reply_inner(info, &berr);
	else if (info.is_oneway())
		ret = oneway_transaction_inner(info, &berr);
	else
		ret = transaction_inner(info, &berr);

	if (ret != 0) {
		push_return_work(berr.reply);
		if (berr.reply != MINDER_BR_TRANSACTION_COMPLETE) {
			info.reply = berr.reply;
			if (berr.has_source) {
				info.errno_val = berr.source_errno;
				{
					SpinLockGuard guard(inner_lock);
					inner.extended_error.id =
						static_cast<uint32_t>(info.debug_id);
					inner.extended_error.command = berr.reply;
					inner.extended_error.param = berr.source_errno;
				}
				MINDER_DEBUG(
					DBG_FAILED_TRANSACTION,
					"transaction %s to %d:%d failed %s (%d), code %u size %zu-%zu",
					info.is_reply ? "reply"
						      : (info.is_oneway() ? "async" : "call"),
					info.to_pid, info.to_tid,
					berr.debug_name(), berr.source_errno,
					info.code, info.data_size, info.offsets_size);
			}
		}
	}

	if (info.oneway_spam_suspect)
		info.report_netlink(MINDER_BR_ONEWAY_SPAM_SUSPECT, *process->ctx);
	if (info.reply != 0)
		info.report_netlink(info.reply, *process->ctx);

	return 0;
}

int Thread::transaction_inner(TransactionInfo &info,
			      BinderError *out_err) noexcept
{
	Optional<NodeRef> node_ref;
	int rc = process->get_transaction_node(
		info.target_handle, node_ref, out_err);
	if (rc != 0)
		return rc;

	info.to_pid = node_ref->node->owner->task.pid();
	rc = minder_pal_sec_transaction(
		process->cred.raw(), node_ref->node->owner->cred.raw());
	if (rc != 0) {
		*out_err = BinderError::from_errno(rc);
		return rc;
	}

	RefPtr<Transaction> top;
	rc = top_of_transaction_stack(top);
	if (rc != 0) {
		*out_err = BinderError::from_errno(rc);
		return rc;
	}

	RefPtr<DeliverCode> completion_dc = RefPtr<DeliverCode>::make(
		MINDER_BR_TRANSACTION_COMPLETE, process->task.pid());
	if (!completion_dc) {
		*out_err = BinderError::from_errno(-MINDER_ENOMEM);
		return -MINDER_ENOMEM;
	}
	Optional<WorkPtr> list_completion =
		WorkPtr::try_from_derived(completion_dc);
	if (!list_completion.has_value()) {
		*out_err = BinderError::from_errno(-MINDER_ENOMEM);
		return -MINDER_ENOMEM;
	}

	Optional<WorkPtr> txn_work;
	rc = Transaction::create(
		node_ref.take(), move(top), RefPtr<Thread>::retain(this),
		info, &txn_work, out_err);
	if (rc != 0)
		return rc;

	RefPtr<Transaction> txn_ref = RefPtr<Transaction>::retain(
		static_cast<Transaction *>(txn_work->get()));

	{
		SpinLockGuard guard(inner_lock);
		if (!txn_ref->is_stacked_on(inner.current_transaction)) {
			MINDER_DEBUG(DBG_USER_ERROR,
				     "got new transaction with bad transaction stack");
			*out_err = BinderError::from_errno(-MINDER_EINVAL);
			return -MINDER_EINVAL;
		}
		inner.current_transaction = txn_ref;
		inner.push_work_deferred(move(*list_completion));
	}

	rc = txn_ref->submit(move(*txn_work), info, out_err);
	if (rc != 0) {
		completion_dc->skip();
		RefPtr<Transaction> popped;
		{
			SpinLockGuard guard(inner_lock);
			popped = move(inner.current_transaction);
			if (popped)
				inner.current_transaction = popped->clone_next();
		}
		popped.reset();
		return rc;
	}
	return 0;
}

int Thread::reply_inner(TransactionInfo &info, BinderError *out_err) noexcept
{
	RefPtr<Transaction> orig;
	{
		SpinLockGuard guard(inner_lock);
		int rc = inner.pop_transaction_to_reply(this, orig);
		if (rc != 0) {
			MINDER_DEBUG(DBG_USER_ERROR,
				     "got reply transaction with no transaction stack");
			*out_err = BinderError::from_errno(rc);
			return rc;
		}
	}

	if (!orig->from->is_current_transaction(orig.get())) {
		MINDER_DEBUG(DBG_USER_ERROR,
			     "got reply transaction with bad transaction stack");
		*out_err = BinderError::from_errno(-MINDER_EINVAL);
		return -MINDER_EINVAL;
	}

	info.to_tid = orig->from->id;
	info.to_pid = orig->from->process->task.pid();

	BinderError inner_err;
	int rc = 0;
	do {
		RefPtr<DeliverCode> completion_dc = RefPtr<DeliverCode>::make(
			MINDER_BR_TRANSACTION_COMPLETE, process->task.pid());
		Optional<WorkPtr> completion =
			completion_dc ? WorkPtr::try_from_derived(completion_dc)
				      : Optional<WorkPtr>();
		if (!completion.has_value()) {
			inner_err = BinderError::from_errno(-MINDER_ENOMEM);
			rc = -MINDER_ENOMEM;
			break;
		}

		bool allow_fds = (orig->flags & MINDER_TF_ACCEPT_FDS) != 0;
		Optional<WorkPtr> reply_work;
		rc = Transaction::create_reply(
			RefPtr<Thread>::retain(this), orig->from->process,
			info, allow_fds, &reply_work, &inner_err);
		if (rc != 0)
			break;

		PushWorkResultKind kind;
		{
			SpinLockGuard guard(inner_lock);
			kind = inner.push_work(*completion);
		}
		if (kind == PushWorkResultKind::OkNotifyPoll)
			process->notify_poll(false);

		orig->from->deliver_reply(
			true, move(reply_work), 0, orig.get(), nullptr);
		return 0;
	} while (false);

	minder_pal_log(MINDER_LOG_WARN,
		       "%d:%d reply to %d failed: %s (%d)\n",
		       info.from_pid, info.from_tid, info.to_pid,
		       inner_err.debug_name(), rc);
	struct minder_extended_error ee{};
	ee.id = static_cast<uint32_t>(info.debug_id);
	ee.command = inner_err.reply;
	ee.param = inner_err.has_source ? inner_err.source_errno : 0;
	orig->from->deliver_reply(
		false, Optional<WorkPtr>(), MINDER_BR_FAILED_REPLY, orig.get(), &ee);
	info.reply = MINDER_BR_FAILED_REPLY;
	out_err->reply = MINDER_BR_TRANSACTION_COMPLETE;
	out_err->has_source = inner_err.has_source;
	out_err->source_errno = inner_err.source_errno;
	return rc;
}

int Thread::oneway_transaction_inner(TransactionInfo &info,
				     BinderError *out_err) noexcept
{
	Optional<NodeRef> node_ref;
	int rc = process->get_transaction_node(
		info.target_handle, node_ref, out_err);
	if (rc != 0)
		return rc;

	info.to_pid = node_ref->node->owner->task.pid();
	rc = minder_pal_sec_transaction(
		process->cred.raw(), node_ref->node->owner->cred.raw());
	if (rc != 0) {
		*out_err = BinderError::from_errno(rc);
		return rc;
	}

	Optional<WorkPtr> txn_work;
	rc = Transaction::create(
		node_ref.take(), RefPtr<Transaction>(),
		RefPtr<Thread>::retain(this), info, &txn_work, out_err);
	if (rc != 0)
		return rc;

	uint32_t code = (process->is_oneway_spam_detection_enabled() &&
			 info.oneway_spam_suspect)
				? MINDER_BR_ONEWAY_SPAM_SUSPECT
				: MINDER_BR_TRANSACTION_COMPLETE;

	RefPtr<DeliverCode> completion_dc =
		RefPtr<DeliverCode>::make(code, process->task.pid());
	Optional<WorkPtr> list_completion =
		completion_dc ? WorkPtr::try_from_derived(completion_dc)
			      : Optional<WorkPtr>();
	if (!list_completion.has_value()) {
		*out_err = BinderError::from_errno(-MINDER_ENOMEM);
		return -MINDER_ENOMEM;
	}

	PushWorkResultKind kind;
	{
		SpinLockGuard guard(inner_lock);
		kind = inner.push_work(*list_completion);
	}

	Transaction *txn_raw = static_cast<Transaction *>(txn_work->get());
	rc = txn_raw->submit(move(*txn_work), info, out_err);
	if (rc != 0) {
		completion_dc->skip();
		return rc;
	}
	if (kind == PushWorkResultKind::OkNotifyPoll)
		process->notify_poll(false);
	return 0;
}

int Thread::write_loop(struct minder_write_read *req) noexcept
{
	uint64_t write_start = req->write_buffer + req->write_consumed;
	size_t write_len = static_cast<size_t>(
		req->write_size >= req->write_consumed
			? (req->write_size - req->write_consumed)
			: 0);
	UserSliceReader reader(write_start, write_len);

	while (reader.len() >= sizeof(uint32_t)) {
		{
			SpinLockGuard guard(inner_lock);
			if (!inner.return_work->is_unused())
				break;
		}
		size_t before = reader.len();
		uint32_t cmd = 0;
		int rc = reader.read(&cmd);
		if (rc != 0)
			return rc;

		trace_command(cmd);
		g_global_stats.inc_bc(cmd);
		process->stats.inc_bc(cmd);

		switch (cmd) {
		case MINDER_BC_TRANSACTION:
		case MINDER_BC_TRANSACTION_SG:
		case MINDER_BC_REPLY:
		case MINDER_BC_REPLY_SG:
			rc = handle_transaction(cmd, reader);
			break;
		case MINDER_BC_FREE_BUFFER: {
			minder_uintptr_t ptr_val = 0;
			rc = reader.read(&ptr_val);
			if (rc == 0) {
				Optional<Allocation> buf = process->buffer_get(
					static_cast<size_t>(ptr_val));
				if (buf.has_value()) {
					if (buf->looper_need_return_on_free()) {
						SpinLockGuard guard(inner_lock);
						inner.looper_need_return = true;
					}
					buf.reset();
				}
			}
			break;
		}
		case MINDER_BC_INCREFS: {
			uint32_t h = 0;
			rc = reader.read(&h);
			if (rc == 0)
				rc = process->update_ref(h, true, false);
			break;
		}
		case MINDER_BC_ACQUIRE: {
			uint32_t h = 0;
			rc = reader.read(&h);
			if (rc == 0)
				rc = process->update_ref(h, true, true);
			break;
		}
		case MINDER_BC_RELEASE: {
			uint32_t h = 0;
			rc = reader.read(&h);
			if (rc == 0)
				rc = process->update_ref(h, false, true);
			break;
		}
		case MINDER_BC_DECREFS: {
			uint32_t h = 0;
			rc = reader.read(&h);
			if (rc == 0)
				rc = process->update_ref(h, false, false);
			break;
		}
		case MINDER_BC_INCREFS_DONE:
			rc = process->inc_ref_done(reader, false);
			break;
		case MINDER_BC_ACQUIRE_DONE:
			rc = process->inc_ref_done(reader, true);
			break;
		case MINDER_BC_REQUEST_DEATH_NOTIFICATION:
			rc = process->request_death(reader, *this);
			break;
		case MINDER_BC_CLEAR_DEATH_NOTIFICATION:
			rc = process->clear_death(reader, *this);
			break;
		case MINDER_BC_DEAD_BINDER_DONE: {
			minder_uintptr_t cookie_val = 0;
			rc = reader.read(&cookie_val);
			if (rc == 0)
				process->dead_binder_done(cookie_val, *this);
			break;
		}
		case MINDER_BC_REGISTER_LOOPER: {
			bool valid = process->register_thread();
			SpinLockGuard guard(inner_lock);
			inner.looper_register(valid);
			break;
		}
		case MINDER_BC_ENTER_LOOPER: {
			SpinLockGuard guard(inner_lock);
			inner.looper_enter();
			break;
		}
		case MINDER_BC_EXIT_LOOPER: {
			SpinLockGuard guard(inner_lock);
			inner.looper_exit();
			break;
		}
		case MINDER_BC_REQUEST_FREEZE_NOTIFICATION:
			rc = process->request_freeze_notif(reader);
			break;
		case MINDER_BC_CLEAR_FREEZE_NOTIFICATION:
			rc = process->clear_freeze_notif(reader);
			break;
		case MINDER_BC_FREEZE_NOTIFICATION_DONE:
			rc = process->freeze_notif_done(reader);
			break;
		default:
			return -MINDER_EINVAL;
		}

		if (rc != 0)
			return rc;

		req->write_consumed += static_cast<minder_size_t>(
			before - reader.len());
	}
	return 0;
}

int Thread::read_loop(struct minder_write_read *req, bool wait) noexcept
{
	uint64_t read_start = req->read_buffer + req->read_consumed;
	size_t read_len = static_cast<size_t>(
		req->read_size >= req->read_consumed
			? (req->read_size - req->read_consumed)
			: 0);
	BinderReturnWriter writer(UserSliceWriter(read_start, read_len), this);

	bool in_pool = false;
	bool has_transaction = false;
	bool thread_todo = false;
	bool use_proc_queue = false;
	{
		SpinLockGuard guard(inner_lock);
		in_pool = inner.is_looper();
		has_transaction = static_cast<bool>(inner.current_transaction);
		thread_todo = !inner.work_list.empty();
		use_proc_queue = inner.should_use_process_work_queue();
	}

	trace_wait_for_work(use_proc_queue, has_transaction, thread_todo);

	bool has_noop_placeholder = false;
	if (req->read_consumed == 0) {
		int rc = writer.write_code(MINDER_BR_NOOP);
		if (rc != 0) {
			minder_pal_log(MINDER_LOG_WARN,
				       "Failure writing BR_NOOP at start of read buffer.\n");
			return rc;
		}
		has_noop_placeholder = true;
	}

	size_t initial_len = writer.len();
	while (writer.len() >= sizeof(struct minder_transaction_data_secctx) + 4) {
		bool do_wait = wait && (initial_len == writer.len());
		Optional<WorkPtr> work;
		int rc = use_proc_queue ? get_work(do_wait, &work)
					: get_work_local(do_wait, &work);
		if (rc != 0) {
			if (rc != -MINDER_EINTR && rc != -MINDER_EAGAIN) {
				minder_pal_log(MINDER_LOG_WARN,
					       "Failure in work getter: %d\n", rc);
			}
			if (initial_len == writer.len())
				return rc;
			break;
		}

		if (!work.has_value())
			break;

		bool cont = false;
		rc = work_do_work(work->into_ref(), *this, writer, &cont);
		if (rc != 0)
			return rc;
		if (!cont)
			break;
	}

	req->read_consumed += static_cast<minder_size_t>(read_len - writer.len());

	if (has_noop_placeholder && in_pool && process->needs_thread()) {
		UserSliceWriter hdr_writer(req->read_buffer,
					   static_cast<size_t>(req->read_size));
		uint32_t spawn = MINDER_BR_SPAWN_LOOPER;
		int rc = hdr_writer.write(spawn);
		if (rc != 0)
			return rc;
	}
	return 0;
}

int Thread::write_read(struct minder_write_read *req, bool blocking) noexcept
{
	int ret = 0;
	if (req->write_size > 0) {
		ret = write_loop(req);
		trace_write_done(ret);
		if (ret != 0) {
			minder_pal_log(MINDER_LOG_WARN,
				       "Write failure %d in pid:%d\n",
				       ret, process->pid_in_current_ns());
			req->read_consumed = 0;
			SpinLockGuard guard(inner_lock);
			inner.looper_need_return = false;
			return ret;
		}
	}

	if (req->read_size > 0) {
		ret = read_loop(req, blocking);
		trace_read_done(ret);
		if (ret != 0 && ret != -MINDER_EINTR) {
			minder_pal_log(MINDER_LOG_WARN,
				       "Read failure %d in pid:%d\n",
				       ret, process->pid_in_current_ns());
		}
	}

	{
		SpinLockGuard guard(inner_lock);
		inner.looper_need_return = false;
	}
	return ret;
}

void Thread::poll_state(bool *out_from_proc, uint32_t *out_mask) noexcept
{
	SpinLockGuard guard(inner_lock);
	*out_from_proc = inner.should_use_process_work_queue();
	*out_mask = inner.poll();
}

void Thread::exit_looper() noexcept
{
	bool should_notify = false;
	{
		SpinLockGuard guard(inner_lock);
		should_notify = (inner.looper_flags & LOOPER_WAITING) != 0;
		if (should_notify)
			inner.looper_need_return = true;
	}
	if (should_notify)
		work_condvar.notify_one();
}

void Thread::release() noexcept
{
	{
		SpinLockGuard guard(inner_lock);
		inner.is_dead = true;
	}
	unwind_transaction_stack();
	while (auto w = pop_work_even_if_deferred()) {
		work_cancel(w->into_ref());
	}
}

} /* namespace minder */
