// SPDX-License-Identifier: (GPL-2.0-only OR BSD-3-Clause)
/*
 * Minder Binder IPC - Comprehensive Host C++17 Verification Suite
 */

#include "minder_core.h"
#include "minder_pal.h"
#include "minder_uapi.h"
#include "pal_userspace.hpp"
#include "range_alloc.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

using namespace minder;
using namespace minder::testing;

namespace {

int g_tests_run = 0;
int g_tests_failed = 0;

#define ASSERT_TRUE(cond)                                                     \
	do {                                                                  \
		if (!(cond)) {                                                \
			std::fprintf(stderr,                                  \
				     "FAIL: %s:%d: assertion failed: %s\n",   \
				     __FILE__, __LINE__, #cond);              \
			return false;                                         \
		}                                                             \
	} while (0)

#define ASSERT_EQ(a, b)                                                       \
	do {                                                                  \
		auto va = (a);                                                \
		auto vb = (b);                                                \
		if (!(va == vb)) {                                            \
			std::fprintf(stderr,                                  \
				     "FAIL: %s:%d: %s != %s (%lld vs %lld)\n",\
				     __FILE__, __LINE__, #a, #b,              \
				     static_cast<long long>(va),              \
				     static_cast<long long>(vb));             \
			return false;                                         \
		}                                                             \
	} while (0)

#define ASSERT_STREQ(a, b)                                                    \
	do {                                                                  \
		std::string va = (a);                                         \
		std::string vb = (b);                                         \
		if (!(va == vb)) {                                            \
			std::fprintf(stderr,                                  \
				     "FAIL: %s:%d: %s != %s ('%s' vs '%s')\n",\
				     __FILE__, __LINE__, #a, #b,              \
				     va.c_str(), vb.c_str());                 \
			return false;                                         \
		}                                                             \
	} while (0)

#define RUN_TEST(fn)                                                          \
	do {                                                                  \
		++g_tests_run;                                                \
		std::printf("  [RUN ] %s\n", #fn);                            \
		std::fflush(stdout);                                          \
		if (!fn()) {                                                  \
			++g_tests_failed;                                     \
			std::printf("  [FAIL] %s\n", #fn);                    \
		} else {                                                      \
			std::printf("  [PASS] %s\n", #fn);                    \
		}                                                             \
	} while (0)

struct ClientHandle {
	minder_process_t *proc = nullptr;
	TestFileHandle fh;
	TestVma vma;
	int32_t tgid = 0;
	int32_t tid = 0;
	uint32_t euid = 0;
	std::string secctx;

	~ClientHandle() { close(); }

	bool open_and_mmap(minder_context_t *ctx, int32_t pid, uint32_t uid,
			   const char *ctx_str = "u:r:untrusted_app:s0",
			   size_t map_size = 512 * 1024,
			   bool nonblock = false)
	{
		tgid = pid;
		tid = pid;
		euid = uid;
		secctx = ctx_str;
		fh.nonblock = nonblock;
		fh.euid = uid;
		fh.secctx = secctx;
		fh.label = "binder";

		TestHarness::ScopedIdentity id(tgid, tid, euid, secctx.c_str());
		if (minder_process_open(ctx, &fh, nullptr, &proc) != 0)
			return false;
		vma.size = map_size;
		vma.writable = false;
		vma.pgoff = 0;
		return minder_process_mmap(proc, &vma) == 0;
	}

	void close()
	{
		if (proc) {
			TestHarness::ScopedIdentity id(tgid, tid, euid, secctx.c_str());
			minder_process_release(proc);
			proc = nullptr;
			TestHarness::flush_deferred_work();
		}
	}

	int ioctl_tid(int32_t override_tid, enum minder_ioctl_op op,
		      uint32_t raw_cmd, void *karg, size_t karg_sz,
		      uint64_t raw_arg = 0)
	{
		TestHarness::ScopedIdentity id(
			tgid, override_tid, euid, secctx.c_str());
		return minder_process_ioctl(
			proc, &fh, op, raw_cmd, karg, karg_sz, raw_arg);
	}

	int write_read_tid(int32_t override_tid, const void *wbuf, size_t wsz,
			   void *rbuf, size_t rsz,
			   size_t *out_wcons = nullptr,
			   size_t *out_rcons = nullptr)
	{
		struct minder_write_read wr{};
		wr.write_buffer = reinterpret_cast<minder_uintptr_t>(wbuf);
		wr.write_size = static_cast<minder_size_t>(wsz);
		wr.read_buffer = reinterpret_cast<minder_uintptr_t>(rbuf);
		wr.read_size = static_cast<minder_size_t>(rsz);
		int rc = ioctl_tid(
			override_tid, MINDER_OP_WRITE_READ,
			MINDER_LINUX_IOCTL_WRITE_READ, &wr, sizeof(wr));
		if (out_wcons)
			*out_wcons = wr.write_consumed;
		if (out_rcons)
			*out_rcons = wr.read_consumed;
		return rc;
	}

	int enter_looper(int32_t override_tid)
	{
		uint32_t cmd = MINDER_BC_ENTER_LOOPER;
		return write_read_tid(override_tid, &cmd, sizeof(cmd),
				      nullptr, 0);
	}
};

struct BrCmd {
	uint32_t code = 0;
	struct minder_transaction_data_secctx tr{};
	struct minder_ptr_cookie pc{};
	struct minder_frozen_state_info fz{};
	uint64_t uptr = 0;
	int32_t i32 = 0;
};

std::vector<BrCmd> parse_br(const void *buf, size_t len, bool include_noop = false)
{
	std::vector<BrCmd> out;
	const uint8_t *p = static_cast<const uint8_t *>(buf);
	size_t off = 0;
	while (off + sizeof(uint32_t) <= len) {
		uint32_t code = 0;
		std::memcpy(&code, p + off, sizeof(code));
		off += sizeof(uint32_t);
		BrCmd cmd;
		cmd.code = code;
		size_t pay = MINDER_IOC_SIZE(code);
		if (off + pay > len)
			break;
		if (code == MINDER_BR_TRANSACTION || code == MINDER_BR_REPLY) {
			std::memcpy(&cmd.tr.transaction_data, p + off,
				    sizeof(cmd.tr.transaction_data));
		} else if (code == MINDER_BR_TRANSACTION_SEC_CTX) {
			std::memcpy(&cmd.tr, p + off, sizeof(cmd.tr));
		} else if (code == MINDER_BR_INCREFS || code == MINDER_BR_ACQUIRE ||
			   code == MINDER_BR_RELEASE || code == MINDER_BR_DECREFS) {
			std::memcpy(&cmd.pc, p + off, sizeof(cmd.pc));
		} else if (code == MINDER_BR_FROZEN_BINDER) {
			std::memcpy(&cmd.fz, p + off, sizeof(cmd.fz));
		} else if (pay == sizeof(uint64_t)) {
			std::memcpy(&cmd.uptr, p + off, sizeof(cmd.uptr));
		} else if (pay == sizeof(int32_t)) {
			std::memcpy(&cmd.i32, p + off, sizeof(cmd.i32));
		}
		off += pay;
		if (include_noop || code != MINDER_BR_NOOP)
			out.push_back(cmd);
	}
	return out;
}

class CmdBuf {
public:
	template <typename T>
	void push_cmd(uint32_t cmd, const T &payload)
	{
		append_bytes(&cmd, sizeof(cmd));
		append_bytes(&payload, sizeof(payload));
	}

	void push_cmd_no_arg(uint32_t cmd)
	{
		append_bytes(&cmd, sizeof(cmd));
	}

	const void *data() const { return buf_.data(); }
	size_t size() const { return buf_.size(); }

private:
	void append_bytes(const void *p, size_t n)
	{
		const auto *b = static_cast<const uint8_t *>(p);
		buf_.insert(buf_.end(), b, b + n);
	}
	std::vector<uint8_t> buf_;
};

/* -------------------------------------------------------------------------
 * Group 1: UAPI Struct Sizes, Packed Cookie & Ioctl Encodings
 * ------------------------------------------------------------------------- */
bool test_uapi_abi()
{
	ASSERT_EQ(sizeof(struct minder_object_header), 4U);
	ASSERT_EQ(sizeof(struct minder_flat_binder_object), 24U);
	ASSERT_EQ(sizeof(struct minder_fd_object), 24U);
	ASSERT_EQ(sizeof(struct minder_buffer_object), 40U);
	ASSERT_EQ(sizeof(struct minder_fd_array_object), 32U);
	ASSERT_EQ(sizeof(struct minder_write_read), 48U);
	ASSERT_EQ(sizeof(struct minder_version), 4U);
	ASSERT_EQ(sizeof(struct minder_node_debug_info), 24U);
	ASSERT_EQ(sizeof(struct minder_node_info_for_ref), 24U);
	ASSERT_EQ(sizeof(struct minder_freeze_info), 12U);
	ASSERT_EQ(sizeof(struct minder_frozen_status_info), 12U);
	ASSERT_EQ(sizeof(struct minder_frozen_state_info), 16U);
	ASSERT_EQ(sizeof(struct minder_extended_error), 12U);
	ASSERT_EQ(sizeof(struct minder_transaction_data), 64U);
	ASSERT_EQ(sizeof(struct minder_transaction_data_secctx), 72U);
	ASSERT_EQ(sizeof(struct minder_transaction_data_sg), 72U);
	ASSERT_EQ(sizeof(struct minder_ptr_cookie), 16U);
	ASSERT_EQ(sizeof(struct minder_handle_cookie), 12U);
	ASSERT_EQ(sizeof(struct minder_pri_desc), 8U);
	ASSERT_EQ(sizeof(struct minder_pri_ptr_cookie), 24U);

	/* Verify exact Linux BC/BR encodings */
	ASSERT_EQ(MINDER_IOC_NR(MINDER_BC_TRANSACTION), 0U);
	ASSERT_EQ(MINDER_IOC_SIZE(MINDER_BC_TRANSACTION), 64U);
	ASSERT_EQ(MINDER_IOC_NR(MINDER_BR_TRANSACTION), 2U);
	ASSERT_EQ(MINDER_IOC_SIZE(MINDER_BR_TRANSACTION), 64U);
	ASSERT_EQ(MINDER_IOC_SIZE(MINDER_BR_TRANSACTION_SEC_CTX), 72U);
	ASSERT_EQ(MINDER_IOC_SIZE(MINDER_BC_REQUEST_DEATH_NOTIFICATION), 12U);
	ASSERT_EQ(MINDER_IOC_SIZE(MINDER_BC_REQUEST_FREEZE_NOTIFICATION), 12U);
	ASSERT_EQ(MINDER_IOC_SIZE(MINDER_BR_FROZEN_BINDER), 16U);
	return true;
}

/* -------------------------------------------------------------------------
 * Group 2: RangeAllocator Transitions, Coalescing, Boundary Pages & Oneway Cap
 * ------------------------------------------------------------------------- */
bool test_range_allocator()
{
	RangeAllocator<int> alloc(64 * 1024);
	ASSERT_EQ(alloc.free_oneway_space(), 32U * 1024U);
	ASSERT_EQ(alloc.count_buffers(), 0U);

	auto do_reserve = [&](size_t sz, bool oneway, int32_t pid,
			      size_t *off_out, bool *spam_out = nullptr) -> int {
		ReserveNewArgs<int> args;
		args.size = sz;
		args.is_oneway = oneway;
		args.pid = pid;
		args.debug_id = 1;
		for (;;) {
			auto res = alloc.reserve_new(args);
			if (res.kind == ReserveNewOutcome<int>::NeedAlloc) {
				if (!res.make_alloc(args))
					return -MINDER_ENOMEM;
				continue;
			}
			if (res.kind == ReserveNewOutcome<int>::Error)
				return res.err;
			*off_out = res.offset;
			if (spam_out)
				*spam_out = res.oneway_spam_detected;
			return 0;
		}
	};

	/* Allocate 12 buffers -> crosses RANGE_TREE_THRESHOLD (8) from Array into Tree */
	std::vector<size_t> offsets;
	for (int i = 0; i < 12; ++i) {
		size_t off = 0;
		ASSERT_EQ(do_reserve(1024, false, 100, &off), 0);
		Optional<int> val(i);
		ASSERT_EQ(alloc.reservation_commit(off, val), 0);
		offsets.push_back(off);
	}
	ASSERT_EQ(alloc.count_buffers(), 12U);

	/* Uncommit + abort middle adjacent entries [4, 5, 6] to test left/right coalescing */
	for (int idx : {4, 6, 5}) {
		size_t sz = 0, did = 0;
		Optional<int> out;
		ASSERT_EQ(alloc.reserve_existing(offsets[idx], &sz, &did, out), 0);
		ASSERT_TRUE(out.has_value() && *out == idx);
		FreedRange fr{};
		ASSERT_EQ(alloc.reservation_abort(offsets[idx], 4096, &fr), 0);
		/* Since 3 adjacent 1024-byte blocks lie inside page 1 (4096..8192)
		 * bordered by [3] at 3072..4096 and [7] at 7168..8192:
		 * releasing [5] alone has [4] & [6] still live -> 0 pages freed;
		 * but wait: [3] ends at 4096, [4] starts at 4096! Still shared page with [7]. */
		ASSERT_TRUE(fr.start_page_idx >= fr.end_page_idx);
	}
	ASSERT_EQ(alloc.count_buffers(), 9U);

	/* Re-reserve a 3072-byte coalesced hole -> fits right at offset 4096! */
	size_t coalesced_off = 0;
	ASSERT_EQ(do_reserve(3072, false, 100, &coalesced_off), 0);
	ASSERT_EQ(coalesced_off, 4096U);
	Optional<int> v99(99);
	ASSERT_EQ(alloc.reservation_commit(coalesced_off, v99), 0);
	offsets[4] = coalesced_off;

	/* Free remaining entries -> transitions Tree back to Empty */
	for (int i = 0; i < 12; ++i) {
		if (i == 5 || i == 6)
			continue;
		size_t sz = 0, did = 0;
		Optional<int> out;
		ASSERT_EQ(alloc.reserve_existing(offsets[i], &sz, &did, out), 0);
		FreedRange fr{};
		ASSERT_EQ(alloc.reservation_abort(offsets[i], 4096, &fr), 0);
	}
	ASSERT_EQ(alloc.count_buffers(), 0U);

	/* Test 50% oneway space cap (32 KiB max out of 64 KiB) + spam heuristic */
	size_t ow1 = 0, ow2 = 0;
	bool spam1 = false, spam2 = false;
	ASSERT_EQ(do_reserve(20 * 1024, true, 200, &ow1, &spam1), 0);
	ASSERT_TRUE(!spam1);
	/* Now only 12 KiB oneway space left -> allocating 10 KiB drops free < 10% (6.4K) and > size/4 */
	ASSERT_EQ(do_reserve(10 * 1024, true, 200, &ow2, &spam2), 0);
	ASSERT_TRUE(spam2);
	/* Exceeding remaining 2 KiB oneway space returns -ENOSPC */
	size_t ow3 = 0;
	ASSERT_EQ(do_reserve(4096, true, 200, &ow3), -MINDER_ENOSPC);

	return true;
}

/* -------------------------------------------------------------------------
 * Group 3: Context Manager, Version, Looper Spawn, Debug/Ref Info
 * ------------------------------------------------------------------------- */
bool test_context_manager_and_basic_ioctls()
{
	TestHarness::reset();
	ASSERT_EQ(minder_core_init(), 0);
	minder_context_t *ctx = minder_context_create("binder");
	ASSERT_TRUE(ctx != nullptr);

	ClientHandle mgr, mgr2, unpriv, client;
	ASSERT_TRUE(mgr.open_and_mmap(ctx, 100, 1000, "u:r:servicemanager:s0"));

	/* BINDER_VERSION */
	struct minder_version ver{};
	ASSERT_EQ(mgr.ioctl_tid(100, MINDER_OP_VERSION, MINDER_LINUX_IOCTL_VERSION,
				&ver, sizeof(ver)),
		  0);
	ASSERT_EQ(ver.protocol_version, MINDER_CURRENT_PROTOCOL_VERSION);

	/* SET_MAX_THREADS + LSM denial */
	uint32_t max_t = 4;
	ASSERT_EQ(mgr.ioctl_tid(100, MINDER_OP_SET_MAX_THREADS,
				MINDER_LINUX_IOCTL_SET_MAX_THREADS, &max_t,
				sizeof(max_t)),
		  0);

	LsmPolicy deny_mgr;
	deny_mgr.allow_set_context_mgr = false;
	TestHarness::set_lsm_policy(deny_mgr);
	ASSERT_EQ(mgr.ioctl_tid(100, MINDER_OP_SET_CONTEXT_MGR,
				MINDER_LINUX_IOCTL_SET_CONTEXT_MGR, nullptr, 0),
		  -MINDER_EPERM);
	TestHarness::set_lsm_policy(LsmPolicy{});

	/* Set context mgr with NULL karg (Binder legacy ioctl) */
	ASSERT_EQ(mgr.ioctl_tid(100, MINDER_OP_SET_CONTEXT_MGR,
				MINDER_LINUX_IOCTL_SET_CONTEXT_MGR, nullptr, 0),
		  0);

	/* Duplicate fails with -EBUSY */
	ASSERT_TRUE(mgr2.open_and_mmap(ctx, 101, 1000));
	ASSERT_EQ(mgr2.ioctl_tid(101, MINDER_OP_SET_CONTEXT_MGR,
				 MINDER_LINUX_IOCTL_SET_CONTEXT_MGR, nullptr, 0),
		  -MINDER_EBUSY);
	mgr2.close();

	/* Release original manager -> re-claim with different UID fails -EPERM */
	mgr.close();
	ASSERT_TRUE(unpriv.open_and_mmap(ctx, 102, 2000));
	struct minder_flat_binder_object ext_obj{};
	ext_obj.flags = MINDER_FLAT_BINDER_FLAG_ACCEPTS_FDS;
	ext_obj.binder = 0x1111;
	ext_obj.cookie = 0x2222;
	ASSERT_EQ(unpriv.ioctl_tid(102, MINDER_OP_SET_CONTEXT_MGR_EXT,
				   MINDER_LINUX_IOCTL_SET_CONTEXT_MGR_EXT,
				   &ext_obj, sizeof(ext_obj)),
		  -MINDER_EPERM);
	unpriv.close();

	/* Re-claim with original UID 1000 via SET_CONTEXT_MGR_EXT succeeds */
	ASSERT_TRUE(mgr.open_and_mmap(ctx, 103, 1000));
	ASSERT_EQ(mgr.ioctl_tid(103, MINDER_OP_SET_MAX_THREADS,
				MINDER_LINUX_IOCTL_SET_MAX_THREADS, &max_t,
				sizeof(max_t)),
		  0);
	ASSERT_EQ(mgr.ioctl_tid(103, MINDER_OP_SET_CONTEXT_MGR_EXT,
				MINDER_LINUX_IOCTL_SET_CONTEXT_MGR_EXT,
				&ext_obj, sizeof(ext_obj)),
		  0);

	/* Enter looper triggers BR_SPAWN_LOOPER on first read that returns work */
	ASSERT_EQ(mgr.enter_looper(103), 0);

	/* Open client, check GET_NODE_INFO_FOR_REF -EPERM, and send oneway txn to trigger read wakeup */
	ASSERT_TRUE(client.open_and_mmap(ctx, 104, 1000));
	struct minder_node_info_for_ref rinfo{};
	ASSERT_EQ(client.ioctl_tid(104, MINDER_OP_GET_NODE_INFO_FOR_REF,
				   MINDER_LINUX_IOCTL_GET_NODE_INFO_FOR_REF,
				   &rinfo, sizeof(rinfo)),
		  -MINDER_EPERM);

	uint32_t ping = 123;
	struct minder_transaction_data ping_tr{};
	ping_tr.target.handle = 0;
	ping_tr.code = 1;
	ping_tr.flags = MINDER_TF_ONE_WAY;
	ping_tr.data_size = sizeof(ping);
	ping_tr.data.ptr.buffer = reinterpret_cast<minder_uintptr_t>(&ping);
	CmdBuf wb;
	wb.push_cmd(MINDER_BC_TRANSACTION, ping_tr);
	uint8_t crb[512]{};
	size_t crc = 0;
	ASSERT_EQ(client.write_read_tid(104, wb.data(), wb.size(), crb,
					sizeof(crb), nullptr, &crc),
		  0);

	uint8_t rbuf[512]{};
	size_t wc = 0, rc = 0;
	ASSERT_EQ(mgr.write_read_tid(103, nullptr, 0, rbuf,
				     sizeof(rbuf), &wc, &rc),
		  0);
	auto cmds = parse_br(rbuf, rc);
	bool saw_spawn = false, saw_txn = false;
	uint64_t free_p = 0;
	for (auto &c : cmds) {
		if (c.code == MINDER_BR_SPAWN_LOOPER)
			saw_spawn = true;
		if (c.code == MINDER_BR_TRANSACTION) {
			saw_txn = true;
			free_p = c.tr.transaction_data.data.ptr.buffer;
		}
	}
	ASSERT_TRUE(saw_spawn && saw_txn && free_p != 0);
	CmdBuf wf;
	wf.push_cmd(MINDER_BC_FREE_BUFFER, static_cast<minder_uintptr_t>(free_p));
	ASSERT_EQ(mgr.write_read_tid(103, wf.data(), wf.size(), nullptr, 0), 0);

	/* GET_NODE_DEBUG_INFO */
	struct minder_node_debug_info dinfo{};
	ASSERT_EQ(mgr.ioctl_tid(103, MINDER_OP_GET_NODE_DEBUG_INFO,
				MINDER_LINUX_IOCTL_GET_NODE_DEBUG_INFO, &dinfo,
				sizeof(dinfo)),
		  0);
	ASSERT_EQ(dinfo.ptr, 0x1111ULL);
	ASSERT_EQ(dinfo.cookie, 0x2222ULL);
	ASSERT_EQ(dinfo.has_strong_ref, 1U);

	client.close();
	mgr.close();
	minder_context_destroy(ctx);
	minder_core_exit();
	return true;
}

/* -------------------------------------------------------------------------
 * Group 4: Multi-Threaded Sync Transactions, Nested A->B->A & TF_CLEAR_BUF
 * ------------------------------------------------------------------------- */
bool test_sync_transactions_and_nested_callback()
{
	TestHarness::reset();
	ASSERT_EQ(minder_core_init(), 0);
	minder_context_t *ctx = minder_context_create("binder");
	ASSERT_TRUE(ctx != nullptr);

	ClientHandle srv_a, srv_b;
	ASSERT_TRUE(srv_a.open_and_mmap(ctx, 200, 1000, "u:r:a:s0"));
	ASSERT_TRUE(srv_b.open_and_mmap(ctx, 300, 1000, "u:r:b:s0"));

	/* srv_b is context manager (handle 0). Register srv_a node on handle 1 in B. */
	ASSERT_EQ(srv_b.ioctl_tid(300, MINDER_OP_SET_CONTEXT_MGR,
				  MINDER_LINUX_IOCTL_SET_CONTEXT_MGR, nullptr, 0),
		  0);

	std::atomic<bool> b_ok{false};
	std::atomic<bool> saw_nested_on_same_tid{false};

	std::thread thread_b([&]() {
		CmdBuf w1;
		w1.push_cmd_no_arg(MINDER_BC_ENTER_LOOPER);
		uint8_t rb[4096]{};
		size_t rc = 0;

		/* Block waiting for A's first sync transaction (with A's callback node) */
		if (srv_b.write_read_tid(301, w1.data(), w1.size(), rb,
					 sizeof(rb), nullptr, &rc) != 0)
			return;
		auto cmds = parse_br(rb, rc);
		bool got_txn = false;
		uint64_t txn_buf = 0;
		uint32_t cb_handle = 0;
		for (auto &c : cmds) {
			if (c.code == MINDER_BR_TRANSACTION) {
				got_txn = true;
				txn_buf = c.tr.transaction_data.data.ptr.buffer;
				const auto *fbo = reinterpret_cast<
					const struct minder_flat_binder_object *>(
					static_cast<uintptr_t>(txn_buf));
				cb_handle = fbo->handle;
			}
		}
		if (!got_txn || !txn_buf || cb_handle == 0)
			return;

		/*
		 * Acquire callback handle before freeing incoming transaction buffer
		 * (otherwise BC_FREE_BUFFER drops the buffer's transient ref to cb_handle),
		 * then call back into A synchronously!
		 */
		const uint32_t cb_payload = 0xCAFEBABEU;
		struct minder_transaction_data tr{};
		tr.target.handle = cb_handle;
		tr.code = 77;
		tr.flags = MINDER_TF_CLEAR_BUF;
		tr.data_size = sizeof(cb_payload);
		tr.data.ptr.buffer = reinterpret_cast<minder_uintptr_t>(&cb_payload);

		CmdBuf w2;
		w2.push_cmd(MINDER_BC_ACQUIRE, cb_handle);
		w2.push_cmd(MINDER_BC_FREE_BUFFER, static_cast<minder_uintptr_t>(txn_buf));
		w2.push_cmd(MINDER_BC_TRANSACTION, tr);

		uint8_t rb2[4096]{};
		size_t rc2 = 0;
		/* Wait for BR_TRANSACTION_COMPLETE + BR_REPLY from A */
		if (srv_b.write_read_tid(301, w2.data(), w2.size(), rb2,
					 sizeof(rb2), nullptr, &rc2) != 0)
			return;
		bool got_reply = false;
		uint64_t rbuf_ptr = 0;
		for (auto &c : parse_br(rb2, rc2)) {
			if (c.code == MINDER_BR_FAILED_REPLY ||
			    c.code == MINDER_BR_DEAD_REPLY)
				return;
			if (c.code == MINDER_BR_REPLY) {
				got_reply = true;
				rbuf_ptr = c.tr.transaction_data.data.ptr.buffer;
			}
		}
		if (!got_reply) {
			/* Maybe second read needed after BR_TRANSACTION_COMPLETE */
			size_t rc2b = 0;
			if (srv_b.write_read_tid(301, nullptr, 0, rb2,
						 sizeof(rb2), nullptr, &rc2b) != 0)
				return;
			for (auto &c : parse_br(rb2, rc2b)) {
				if (c.code == MINDER_BR_REPLY) {
					got_reply = true;
					rbuf_ptr = c.tr.transaction_data.data.ptr.buffer;
				}
			}
		}
		if (!got_reply)
			return;

		/* Verify TF_CLEAR_BUF clears buffer contents when freed! */
		const uint32_t *reply_val =
			reinterpret_cast<const uint32_t *>(rbuf_ptr);
		if (*reply_val != 0x12345678U)
			return;

		/* Reply to A's initial transaction */
		const uint32_t final_ans = 0xDEADBEEFU;
		struct minder_transaction_data rep{};
		rep.code = 1;
		rep.flags = MINDER_TF_CLEAR_BUF;
		rep.data_size = sizeof(final_ans);
		rep.data.ptr.buffer = reinterpret_cast<minder_uintptr_t>(&final_ans);

		CmdBuf w3;
		w3.push_cmd(MINDER_BC_RELEASE, cb_handle);
		w3.push_cmd(MINDER_BC_FREE_BUFFER, static_cast<minder_uintptr_t>(rbuf_ptr));
		w3.push_cmd(MINDER_BC_REPLY, rep);
		uint8_t rb3[4096]{};
		size_t rc3 = 0;
		if (srv_b.write_read_tid(301, w3.data(), w3.size(), rb3,
					 sizeof(rb3), nullptr, &rc3) == 0) {
			/* Trigger TF_CLEAR_BUF check by observing buffer memory after A frees */
			b_ok.store(true);
		}
	});

	/* Small sleep or let thread_b enter looper; even without sleeping, proc->work handles race! */
	uint8_t data_a[24]{};
	struct minder_flat_binder_object node_a{};
	node_a.hdr.type = MINDER_TYPE_BINDER;
	node_a.flags = MINDER_FLAT_BINDER_FLAG_ACCEPTS_FDS;
	node_a.binder = 0xAA0001ULL;
	node_a.cookie = 0xBB0002ULL;
	std::memcpy(data_a, &node_a, sizeof(node_a));
	uint64_t off_a = 0;

	struct minder_transaction_data tr_a{};
	tr_a.target.handle = 0;
	tr_a.code = 10;
	tr_a.flags = MINDER_TF_ACCEPT_FDS;
	tr_a.data_size = sizeof(data_a);
	tr_a.offsets_size = sizeof(off_a);
	tr_a.data.ptr.buffer = reinterpret_cast<minder_uintptr_t>(data_a);
	tr_a.data.ptr.offsets = reinterpret_cast<minder_uintptr_t>(&off_a);

	CmdBuf wa;
	wa.push_cmd(MINDER_BC_TRANSACTION, tr_a);
	uint8_t rba[4096]{};
	size_t rca = 0;
	ASSERT_EQ(srv_a.write_read_tid(201, wa.data(), wa.size(), rba,
				       sizeof(rba), nullptr, &rca),
		  0);

	/*
	 * A's thread 201 wakes up with BR_TRANSACTION (nested B->A callback on the
	 * SAME stacked thread 201!) or BR_TRANSACTION_COMPLETE first then BR_TRANSACTION.
	 */
	bool handled_cb = false;
	bool got_final_reply = false;
	uint64_t final_buf = 0;

	auto process_a_cmds = [&](const std::vector<BrCmd> &cmds) -> bool {
		for (auto &c : cmds) {
			if (c.code == MINDER_BR_TRANSACTION &&
			    c.tr.transaction_data.code == 77) {
				saw_nested_on_same_tid.store(true);
				const uint32_t *val = reinterpret_cast<const uint32_t *>(
					c.tr.transaction_data.data.ptr.buffer);
				if (*val != 0xCAFEBABEU)
					return false;

				const uint32_t ans = 0x12345678U;
				struct minder_transaction_data rep{};
				rep.flags = MINDER_TF_CLEAR_BUF;
				rep.data_size = sizeof(ans);
				rep.data.ptr.buffer = reinterpret_cast<minder_uintptr_t>(&ans);

				CmdBuf wc;
				wc.push_cmd(MINDER_BC_FREE_BUFFER,
					    static_cast<minder_uintptr_t>(
						    c.tr.transaction_data.data.ptr.buffer));
				wc.push_cmd(MINDER_BC_REPLY, rep);
				uint8_t rbc[4096]{};
				size_t rcc = 0;
				if (srv_a.write_read_tid(201, wc.data(), wc.size(),
							 rbc, sizeof(rbc),
							 nullptr, &rcc) != 0)
					return false;
				handled_cb = true;
				/* Drain rbc for final reply if present */
				for (auto &c2 : parse_br(rbc, rcc)) {
					if (c2.code == MINDER_BR_REPLY) {
						got_final_reply = true;
						final_buf = c2.tr.transaction_data.data.ptr.buffer;
					}
				}
			} else if (c.code == MINDER_BR_REPLY) {
				got_final_reply = true;
				final_buf = c.tr.transaction_data.data.ptr.buffer;
			}
		}
		return true;
	};

	ASSERT_TRUE(process_a_cmds(parse_br(rba, rca)));
	for (int round = 0; round < 5 && (!handled_cb || !got_final_reply); ++round) {
		size_t rca2 = 0;
		ASSERT_EQ(srv_a.write_read_tid(201, nullptr, 0, rba,
					       sizeof(rba), nullptr, &rca2),
			  0);
		ASSERT_TRUE(process_a_cmds(parse_br(rba, rca2)));
	}

	thread_b.join();
	ASSERT_TRUE(b_ok.load());
	ASSERT_TRUE(saw_nested_on_same_tid.load());
	ASSERT_TRUE(handled_cb);
	ASSERT_TRUE(got_final_reply);
	ASSERT_EQ(*reinterpret_cast<const uint32_t *>(final_buf), 0xDEADBEEFU);

	/* Verify TF_CLEAR_BUF zeroes the mapped buffer upon BC_FREE_BUFFER */
	CmdBuf wf;
	wf.push_cmd(MINDER_BC_FREE_BUFFER, static_cast<minder_uintptr_t>(final_buf));
	ASSERT_EQ(srv_a.write_read_tid(201, wf.data(), wf.size(), nullptr, 0), 0);
	ASSERT_EQ(*reinterpret_cast<const uint32_t *>(final_buf), 0U);

	srv_a.close();
	srv_b.close();
	minder_context_destroy(ctx);
	minder_core_exit();
	return true;
}

/* -------------------------------------------------------------------------
 * Group 5: Refcounting, Weak/Strong Nodes, BC_*_DONE & NodeWrapper
 * ------------------------------------------------------------------------- */
bool test_refcounting_and_node_wrapper()
{
	TestHarness::reset();
	ASSERT_EQ(minder_core_init(), 0);
	minder_context_t *ctx = minder_context_create("binder");
	ASSERT_TRUE(ctx != nullptr);

	ClientHandle owner, client;
	ASSERT_TRUE(owner.open_and_mmap(ctx, 400, 1000));
	ASSERT_TRUE(client.open_and_mmap(ctx, 401, 1000));

	/* Register context manager in owner, and both enter looper */
	ASSERT_EQ(owner.ioctl_tid(400, MINDER_OP_SET_CONTEXT_MGR,
				  MINDER_LINUX_IOCTL_SET_CONTEXT_MGR, nullptr, 0),
		  0);
	ASSERT_EQ(owner.enter_looper(400), 0);
	ASSERT_EQ(client.enter_looper(401), 0);

	/*
	 * Client sends [WEAK_BINDER(0x7001), BINDER(0x7001)] in the same transaction:
	 * obj 0 queues Node(0x7001) on client thread (weak 0->1);
	 * obj 1 triggers EAGAIN -> CritIncrWrapper (NodeWrapper) for strong 0->1!
	 * Use read_size = 0 so client keeps the work items queued, then drains
	 * BR_INCREFS + BR_ACQUIRE together when reading.
	 */
	uint8_t buf[48]{};
	struct minder_flat_binder_object wb_obj{};
	wb_obj.hdr.type = MINDER_TYPE_WEAK_BINDER;
	wb_obj.binder = 0x7001ULL;
	wb_obj.cookie = 0x8001ULL;
	struct minder_flat_binder_object sb_obj{};
	sb_obj.hdr.type = MINDER_TYPE_BINDER;
	sb_obj.binder = 0x7001ULL;
	sb_obj.cookie = 0x8001ULL;
	std::memcpy(buf, &wb_obj, 24);
	std::memcpy(buf + 24, &sb_obj, 24);
	uint64_t offs[2] = {0, 24};

	struct minder_transaction_data tr{};
	tr.target.handle = 0;
	tr.code = 1;
	tr.flags = MINDER_TF_ONE_WAY;
	tr.data_size = sizeof(buf);
	tr.offsets_size = sizeof(offs);
	tr.data.ptr.buffer = reinterpret_cast<minder_uintptr_t>(buf);
	tr.data.ptr.offsets = reinterpret_cast<minder_uintptr_t>(offs);

	CmdBuf w1;
	w1.push_cmd(MINDER_BC_TRANSACTION, tr);
	ASSERT_EQ(client.write_read_tid(401, w1.data(), w1.size(),
					nullptr, 0),
		  0);

	/* Owner receives transaction & inspects handle to 0x7001 */
	uint8_t obuf[4096]{};
	size_t orc = 0;
	ASSERT_EQ(owner.write_read_tid(400, nullptr, 0, obuf, sizeof(obuf),
				       nullptr, &orc),
		  0);
	uint64_t o_txn_buf = 0;
	uint32_t h_node = 0;
	for (auto &c : parse_br(obuf, orc)) {
		if (c.code == MINDER_BR_TRANSACTION) {
			o_txn_buf = c.tr.transaction_data.data.ptr.buffer;
			auto *f1 = reinterpret_cast<const struct minder_flat_binder_object *>(
				o_txn_buf);
			h_node = f1->handle;
		}
	}
	ASSERT_TRUE(h_node > 0 && o_txn_buf != 0);

	/* Check GET_NODE_INFO_FOR_REF from manager while handle is alive */
	struct minder_node_info_for_ref ninfo{};
	ninfo.handle = h_node;
	ASSERT_EQ(owner.ioctl_tid(400, MINDER_OP_GET_NODE_INFO_FOR_REF,
				  MINDER_LINUX_IOCTL_GET_NODE_INFO_FOR_REF,
				  &ninfo, sizeof(ninfo)),
		  0);
	ASSERT_EQ(ninfo.strong_count, 1U);
	ASSERT_EQ(ninfo.weak_count, 1U);

	/* Owner acquires h_node again and frees transaction buffer */
	CmdBuf ow;
	ow.push_cmd(MINDER_BC_ACQUIRE, h_node);
	ow.push_cmd(MINDER_BC_FREE_BUFFER, static_cast<minder_uintptr_t>(o_txn_buf));
	ASSERT_EQ(owner.write_read_tid(400, ow.data(), ow.size(), nullptr, 0), 0);

	/* Client drains BR_INCREFS + BR_ACQUIRE + BR_TRANSACTION_COMPLETE */
	uint8_t cbuf[4096]{};
	size_t crc = 0;
	ASSERT_EQ(client.write_read_tid(401, nullptr, 0, cbuf, sizeof(cbuf),
					nullptr, &crc),
		  0);
	CmdBuf cdone;
	bool saw_increfs = false, saw_acquire = false, saw_complete = false;
	for (auto &c : parse_br(cbuf, crc)) {
		if (c.code == MINDER_BR_INCREFS && c.pc.ptr == 0x7001ULL) {
			saw_increfs = true;
			cdone.push_cmd(MINDER_BC_INCREFS_DONE, c.pc);
		} else if (c.code == MINDER_BR_ACQUIRE && c.pc.ptr == 0x7001ULL) {
			saw_acquire = true;
			cdone.push_cmd(MINDER_BC_ACQUIRE_DONE, c.pc);
		} else if (c.code == MINDER_BR_TRANSACTION_COMPLETE) {
			saw_complete = true;
		}
	}
	ASSERT_TRUE(saw_increfs && saw_acquire && saw_complete);
	ASSERT_EQ(client.write_read_tid(401, cdone.data(), cdone.size(),
					nullptr, 0),
		  0);

	/* Owner drops refcounts back down -> triggers BR_RELEASE / BR_DECREFS */
	CmdBuf orel;
	orel.push_cmd(MINDER_BC_RELEASE, h_node);
	orel.push_cmd(MINDER_BC_RELEASE, h_node);
	orel.push_cmd(MINDER_BC_DECREFS, h_node);
	ASSERT_EQ(owner.write_read_tid(400, orel.data(), orel.size(), nullptr, 0), 0);

	crc = 0;
	ASSERT_EQ(client.write_read_tid(401, nullptr, 0, cbuf, sizeof(cbuf),
					nullptr, &crc),
		  0);
	bool saw_release = false, saw_decrefs = false;
	for (auto &c : parse_br(cbuf, crc)) {
		if (c.code == MINDER_BR_RELEASE && c.pc.ptr == 0x7001ULL)
			saw_release = true;
		else if (c.code == MINDER_BR_DECREFS && c.pc.ptr == 0x7001ULL)
			saw_decrefs = true;
	}
	ASSERT_TRUE(saw_release && saw_decrefs);

	owner.close();
	client.close();
	minder_context_destroy(ctx);
	minder_core_exit();
	return true;
}

/* -------------------------------------------------------------------------
 * Group 6: Scatter-Gather (PTR), FD & FDA Passing, Deferred Close, LSM Denial
 * ------------------------------------------------------------------------- */
bool test_scatter_gather_and_fd_passing()
{
	TestHarness::reset();
	ASSERT_EQ(minder_core_init(), 0);
	minder_context_t *ctx = minder_context_create("binder");
	ASSERT_TRUE(ctx != nullptr);

	ClientHandle srv, cli;
	ASSERT_TRUE(srv.open_and_mmap(ctx, 500, 1000, "u:r:srv:s0"));
	ASSERT_TRUE(cli.open_and_mmap(ctx, 501, 1000, "u:r:cli:s0"));
	struct minder_flat_binder_object mgr_obj{};
	mgr_obj.flags = MINDER_FLAT_BINDER_FLAG_ACCEPTS_FDS;
	mgr_obj.binder = 0x5001ULL;
	mgr_obj.cookie = 0x5002ULL;
	ASSERT_EQ(srv.ioctl_tid(500, MINDER_OP_SET_CONTEXT_MGR_EXT,
				MINDER_LINUX_IOCTL_SET_CONTEXT_MGR_EXT,
				&mgr_obj, sizeof(mgr_obj)),
		  0);
	ASSERT_EQ(srv.enter_looper(500), 0);

	/* Create 3 real mock FDs in client process 501 */
	uint32_t fd_single = TestHarness::create_test_fd(501, "single_fd");
	uint32_t fd_arr0 = TestHarness::create_test_fd(501, "arr_fd_0");
	uint32_t fd_arr1 = TestHarness::create_test_fd(501, "arr_fd_1");

	/* Build SG buffers:
	 * Parent buffer (24 bytes): [0..8] uint64_t child_ptr, [8..16] uint32_t fds[2], [16..24] magic
	 * Child buffer (16 bytes): "HELLO_SG_CHILD\0"
	 */
	struct alignas(8) ParentBuf {
		uint64_t child_ptr;
		uint32_t fds[2];
		uint64_t magic;
	} parent_buf{};
	parent_buf.fds[0] = fd_arr0;
	parent_buf.fds[1] = fd_arr1;
	parent_buf.magic = 0x9988776655443322ULL;
	char child_buf[16] = "HELLO_SG_CHILD";

	/* Primary objects array:
	 * obj 0 @ off 0: BINDER_TYPE_FD (fd_single)
	 * obj 1 @ off 24: BINDER_TYPE_PTR (parent_buf, 24 bytes, no parent)
	 * obj 2 @ off 64: BINDER_TYPE_PTR (child_buf, 16 bytes, parent=1, parent_offset=0)
	 * obj 3 @ off 104: BINDER_TYPE_FDA (num_fds=2, parent=1, parent_offset=8)
	 */
	uint8_t primary[136]{};
	struct minder_fd_object fdo{};
	fdo.hdr.type = MINDER_TYPE_FD;
	fdo.fd = fd_single;
	fdo.cookie = 0x5555ULL;

	struct minder_buffer_object p_bbo{};
	p_bbo.hdr.type = MINDER_TYPE_PTR;
	p_bbo.buffer = reinterpret_cast<minder_uintptr_t>(&parent_buf);
	p_bbo.length = sizeof(parent_buf);

	struct minder_buffer_object c_bbo{};
	c_bbo.hdr.type = MINDER_TYPE_PTR;
	c_bbo.flags = MINDER_BUFFER_FLAG_HAS_PARENT;
	c_bbo.buffer = reinterpret_cast<minder_uintptr_t>(child_buf);
	c_bbo.length = sizeof(child_buf);
	c_bbo.parent = 1;
	c_bbo.parent_offset = 0;

	struct minder_fd_array_object fdao{};
	fdao.hdr.type = MINDER_TYPE_FDA;
	fdao.num_fds = 2;
	fdao.parent = 1;
	fdao.parent_offset = 8;

	std::memcpy(primary + 0, &fdo, 24);
	std::memcpy(primary + 24, &p_bbo, 40);
	std::memcpy(primary + 64, &c_bbo, 40);
	std::memcpy(primary + 104, &fdao, 32);
	uint64_t offs[4] = {0, 24, 64, 104};

	struct minder_transaction_data_sg tr_sg{};
	tr_sg.transaction_data.target.handle = 0;
	tr_sg.transaction_data.code = 42;
	tr_sg.transaction_data.flags = MINDER_TF_ONE_WAY;
	tr_sg.transaction_data.data_size = sizeof(primary);
	tr_sg.transaction_data.offsets_size = sizeof(offs);
	tr_sg.transaction_data.data.ptr.buffer =
		reinterpret_cast<minder_uintptr_t>(primary);
	tr_sg.transaction_data.data.ptr.offsets =
		reinterpret_cast<minder_uintptr_t>(offs);
	tr_sg.buffers_size = sizeof(parent_buf) + sizeof(child_buf);

	/* First verify LSM transfer_file denial rolls back cleanly! */
	LsmPolicy deny_file;
	deny_file.allow_transfer_file = false;
	TestHarness::set_lsm_policy(deny_file);
	{
		CmdBuf wdeny;
		wdeny.push_cmd(MINDER_BC_TRANSACTION_SG, tr_sg);
		uint8_t rtmp[512]{};
		size_t rctmp = 0;
		ASSERT_EQ(cli.write_read_tid(501, wdeny.data(), wdeny.size(),
					     rtmp, sizeof(rtmp), nullptr, &rctmp),
			  0);
		auto ctmp = parse_br(rtmp, rctmp);
		ASSERT_TRUE(!ctmp.empty() && ctmp[0].code == MINDER_BR_FAILED_REPLY);
	}
	TestHarness::set_lsm_policy(LsmPolicy{});

	/* Now send succeeding SG + FD + FDA transaction */
	CmdBuf wsend;
	wsend.push_cmd(MINDER_BC_TRANSACTION_SG, tr_sg);
	uint8_t cr[4096]{};
	size_t crc = 0;
	ASSERT_EQ(cli.write_read_tid(501, wsend.data(), wsend.size(), cr,
				     sizeof(cr), nullptr, &crc),
		  0);
	ASSERT_EQ(parse_br(cr, crc)[0].code, static_cast<uint32_t>(MINDER_BR_TRANSACTION_COMPLETE));

	/* Server receives transaction with translated FDs and patched SG pointers */
	uint8_t sr[4096]{};
	size_t src = 0;
	ASSERT_EQ(srv.write_read_tid(500, nullptr, 0, sr, sizeof(sr), nullptr,
				     &src),
		  0);
	auto scmds = parse_br(sr, src);
	ASSERT_EQ(scmds[0].code, static_cast<uint32_t>(MINDER_BR_TRANSACTION));

	uint64_t rptr = scmds[0].tr.transaction_data.data.ptr.buffer;
	const auto *rfdo = reinterpret_cast<const struct minder_fd_object *>(rptr);
	const auto *rp_bbo = reinterpret_cast<const struct minder_buffer_object *>(rptr + 24);
	ASSERT_TRUE(TestHarness::has_fd(500, rfdo->fd));
	ASSERT_STREQ(TestHarness::fd_tag(500, rfdo->fd), "single_fd");

	const auto *rparent = reinterpret_cast<const ParentBuf *>(
		static_cast<uintptr_t>(rp_bbo->buffer));
	ASSERT_EQ(rparent->magic, 0x9988776655443322ULL);
	const char *rchild = reinterpret_cast<const char *>(
		static_cast<uintptr_t>(rparent->child_ptr));
	ASSERT_STREQ(rchild, "HELLO_SG_CHILD");
	ASSERT_TRUE(TestHarness::has_fd(500, rparent->fds[0]));
	ASSERT_TRUE(TestHarness::has_fd(500, rparent->fds[1]));
	ASSERT_STREQ(TestHarness::fd_tag(500, rparent->fds[0]), "arr_fd_0");
	ASSERT_STREQ(TestHarness::fd_tag(500, rparent->fds[1]), "arr_fd_1");

	/* Close client originals; server FDs must remain valid until BC_FREE_BUFFER */
	TestHarness::close_fd(501, fd_single);
	TestHarness::close_fd(501, fd_arr0);
	TestHarness::close_fd(501, fd_arr1);
	ASSERT_TRUE(TestHarness::has_fd(500, rparent->fds[0]));

	uint32_t saved_single = rfdo->fd;
	uint32_t saved_arr0 = rparent->fds[0];
	uint32_t saved_arr1 = rparent->fds[1];

	/* BC_FREE_BUFFER closes FDA close_on_free FDs (arr_0, arr_1), keeps BINDER_TYPE_FD open! */
	TestHarness::clear_deferred_closed_fds();
	CmdBuf wfree;
	wfree.push_cmd(MINDER_BC_FREE_BUFFER, static_cast<minder_uintptr_t>(rptr));
	ASSERT_EQ(srv.write_read_tid(500, wfree.data(), wfree.size(), sr,
				     sizeof(sr), nullptr, &src),
		  0);
	/* Due to close_on_free, looper_need_return forced immediate return! */
	ASSERT_TRUE(TestHarness::has_fd(500, saved_single));
	ASSERT_TRUE(!TestHarness::has_fd(500, saved_arr0));
	ASSERT_TRUE(!TestHarness::has_fd(500, saved_arr1));
	ASSERT_EQ(TestHarness::deferred_closed_fds().size(), 2U);

	TestHarness::close_fd(500, saved_single);
	srv.close();
	cli.close();
	minder_context_destroy(ctx);
	minder_core_exit();
	return true;
}

/* -------------------------------------------------------------------------
 * Group 7: Security Context (FLAT_BINDER_FLAG_TXN_SECURITY_CTX)
 * ------------------------------------------------------------------------- */
bool test_security_context()
{
	TestHarness::reset();
	ASSERT_EQ(minder_core_init(), 0);
	minder_context_t *ctx = minder_context_create("binder");

	ClientHandle srv, cli;
	ASSERT_TRUE(srv.open_and_mmap(ctx, 600, 1000, "u:r:system_server:s0"));
	ASSERT_TRUE(cli.open_and_mmap(ctx, 601, 10123, "u:r:radio_app:s0"));

	struct minder_flat_binder_object mgr_obj{};
	mgr_obj.flags = MINDER_FLAT_BINDER_FLAG_ACCEPTS_FDS |
			MINDER_FLAT_BINDER_FLAG_TXN_SECURITY_CTX;
	mgr_obj.binder = 0x3333ULL;
	mgr_obj.cookie = 0x4444ULL;
	ASSERT_EQ(srv.ioctl_tid(600, MINDER_OP_SET_CONTEXT_MGR_EXT,
				MINDER_LINUX_IOCTL_SET_CONTEXT_MGR_EXT,
				&mgr_obj, sizeof(mgr_obj)),
		  0);
	ASSERT_EQ(srv.enter_looper(600), 0);

	const char msg[] = "sec_payload";
	struct minder_transaction_data tr{};
	tr.target.handle = 0;
	tr.code = 5;
	tr.flags = MINDER_TF_ONE_WAY;
	tr.data_size = sizeof(msg);
	tr.data.ptr.buffer = reinterpret_cast<minder_uintptr_t>(msg);

	CmdBuf w1;
	w1.push_cmd(MINDER_BC_TRANSACTION, tr);
	uint8_t rb[512]{};
	ASSERT_EQ(cli.write_read_tid(601, w1.data(), w1.size(), rb, sizeof(rb)), 0);

	uint8_t sr[4096]{};
	size_t src = 0;
	ASSERT_EQ(srv.write_read_tid(600, nullptr, 0, sr, sizeof(sr), nullptr,
				     &src),
		  0);
	auto cmds = parse_br(sr, src);
	ASSERT_EQ(cmds[0].code, static_cast<uint32_t>(MINDER_BR_TRANSACTION_SEC_CTX));
	const char *received_ctx = reinterpret_cast<const char *>(
		static_cast<uintptr_t>(cmds[0].tr.secctx));
	ASSERT_STREQ(received_ctx, "u:r:radio_app:s0");
	ASSERT_EQ(cmds[0].tr.transaction_data.sender_euid, 10123U);

	srv.close();
	cli.close();
	minder_context_destroy(ctx);
	minder_core_exit();
	return true;
}

/* -------------------------------------------------------------------------
 * Group 8: Oneway FIFO Serialization, Spam Detection & Netlink Reporting
 * ------------------------------------------------------------------------- */
bool test_oneway_spam_and_netlink()
{
	TestHarness::reset();
	ASSERT_EQ(minder_core_init(), 0);
	minder_context_t *ctx = minder_context_create("binder");

	ClientHandle srv, cli;
	/* Small 16 KiB mmap (8 KiB max oneway budget) to easily hit <10% spam threshold */
	ASSERT_TRUE(srv.open_and_mmap(ctx, 700, 1000, "u:r:srv:s0", 16 * 1024));
	ASSERT_TRUE(cli.open_and_mmap(ctx, 701, 1000, "u:r:cli:s0", 16 * 1024));
	ASSERT_EQ(srv.ioctl_tid(700, MINDER_OP_SET_CONTEXT_MGR,
				MINDER_LINUX_IOCTL_SET_CONTEXT_MGR, nullptr, 0),
		  0);
	ASSERT_EQ(srv.enter_looper(700), 0);

	uint32_t enable_spam = 1;
	ASSERT_EQ(cli.ioctl_tid(701, MINDER_OP_ENABLE_ONEWAY_SPAM_DETECTION,
				MINDER_LINUX_IOCTL_ENABLE_ONEWAY_SPAM_DETECTION,
				&enable_spam, sizeof(enable_spam)),
		  0);

	/* Send 2 oneway txns: 4500B then 3000B -> remaining oneway ~692B (< 1600B) & > 4096B -> spam! */
	std::vector<uint8_t> pay1(4500, 0x11);
	std::vector<uint8_t> pay2(3000, 0x22);
	struct minder_transaction_data t1{}, t2{};
	t1.target.handle = 0;
	t1.code = 100;
	t1.flags = MINDER_TF_ONE_WAY;
	t1.data_size = pay1.size();
	t1.data.ptr.buffer = reinterpret_cast<minder_uintptr_t>(pay1.data());

	t2.target.handle = 0;
	t2.code = 200;
	t2.flags = MINDER_TF_ONE_WAY;
	t2.data_size = pay2.size();
	t2.data.ptr.buffer = reinterpret_cast<minder_uintptr_t>(pay2.data());

	CmdBuf cw;
	cw.push_cmd(MINDER_BC_TRANSACTION, t1);
	cw.push_cmd(MINDER_BC_TRANSACTION, t2);
	uint8_t cr[512]{};
	size_t crc = 0;
	ASSERT_EQ(cli.write_read_tid(701, cw.data(), cw.size(), cr, sizeof(cr),
				     nullptr, &crc),
		  0);
	auto ccmds = parse_br(cr, crc);
	bool saw_complete = false, saw_spam = false;
	for (auto &c : ccmds) {
		if (c.code == MINDER_BR_TRANSACTION_COMPLETE)
			saw_complete = true;
		if (c.code == MINDER_BR_ONEWAY_SPAM_SUSPECT)
			saw_spam = true;
	}
	ASSERT_TRUE(saw_complete && saw_spam);

	/* Server drains ONE at a time (FIFO): code 100 first, then free -> code 200 */
	uint8_t sr[4096]{};
	size_t src = 0;
	ASSERT_EQ(srv.write_read_tid(700, nullptr, 0, sr, sizeof(sr), nullptr,
				     &src),
		  0);
	auto sc1 = parse_br(sr, src);
	ASSERT_EQ(sc1[0].code, static_cast<uint32_t>(MINDER_BR_TRANSACTION));
	ASSERT_EQ(sc1[0].tr.transaction_data.code, 100U);

	/* Free buffer #1 so blocked oneway #2 moves into proc work list */
	CmdBuf swf;
	swf.push_cmd(MINDER_BC_FREE_BUFFER,
		     static_cast<minder_uintptr_t>(sc1[0].tr.transaction_data.data.ptr.buffer));
	src = 0;
	ASSERT_EQ(srv.write_read_tid(700, swf.data(), swf.size(), sr, sizeof(sr),
				     nullptr, &src),
		  0);
	auto sc2 = parse_br(sr, src);
	ASSERT_EQ(sc2[0].code, static_cast<uint32_t>(MINDER_BR_TRANSACTION));
	ASSERT_EQ(sc2[0].tr.transaction_data.code, 200U);

	/* Sending beyond remaining oneway budget (~5192B left out of 8KiB) fails & emits Netlink report */
	TestHarness::clear_netlink_reports();
	std::vector<uint8_t> pay3(6000, 0x33);
	struct minder_transaction_data t3{};
	t3.target.handle = 0;
	t3.code = 300;
	t3.flags = MINDER_TF_ONE_WAY;
	t3.data_size = pay3.size();
	t3.data.ptr.buffer = reinterpret_cast<minder_uintptr_t>(pay3.data());
	CmdBuf cw3;
	cw3.push_cmd(MINDER_BC_TRANSACTION, t3);
	crc = 0;
	ASSERT_EQ(cli.write_read_tid(701, cw3.data(), cw3.size(), cr,
				     sizeof(cr), nullptr, &crc),
		  0);
	ASSERT_EQ(parse_br(cr, crc)[0].code, static_cast<uint32_t>(MINDER_BR_FAILED_REPLY));
	auto reports = TestHarness::netlink_reports();
	ASSERT_EQ(reports.size(), 1U);
	ASSERT_EQ(reports[0].error, static_cast<uint32_t>(MINDER_BR_FAILED_REPLY));
	ASSERT_EQ(reports[0].code, 300U);
	ASSERT_STREQ(reports[0].context, "binder");

	srv.close();
	cli.close();
	minder_context_destroy(ctx);
	minder_core_exit();
	return true;
}

/* -------------------------------------------------------------------------
 * Group 9: Process Freezing, Pending Frozen, TF_UPDATE_TXN & Notifications
 * ------------------------------------------------------------------------- */
bool test_freezing_update_txn_and_freeze_notifications()
{
	TestHarness::reset();
	ASSERT_EQ(minder_core_init(), 0);
	minder_context_t *ctx = minder_context_create("binder");

	ClientHandle srv, cli;
	ASSERT_TRUE(srv.open_and_mmap(ctx, 800, 1000));
	ASSERT_TRUE(cli.open_and_mmap(ctx, 801, 1000));
	ASSERT_EQ(srv.ioctl_tid(800, MINDER_OP_SET_CONTEXT_MGR,
				MINDER_LINUX_IOCTL_SET_CONTEXT_MGR, nullptr, 0),
		  0);
	ASSERT_EQ(srv.enter_looper(800), 0);
	ASSERT_EQ(cli.enter_looper(801), 0);

	/* Acquire handle 0 and register freeze notification (cookie 0xF001) */
	struct minder_handle_cookie fhc{};
	fhc.handle = 0;
	fhc.cookie = 0xF001ULL;
	CmdBuf cw;
	cw.push_cmd(MINDER_BC_ACQUIRE, static_cast<uint32_t>(0));
	cw.push_cmd(MINDER_BC_REQUEST_FREEZE_NOTIFICATION, fhc);
	uint8_t cr[4096]{};
	size_t crc = 0;
	ASSERT_EQ(cli.write_read_tid(801, cw.data(), cw.size(), cr, sizeof(cr),
				     nullptr, &crc),
		  0);
	auto ccmds = parse_br(cr, crc);
	ASSERT_TRUE(!ccmds.empty() && ccmds[0].code == MINDER_BR_FROZEN_BINDER);
	ASSERT_EQ(ccmds[0].fz.cookie, 0xF001ULL);
	ASSERT_EQ(ccmds[0].fz.is_frozen, 0U);

	/* Complete initial freeze notification */
	CmdBuf cwdone;
	cwdone.push_cmd(MINDER_BC_FREEZE_NOTIFICATION_DONE,
			static_cast<minder_uintptr_t>(0xF001ULL));
	ASSERT_EQ(cli.write_read_tid(801, cwdone.data(), cwdone.size(),
				     nullptr, 0),
		  0);

	/* Freeze process 800 */
	struct minder_freeze_info fi{};
	fi.pid = 800;
	fi.enable = 1;
	fi.timeout_ms = 50;
	ASSERT_EQ(cli.ioctl_tid(801, MINDER_OP_FREEZE, MINDER_LINUX_IOCTL_FREEZE,
				&fi, sizeof(fi)),
		  0);

	/* Client receives BR_FROZEN_BINDER (is_frozen = 1) */
	crc = 0;
	ASSERT_EQ(cli.write_read_tid(801, nullptr, 0, cr, sizeof(cr), nullptr,
				     &crc),
		  0);
	ccmds = parse_br(cr, crc);
	ASSERT_EQ(ccmds[0].code, static_cast<uint32_t>(MINDER_BR_FROZEN_BINDER));
	ASSERT_EQ(ccmds[0].fz.is_frozen, 1U);
	ASSERT_EQ(cli.write_read_tid(801, cwdone.data(), cwdone.size(),
				     nullptr, 0),
		  0);

	/* Sync txn to frozen process gets BR_FROZEN_REPLY */
	uint32_t dummy_data = 1;
	struct minder_transaction_data sync_tr{};
	sync_tr.target.handle = 0;
	sync_tr.code = 1;
	sync_tr.data_size = sizeof(dummy_data);
	sync_tr.data.ptr.buffer = reinterpret_cast<minder_uintptr_t>(&dummy_data);
	CmdBuf wsync;
	wsync.push_cmd(MINDER_BC_TRANSACTION, sync_tr);
	crc = 0;
	ASSERT_EQ(cli.write_read_tid(801, wsync.data(), wsync.size(), cr,
				     sizeof(cr), nullptr, &crc),
		  0);
	ASSERT_EQ(parse_br(cr, crc)[0].code, static_cast<uint32_t>(MINDER_BR_FROZEN_REPLY));

	/*
	 * Oneway head-of-line ow0 goes to proc->work; ow1 queues in node->oneway_todo
	 * and ow2 (TF_UPDATE_TXN) supersedes ow1 while frozen!
	 */
	uint32_t ow_v0 = 1000, ow_v1 = 1111, ow_v2 = 2222;
	struct minder_transaction_data ow0{}, ow1{}, ow2{};
	ow0.target.handle = 0;
	ow0.code = 98;
	ow0.flags = MINDER_TF_ONE_WAY;
	ow0.data_size = sizeof(ow_v0);
	ow0.data.ptr.buffer = reinterpret_cast<minder_uintptr_t>(&ow_v0);

	ow1.target.handle = 0;
	ow1.code = 99;
	ow1.flags = MINDER_TF_ONE_WAY | MINDER_TF_UPDATE_TXN;
	ow1.data_size = sizeof(ow_v1);
	ow1.data.ptr.buffer = reinterpret_cast<minder_uintptr_t>(&ow_v1);

	ow2 = ow1;
	ow2.data.ptr.buffer = reinterpret_cast<minder_uintptr_t>(&ow_v2);

	CmdBuf wow0;
	wow0.push_cmd(MINDER_BC_TRANSACTION, ow0);
	crc = 0;
	ASSERT_EQ(cli.write_read_tid(801, wow0.data(), wow0.size(), cr, sizeof(cr),
				     nullptr, &crc),
		  0);
	ccmds = parse_br(cr, crc);
	ASSERT_EQ(ccmds.size(), 1U);
	ASSERT_EQ(ccmds[0].code, static_cast<uint32_t>(MINDER_BR_TRANSACTION_PENDING_FROZEN));

	CmdBuf wow1;
	wow1.push_cmd(MINDER_BC_TRANSACTION, ow1);
	crc = 0;
	ASSERT_EQ(cli.write_read_tid(801, wow1.data(), wow1.size(), cr, sizeof(cr),
				     nullptr, &crc),
		  0);
	ccmds = parse_br(cr, crc);
	ASSERT_EQ(ccmds.size(), 1U);
	ASSERT_EQ(ccmds[0].code, static_cast<uint32_t>(MINDER_BR_TRANSACTION_PENDING_FROZEN));

	CmdBuf wow2;
	wow2.push_cmd(MINDER_BC_TRANSACTION, ow2);
	crc = 0;
	ASSERT_EQ(cli.write_read_tid(801, wow2.data(), wow2.size(), cr, sizeof(cr),
				     nullptr, &crc),
		  0);
	ccmds = parse_br(cr, crc);
	ASSERT_EQ(ccmds.size(), 1U);
	ASSERT_EQ(ccmds[0].code, static_cast<uint32_t>(MINDER_BR_TRANSACTION_PENDING_FROZEN));

	/* Check GET_FROZEN_INFO reflects both sync_recv and async_recv */
	struct minder_frozen_status_info fsi{};
	fsi.pid = 800;
	ASSERT_EQ(cli.ioctl_tid(801, MINDER_OP_GET_FROZEN_INFO,
				MINDER_LINUX_IOCTL_GET_FROZEN_INFO, &fsi,
				sizeof(fsi)),
		  0);
	ASSERT_TRUE((fsi.sync_recv & 1U) != 0);
	ASSERT_TRUE((fsi.async_recv & 1U) != 0);

	/* Unfreeze 800 -> srv receives ow0 (1000), frees it, then receives ONLY ow2 (2222)! */
	fi.enable = 0;
	ASSERT_EQ(cli.ioctl_tid(801, MINDER_OP_FREEZE, MINDER_LINUX_IOCTL_FREEZE,
				&fi, sizeof(fi)),
		  0);

	uint8_t sr[4096]{};
	size_t src = 0;
	ASSERT_EQ(srv.write_read_tid(800, nullptr, 0, sr, sizeof(sr), nullptr,
				     &src),
		  0);
	auto scmds = parse_br(sr, src);
	ASSERT_EQ(scmds.size(), 1U);
	ASSERT_EQ(scmds[0].code, static_cast<uint32_t>(MINDER_BR_TRANSACTION));
	ASSERT_EQ(*reinterpret_cast<const uint32_t *>(
			  scmds[0].tr.transaction_data.data.ptr.buffer),
		  1000U);

	CmdBuf swf0;
	swf0.push_cmd(MINDER_BC_FREE_BUFFER,
		      static_cast<minder_uintptr_t>(
			      scmds[0].tr.transaction_data.data.ptr.buffer));
	src = 0;
	ASSERT_EQ(srv.write_read_tid(800, swf0.data(), swf0.size(), sr,
				     sizeof(sr), nullptr, &src),
		  0);
	scmds = parse_br(sr, src);
	ASSERT_EQ(scmds.size(), 1U);
	ASSERT_EQ(scmds[0].code, static_cast<uint32_t>(MINDER_BR_TRANSACTION));
	ASSERT_EQ(*reinterpret_cast<const uint32_t *>(
			  scmds[0].tr.transaction_data.data.ptr.buffer),
		  2222U);
	CmdBuf swf2;
	swf2.push_cmd(MINDER_BC_FREE_BUFFER,
		      static_cast<minder_uintptr_t>(
			      scmds[0].tr.transaction_data.data.ptr.buffer));
	ASSERT_EQ(srv.write_read_tid(800, swf2.data(), swf2.size(), nullptr, 0), 0);

	/* Clear freeze notification while idle + test BR_CLEAR_FREEZE_NOTIFICATION_DONE */
	/* First drain unfreeze notification on cli */
	crc = 0;
	ASSERT_EQ(cli.write_read_tid(801, nullptr, 0, cr, sizeof(cr), nullptr,
				     &crc),
		  0);
	ccmds = parse_br(cr, crc);
	ASSERT_EQ(ccmds[0].code, static_cast<uint32_t>(MINDER_BR_FROZEN_BINDER));
	ASSERT_EQ(ccmds[0].fz.is_frozen, 0U);

	CmdBuf wclear;
	wclear.push_cmd(MINDER_BC_FREEZE_NOTIFICATION_DONE,
			static_cast<minder_uintptr_t>(0xF001ULL));
	wclear.push_cmd(MINDER_BC_CLEAR_FREEZE_NOTIFICATION, fhc);
	crc = 0;
	ASSERT_EQ(cli.write_read_tid(801, wclear.data(), wclear.size(), cr,
				     sizeof(cr), nullptr, &crc),
		  0);
	ccmds = parse_br(cr, crc);
	ASSERT_EQ(ccmds[0].code, static_cast<uint32_t>(MINDER_BR_CLEAR_FREEZE_NOTIFICATION_DONE));
	ASSERT_EQ(ccmds[0].uptr, 0xF001ULL);

	/* Duplicate-cookie re-registration state machine */
	CmdBuf wdup;
	wdup.push_cmd(MINDER_BC_REQUEST_FREEZE_NOTIFICATION, fhc);
	wdup.push_cmd(MINDER_BC_CLEAR_FREEZE_NOTIFICATION, fhc);
	wdup.push_cmd(MINDER_BC_REQUEST_FREEZE_NOTIFICATION, fhc); /* same node & cookie during clearing */
	crc = 0;
	ASSERT_EQ(cli.write_read_tid(801, wdup.data(), wdup.size(), cr,
				     sizeof(cr), nullptr, &crc),
		  0);
	ccmds = parse_br(cr, crc);
	ASSERT_TRUE(!ccmds.empty());

	srv.close();
	cli.close();
	minder_context_destroy(ctx);
	minder_core_exit();
	return true;
}

/* -------------------------------------------------------------------------
 * Group 10: Death Notifications & Thread Exit Transaction Unwind
 * ------------------------------------------------------------------------- */
bool test_death_notifications_and_thread_unwind()
{
	TestHarness::reset();
	ASSERT_EQ(minder_core_init(), 0);
	minder_context_t *ctx = minder_context_create("binder");

	ClientHandle srv, cli;
	ASSERT_TRUE(srv.open_and_mmap(ctx, 900, 1000));
	ASSERT_TRUE(cli.open_and_mmap(ctx, 901, 1000));
	ASSERT_EQ(srv.ioctl_tid(900, MINDER_OP_SET_CONTEXT_MGR,
				MINDER_LINUX_IOCTL_SET_CONTEXT_MGR, nullptr, 0),
		  0);
	ASSERT_EQ(srv.enter_looper(950), 0);
	ASSERT_EQ(cli.enter_looper(901), 0);

	/* Client registers death notification on handle 0, then closes srv -> BR_DEAD_BINDER */
	struct minder_handle_cookie dhc{};
	dhc.handle = 0;
	dhc.cookie = 0xD1EDULL;
	CmdBuf wc;
	wc.push_cmd(MINDER_BC_ACQUIRE, static_cast<uint32_t>(0));
	wc.push_cmd(MINDER_BC_REQUEST_DEATH_NOTIFICATION, dhc);
	ASSERT_EQ(cli.write_read_tid(901, wc.data(), wc.size(), nullptr, 0), 0);

	/* Start a sync transaction to srv on thread 902, srv thread receives it then calls THREAD_EXIT */
	std::atomic<bool> cli_saw_dead_reply{false};
	std::thread cli_sync([&]() {
		uint32_t d = 7;
		struct minder_transaction_data tr{};
		tr.target.handle = 0;
		tr.code = 1;
		tr.data_size = sizeof(d);
		tr.data.ptr.buffer = reinterpret_cast<minder_uintptr_t>(&d);
		CmdBuf w;
		w.push_cmd(MINDER_BC_TRANSACTION, tr);
		uint8_t rb[4096]{};
		size_t rc = 0;
		if (cli.write_read_tid(902, w.data(), w.size(), rb, sizeof(rb),
				       nullptr, &rc) != 0)
			return;
		for (auto &c : parse_br(rb, rc)) {
			if (c.code == MINDER_BR_DEAD_REPLY) {
				cli_saw_dead_reply.store(true);
				return;
			}
		}
		size_t rc2 = 0;
		if (cli.write_read_tid(902, nullptr, 0, rb, sizeof(rb),
				       nullptr, &rc2) == 0) {
			for (auto &c : parse_br(rb, rc2)) {
				if (c.code == MINDER_BR_DEAD_REPLY)
					cli_saw_dead_reply.store(true);
			}
		}
	});

	/* Wait briefly until server receives transaction on thread 950 */
	uint8_t srb[4096]{};
	size_t src = 0;
	ASSERT_EQ(srv.write_read_tid(950, nullptr, 0, srb, sizeof(srb),
				     nullptr, &src),
		  0);
	ASSERT_EQ(parse_br(srb, src)[0].code, static_cast<uint32_t>(MINDER_BR_TRANSACTION));

	/* Thread 950 exits without replying -> client thread 902 receives BR_DEAD_REPLY! */
	ASSERT_EQ(srv.ioctl_tid(950, MINDER_OP_THREAD_EXIT,
				MINDER_LINUX_IOCTL_THREAD_EXIT, nullptr, 0),
		  0);
	cli_sync.join();
	ASSERT_TRUE(cli_saw_dead_reply.load());

	/* Now kill srv completely -> cli receives BR_DEAD_BINDER, sends BC_DEAD_BINDER_DONE */
	srv.close();
	uint8_t cr[4096]{};
	size_t crc = 0;
	ASSERT_EQ(cli.write_read_tid(901, nullptr, 0, cr, sizeof(cr), nullptr,
				     &crc),
		  0);
	auto ccmds = parse_br(cr, crc);
	ASSERT_EQ(ccmds[0].code, static_cast<uint32_t>(MINDER_BR_DEAD_BINDER));
	ASSERT_EQ(ccmds[0].uptr, 0xD1EDULL);

	CmdBuf wdone;
	wdone.push_cmd(MINDER_BC_DEAD_BINDER_DONE,
		       static_cast<minder_uintptr_t>(0xD1EDULL));
	ASSERT_EQ(cli.write_read_tid(901, wdone.data(), wdone.size(),
				     nullptr, 0),
		  0);

	cli.close();
	minder_context_destroy(ctx);
	minder_core_exit();
	return true;
}

/* -------------------------------------------------------------------------
 * Group 11: Extended Error, Shrinker Reclaim & Debug/Trace Verification
 * ------------------------------------------------------------------------- */
bool test_extended_error_shrinker_and_debug()
{
	TestHarness::reset();
	TestHarness::clear_trace_events();
	ASSERT_EQ(minder_core_init(), 0);
	minder_context_t *ctx = minder_context_create("binder");

	ClientHandle srv, cli;
	ASSERT_TRUE(srv.open_and_mmap(ctx, 1100, 1000));
	ASSERT_TRUE(cli.open_and_mmap(ctx, 1101, 1000));
	ASSERT_EQ(srv.ioctl_tid(1100, MINDER_OP_SET_CONTEXT_MGR,
				MINDER_LINUX_IOCTL_SET_CONTEXT_MGR, nullptr, 0),
		  0);
	ASSERT_EQ(srv.enter_looper(1100), 0);

	/* Oneway txn with bad target handle 999 records extended error */
	uint32_t dummy = 0;
	struct minder_transaction_data bad_tr{};
	bad_tr.target.handle = 999;
	bad_tr.code = 1;
	bad_tr.flags = MINDER_TF_ONE_WAY;
	bad_tr.data_size = sizeof(dummy);
	bad_tr.data.ptr.buffer = reinterpret_cast<minder_uintptr_t>(&dummy);

	CmdBuf cw;
	cw.push_cmd(MINDER_BC_TRANSACTION, bad_tr);
	uint8_t cr[4096]{};
	size_t crc = 0;
	ASSERT_EQ(cli.write_read_tid(1101, cw.data(), cw.size(), cr, sizeof(cr),
				     nullptr, &crc),
		  0);
	ASSERT_EQ(parse_br(cr, crc)[0].code, static_cast<uint32_t>(MINDER_BR_FAILED_REPLY));

	struct minder_extended_error ee{};
	ASSERT_EQ(cli.ioctl_tid(1101, MINDER_OP_GET_EXTENDED_ERROR,
				MINDER_LINUX_IOCTL_GET_EXTENDED_ERROR, &ee,
				sizeof(ee)),
		  0);
	ASSERT_EQ(ee.command, static_cast<uint32_t>(MINDER_BR_FAILED_REPLY));
	ASSERT_TRUE(ee.param < 0);

	/* Test shrinker reclaim and transparent re-faulting */
	uint8_t large_pay[8192];
	std::memset(large_pay, 0x5A, sizeof(large_pay));
	struct minder_transaction_data tr_ok{};
	tr_ok.target.handle = 0;
	tr_ok.code = 3;
	tr_ok.flags = MINDER_TF_ONE_WAY;
	tr_ok.data_size = sizeof(large_pay);
	tr_ok.data.ptr.buffer = reinterpret_cast<minder_uintptr_t>(large_pay);
	CmdBuf cw2;
	cw2.push_cmd(MINDER_BC_TRANSACTION, tr_ok);
	crc = 0;
	ASSERT_EQ(cli.write_read_tid(1101, cw2.data(), cw2.size(), cr,
				     sizeof(cr), nullptr, &crc),
		  0);
	ASSERT_TRUE(TestHarness::total_resident_pages() >= 2U);

	uint8_t sr[4096]{};
	size_t src = 0;
	ASSERT_EQ(srv.write_read_tid(1100, nullptr, 0, sr, sizeof(sr), nullptr,
				     &src),
		  0);
	uint64_t rbuf = parse_br(sr, src)[0].tr.transaction_data.data.ptr.buffer;
	CmdBuf wfree;
	wfree.push_cmd(MINDER_BC_FREE_BUFFER, static_cast<minder_uintptr_t>(rbuf));
	ASSERT_EQ(srv.write_read_tid(1100, wfree.data(), wfree.size(), nullptr, 0), 0);

	/* Shrinker reclaims unused pages! */
	size_t reclaimed = TestHarness::simulate_shrinker_reclaim();
	ASSERT_TRUE(reclaimed >= 2U);
	ASSERT_EQ(TestHarness::total_resident_pages(), 0U);

	/* Subsequent transaction allocates & works cleanly */
	cw2 = CmdBuf{};
	cw2.push_cmd(MINDER_BC_TRANSACTION, tr_ok);
	ASSERT_EQ(cli.write_read_tid(1101, cw2.data(), cw2.size(), cr,
				     sizeof(cr), nullptr, &crc),
		  0);
	ASSERT_TRUE(TestHarness::total_resident_pages() >= 2U);

	/* Debug show helpers + trace events */
	std::string dbg_stats, dbg_state, dbg_txns, dbg_proc;
	ASSERT_EQ(minder_debug_show_stats(&dbg_stats), 0);
	ASSERT_EQ(minder_debug_show_state(&dbg_state), 0);
	ASSERT_EQ(minder_debug_show_transactions(&dbg_txns), 0);
	ASSERT_EQ(minder_debug_show_proc(&dbg_proc, 1100), 0);
	ASSERT_TRUE(dbg_stats.find("binder stats:") != std::string::npos);
	ASSERT_TRUE(dbg_state.find("proc 1100") != std::string::npos);
	ASSERT_TRUE(dbg_proc.find("proc 1100") != std::string::npos);
	ASSERT_TRUE(!TestHarness::trace_events().empty());

	srv.close();
	cli.close();
	minder_context_destroy(ctx);
	minder_core_exit();
	return true;
}

} /* namespace */

int main()
{
	std::printf("Running Minder Binder IPC C++17 Test Suite...\n");
	RUN_TEST(test_uapi_abi);
	RUN_TEST(test_range_allocator);
	RUN_TEST(test_context_manager_and_basic_ioctls);
	RUN_TEST(test_sync_transactions_and_nested_callback);
	RUN_TEST(test_refcounting_and_node_wrapper);
	RUN_TEST(test_scatter_gather_and_fd_passing);
	RUN_TEST(test_security_context);
	RUN_TEST(test_oneway_spam_and_netlink);
	RUN_TEST(test_freezing_update_txn_and_freeze_notifications);
	RUN_TEST(test_death_notifications_and_thread_unwind);
	RUN_TEST(test_extended_error_shrinker_and_debug);

	std::printf("\nSummary: %d/%d tests passed.\n",
		    g_tests_run - g_tests_failed, g_tests_run);
	return g_tests_failed == 0 ? 0 : 1;
}
