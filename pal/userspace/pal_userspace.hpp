/* SPDX-License-Identifier: (GPL-2.0-only OR BSD-3-Clause) */
/*
 * Minder Binder IPC - Host Userspace Test PAL Declarations
 */

#ifndef _MINDER_PAL_USERSPACE_HPP_
#define _MINDER_PAL_USERSPACE_HPP_

#include "minder_core.h"
#include "minder_pal.h"

#include <atomic>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace minder {
namespace testing {

struct TestFileHandle {
	bool nonblock = false;
	uint32_t euid = 1000;
	std::string secctx = "u:r:untrusted_app:s0";
	std::string label;
};

struct TestVma {
	uint64_t addr = 0;
	size_t size = 1024 * 1024;
	bool writable = false;
	uint64_t pgoff = 0;
};

struct RecordedNlReport {
	uint32_t error = 0;
	std::string context;
	uint32_t from_pid = 0;
	uint32_t from_tid = 0;
	bool has_to_pid = false;
	uint32_t to_pid = 0;
	bool has_to_tid = false;
	uint32_t to_tid = 0;
	bool is_reply = false;
	uint32_t flags = 0;
	uint32_t code = 0;
	uint32_t data_size = 0;
};

struct TraceEvent {
	std::string name;
	int32_t debug_id = 0;
	uint32_t code = 0;
	int32_t extra = 0;
};

struct LsmPolicy {
	bool allow_set_context_mgr = true;
	bool allow_transaction = true;
	bool allow_transfer_binder = true;
	bool allow_transfer_file = true;
	std::function<int(const char *from_ctx, const char *to_ctx)> custom_txn;
};

class TestHarness {
public:
	static void reset();

	static void set_identity(int32_t tgid, int32_t tid,
				 uint32_t euid = 1000,
				 const char *secctx = "u:r:untrusted_app:s0");
	static int32_t current_tgid();
	static int32_t current_tid();
	static uint32_t current_euid();

	class ScopedIdentity {
	public:
		ScopedIdentity(int32_t tgid, int32_t tid,
			       uint32_t euid = 1000,
			       const char *secctx = "u:r:untrusted_app:s0");
		~ScopedIdentity();

		ScopedIdentity(const ScopedIdentity &) = delete;
		ScopedIdentity &operator=(const ScopedIdentity &) = delete;

	private:
		int32_t prev_tgid_;
		int32_t prev_tid_;
		uint32_t prev_euid_;
		std::string prev_secctx_;
	};

	static uint32_t create_test_fd(int32_t tgid, const std::string &tag = "pipe");
	static bool has_fd(int32_t tgid, uint32_t fd);
	static std::string fd_tag(int32_t tgid, uint32_t fd);
	static void close_fd(int32_t tgid, uint32_t fd);
	static std::vector<std::pair<int32_t, uint32_t>> deferred_closed_fds();
	static void clear_deferred_closed_fds();

	static void inject_signal(int32_t tid);
	static void clear_signal(int32_t tid);

	static void flush_deferred_work();

	static size_t simulate_shrinker_reclaim();
	static size_t total_resident_pages();
	static size_t total_in_use_pages();

	static void set_lsm_policy(const LsmPolicy &policy);
	static void set_fault_addr(uint64_t bad_addr);

	static void set_netlink_listeners(bool active);
	static std::vector<RecordedNlReport> netlink_reports();
	static void clear_netlink_reports();

	static std::vector<TraceEvent> trace_events();
	static void clear_trace_events();
};

} /* namespace testing */
} /* namespace minder */

#endif /* _MINDER_PAL_USERSPACE_HPP_ */
