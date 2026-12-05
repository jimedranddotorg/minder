/* SPDX-License-Identifier: (GPL-2.0-only OR BSD-3-Clause) */
/*
 * Minder Binder IPC - Thread & Transaction Stack (reverse-engineered from thread.rs)
 */

#ifndef _MINDER_CORE_THREAD_HPP_
#define _MINDER_CORE_THREAD_HPP_

#include "process.hpp"
#include "transaction.hpp"

namespace minder {

enum LooperFlag : uint32_t {
	LOOPER_REGISTERED = (1U << 0),
	LOOPER_ENTERED = (1U << 1),
	LOOPER_EXITED = (1U << 2),
	LOOPER_INVALID = (1U << 3),
	LOOPER_WAITING = (1U << 4),
	LOOPER_WAITING_PROC = (1U << 5),
	LOOPER_POLL = (1U << 6),
};

class ThreadError final : public WorkItem {
public:
	static RefPtr<ThreadError> create(int32_t pid) noexcept
	{
		return RefPtr<ThreadError>::make(pid);
	}

	explicit ThreadError(int32_t p) noexcept
		: WorkItem(WorkKind::ThreadError), pid_(p) {}

	void set_error_code(uint32_t code) noexcept
	{
		error_code_.store(code, __ATOMIC_RELAXED);
	}

	bool is_unused() const noexcept
	{
		return error_code_.load(__ATOMIC_RELAXED) == MINDER_BR_OK;
	}

	int do_work(Thread &thread, BinderReturnWriter &writer,
		    bool *out_continue) noexcept;
	void cancel() noexcept;
	bool should_sync_wakeup() const noexcept { return false; }
	void debug_print(void *seq, const char *prefix,
			 const char *tprefix) const noexcept;

private:
	Atomic<uint32_t> error_code_{MINDER_BR_OK};
	int32_t pid_;
};

struct InnerThread {
	uint32_t looper_flags = 0;
	bool looper_need_return = false;
	bool is_dead = false;
	RefPtr<ThreadError> reply_work;
	RefPtr<ThreadError> return_work;
	bool process_work_list = false;
	WorkList work_list;
	RefPtr<Transaction> current_transaction;
	struct minder_extended_error extended_error{};

	InnerThread() noexcept = default;
	~InnerThread() noexcept;

	bool init(int32_t pid) noexcept;

	Optional<WorkPtr> pop_work() noexcept;
	PushWorkResultKind push_work(WorkPtr &work) noexcept;
	PushWorkResultKind push_reply_work(uint32_t code) noexcept;
	PushWorkResultKind push_return_work(uint32_t reply) noexcept;
	void push_work_deferred(WorkPtr work) noexcept;

	int pop_transaction_to_reply(const Thread *thread,
				     RefPtr<Transaction> &out) noexcept;
	bool pop_transaction_replied(const Transaction *transaction) noexcept;

	void looper_enter() noexcept;
	void looper_register(bool valid) noexcept;
	void looper_exit() noexcept;
	bool is_looper() const noexcept;
	bool should_use_process_work_queue() const noexcept;
	uint32_t poll() noexcept;
};

struct ScatterGatherState;

class Thread final : public RefCounted {
public:
	int32_t id = 0;
	RefPtr<Process> process;
	TaskHandle task;
	SpinLock inner_lock;
	InnerThread inner;
	CondVar work_condvar;
	IntrusiveLink ready_links;
	Atomic<bool> in_ready_list{false};

	static RefPtr<Thread> create(int32_t id, RefPtr<Process> proc) noexcept;
	~Thread() noexcept;

	void debug_print(void *seq, bool print_all) noexcept;
	void clear_extended_error(size_t debug_id) noexcept;
	void get_extended_error(struct minder_extended_error *out) noexcept;

	void set_current_transaction(RefPtr<Transaction> transaction) noexcept;
	bool has_current_transaction() noexcept;

	PushWorkResult push_work(WorkPtr work) noexcept;
	PushWorkResult push_work_inner(WorkPtr work, bool sync) noexcept;
	int push_work_if_looper(WorkPtr work, BinderError *out_err) noexcept;
	void push_work_deferred(WorkPtr work) noexcept;
	void push_return_work(uint32_t reply) noexcept;
	Optional<WorkPtr> pop_work_even_if_deferred() noexcept;

	int copy_transaction_data(RefPtr<Process> to_process,
				  TransactionInfo &info,
				  size_t debug_id,
				  bool allow_fds,
				  size_t *txn_security_ctx_offset,
				  Optional<NewAllocation> &out_alloc,
				  BinderError *out_err) noexcept;

	void unwind_transaction_stack() noexcept;
	void deliver_reply(bool has_reply,
			   Optional<WorkPtr> reply_txn,
			   uint32_t err_code,
			   const Transaction *transaction,
			   const struct minder_extended_error *ext_err) noexcept;

	int write_read(struct minder_write_read *req, bool blocking) noexcept;
	void poll_state(bool *out_from_proc, uint32_t *out_mask) noexcept;
	void exit_looper() noexcept;
	void release() noexcept;

private:
	template <typename U, typename... Args>
	friend U *knew_flags(uint32_t, Args &&...) noexcept;
	Thread(int32_t tid, RefPtr<Process> proc, TaskHandle t) noexcept;

	int get_work_local(bool wait, Optional<WorkPtr> *out_work) noexcept;
	int get_work(bool wait, Optional<WorkPtr> *out_work) noexcept;

	bool deliver_single_reply(bool has_reply,
				  Optional<WorkPtr> reply_txn,
				  uint32_t err_code,
				  const Transaction *transaction,
				  const struct minder_extended_error *ext_err) noexcept;

	bool is_current_transaction(const Transaction *transaction) noexcept;
	int top_of_transaction_stack(RefPtr<Transaction> &out) noexcept;

	int read_transaction_info(uint32_t cmd, UserSliceReader &reader,
				  TransactionInfo &info) noexcept;
	int handle_transaction(uint32_t cmd, UserSliceReader &reader) noexcept;
	int transaction_inner(TransactionInfo &info, BinderError *out_err) noexcept;
	int reply_inner(TransactionInfo &info, BinderError *out_err) noexcept;
	int oneway_transaction_inner(TransactionInfo &info,
				     BinderError *out_err) noexcept;

	int translate_object(size_t obj_index, size_t offset,
			     BinderObject &object, AllocationView &view,
			     bool allow_fds, ScatterGatherState &sg_state,
			     BinderError *out_err) noexcept;
	int apply_sg(Allocation &alloc, ScatterGatherState &sg_state,
		     BinderError *out_err) noexcept;

	int write_loop(struct minder_write_read *req) noexcept;
	int read_loop(struct minder_write_read *req, bool wait) noexcept;
};

} /* namespace minder */

#endif /* _MINDER_CORE_THREAD_HPP_ */
