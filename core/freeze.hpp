/* SPDX-License-Identifier: (GPL-2.0-only OR BSD-3-Clause) */
/*
 * Minder Binder IPC - Process Freeze Notifications (from freeze.rs)
 */

#ifndef _MINDER_CORE_FREEZE_HPP_
#define _MINDER_CORE_FREEZE_HPP_

#include "node.hpp"

namespace minder {

struct FreezeCookie {
	uint64_t val = 0;

	bool operator<(const FreezeCookie &o) const noexcept { return val < o.val; }
	bool operator==(const FreezeCookie &o) const noexcept { return val == o.val; }
	bool operator!=(const FreezeCookie &o) const noexcept { return val != o.val; }
};

struct FreezeListener {
	RefPtr<Node> node;
	FreezeCookie cookie;
	Optional<bool> last_is_frozen;
	bool is_pending = false;
	bool is_clearing = false;
	uint64_t num_pending_duplicates = 0;
	uint64_t num_cleared_duplicates = 0;

	FreezeListener() noexcept = default;
	FreezeListener(RefPtr<Node> n, FreezeCookie c) noexcept;
	FreezeListener(const FreezeListener &) = delete;
	FreezeListener &operator=(const FreezeListener &) = delete;
	FreezeListener(FreezeListener &&) noexcept;
	FreezeListener &operator=(FreezeListener &&) noexcept;
	~FreezeListener() noexcept;

	bool allow_duplicate(const RefPtr<Node> &n) const noexcept;
	KVec<RefPtr<Process>> on_process_cleanup(const Process *proc) const noexcept;
};

class FreezeMessage final : public WorkItem {
public:
	static Optional<WorkPtr> create(FreezeCookie cookie, int32_t pid) noexcept;
	~FreezeMessage() noexcept = default;

	int do_work(Thread &thread, BinderReturnWriter &writer,
		    bool *out_continue) noexcept;
	void cancel() noexcept;
	bool should_sync_wakeup() const noexcept { return false; }
	void debug_print(void *seq, const char *prefix,
			 const char *tprefix) const noexcept;

private:
	template <typename U, typename... Args>
	friend U *knew_flags(uint32_t, Args &&...) noexcept;
	FreezeMessage(FreezeCookie c, int32_t p) noexcept
		: WorkItem(WorkKind::FreezeMessage), cookie_(c), pid_(p) {}

	FreezeCookie cookie_;
	int32_t pid_;
};

struct FreezeMessageBatchEntry {
	RefPtr<Process> proc;
	WorkPtr msg;

	FreezeMessageBatchEntry(RefPtr<Process> p, WorkPtr m) noexcept;
	FreezeMessageBatchEntry(const FreezeMessageBatchEntry &) = delete;
	FreezeMessageBatchEntry &operator=(const FreezeMessageBatchEntry &) = delete;
	FreezeMessageBatchEntry(FreezeMessageBatchEntry &&) noexcept;
	FreezeMessageBatchEntry &operator=(FreezeMessageBatchEntry &&) noexcept;
	~FreezeMessageBatchEntry() noexcept;
};

struct FreezeMessages {
	KVec<FreezeMessageBatchEntry> batch;

	void send_messages() noexcept;
};

} /* namespace minder */

#endif /* _MINDER_CORE_FREEZE_HPP_ */
