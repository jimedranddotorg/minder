/* SPDX-License-Identifier: (GPL-2.0-only OR BSD-3-Clause) */
/*
 * Minder Binder IPC - Transaction (reverse-engineered from transaction.rs)
 */

#ifndef _MINDER_CORE_TRANSACTION_HPP_
#define _MINDER_CORE_TRANSACTION_HPP_

#include "allocation.hpp"
#include "error.hpp"

namespace minder {

class Context;
class Process;
struct ProcessInner;
class Thread;

struct TransactionInfo {
	int32_t from_pid = 0;
	int32_t from_tid = 0;
	int32_t to_pid = 0;
	int32_t to_tid = 0;
	uint32_t code = 0;
	uint32_t flags = 0;
	uint64_t data_ptr = 0;
	size_t data_size = 0;
	uint64_t offsets_ptr = 0;
	size_t offsets_size = 0;
	size_t buffers_size = 0;
	uint32_t target_handle = 0;
	int32_t errno_val = 0;
	uint32_t reply = 0;
	bool oneway_spam_suspect = false;
	bool is_reply = false;
	size_t debug_id = 0;

	bool is_oneway() const noexcept
	{
		return (flags & MINDER_TF_ONE_WAY) != 0;
	}

	void report_netlink(uint32_t reply_code, const Context &ctx) const noexcept;
};

class Transaction final : public WorkItem {
public:
	size_t debug_id = 0;
	RefPtr<Node> target_node;
	RefPtr<Transaction> from_parent;
	RefPtr<Thread> from;
	RefPtr<Process> to;
	uint32_t code = 0;
	uint32_t flags = 0;
	size_t data_size = 0;
	size_t offsets_size = 0;
	size_t data_address = 0;
	uint32_t sender_euid = 0;
	Optional<size_t> txn_security_ctx_off;
	uint64_t start_time_ms = 0;

	static int create(NodeRef &&node_ref,
			  RefPtr<Transaction> from_parent,
			  RefPtr<Thread> from,
			  TransactionInfo &info,
			  Optional<WorkPtr> *out_work,
			  BinderError *out_err) noexcept;

	static int create_reply(RefPtr<Thread> from,
				RefPtr<Process> to,
				TransactionInfo &info,
				bool allow_fds,
				Optional<WorkPtr> *out_work,
				BinderError *out_err) noexcept;

	~Transaction() noexcept;

	bool is_oneway() const noexcept
	{
		return (flags & MINDER_TF_ONE_WAY) != 0;
	}

	void debug_print_inner(void *seq, const char *prefix) const noexcept;

	bool is_stacked_on(const RefPtr<Transaction> &onext) const noexcept;
	RefPtr<Transaction> clone_next() const noexcept { return from_parent; }
	RefPtr<Thread> find_target_thread() const noexcept;
	RefPtr<Transaction> find_from(const Thread *thread) const noexcept;

	void set_outstanding(ProcessInner &to_process) noexcept;
	void drop_outstanding_txn() noexcept;

	int submit(WorkPtr self_work, TransactionInfo &info,
		   BinderError *out_err) noexcept;

	bool can_replace(const Transaction &old) const noexcept;

	/* Take oneway_node from allocation if present (used when replacing outdated txn). */
	RefPtr<Node> take_allocation_oneway_node() noexcept;

	int do_work(Thread &thread, BinderReturnWriter &writer,
		    bool *out_continue) noexcept;
	void cancel() noexcept;
	bool should_sync_wakeup() const noexcept { return !is_oneway(); }
	void debug_print(void *seq, const char *prefix,
			 const char *tprefix) const noexcept;

private:
	template <typename U, typename... Args>
	friend U *knew_flags(uint32_t, Args &&...) noexcept;
	Transaction() noexcept : WorkItem(WorkKind::Transaction) {}
	int prepare_file_list(TranslatedFds &out) noexcept;

	SpinLock alloc_lock_;
	Optional<Allocation> allocation_;
	Atomic<bool> is_outstanding_{false};
};

} /* namespace minder */

#endif /* _MINDER_CORE_TRANSACTION_HPP_ */
