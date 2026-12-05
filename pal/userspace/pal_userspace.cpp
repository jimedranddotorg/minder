// SPDX-License-Identifier: (GPL-2.0-only OR BSD-3-Clause)
/*
 * Minder Binder IPC - Host Userspace Test PAL Implementation
 */

#include "pal_userspace.hpp"

#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <sys/mman.h>
#include <thread>
#include <unordered_map>
#include <unordered_set>

/* -------------------------------------------------------------------------
 * Opaque PAL Struct Definitions
 * ------------------------------------------------------------------------- */
struct minder_pal_spinlock {
	std::mutex m;
};

struct minder_pal_mutex {
	std::mutex m;
};

struct minder_pal_condvar {
	std::mutex waiters_m;
	std::condition_variable cv;
	uint64_t seq = 0;
};

struct minder_pal_poll {
	std::atomic<uint64_t> notify_count{0};
};

struct minder_pal_work {
	minder_pal_work_fn_t fn = nullptr;
	void *ctx = nullptr;
};

struct minder_pal_task {
	int32_t pid = 0;
	int32_t tgid = 0;
	std::atomic<int> refs{1};
};

struct minder_pal_cred {
	uint32_t euid = 1000;
	std::string secctx;
	std::atomic<int> refs{1};
};

struct minder_pal_file {
	std::string label;
	std::atomic<int> refs{1};
};

struct PageSlot {
	bool resident = false;
	uint32_t use_count = 0;
};

struct minder_pal_page_range {
	std::mutex lock;
	uint8_t *base = nullptr;
	size_t size = 0;
	size_t num_pages = 0;
	std::vector<PageSlot> pages;
};

namespace {

constexpr size_t kPageSize = 4096;

struct ThreadIdentity {
	int32_t tgid = 1000;
	int32_t tid = 1000;
	uint32_t euid = 1000;
	std::string secctx = "u:r:untrusted_app:s0";
};

thread_local ThreadIdentity tls_id;

struct FdSlot {
	bool reserved = false;
	minder_pal_file *file = nullptr;
};

struct GlobalState {
	std::mutex fd_m;
	std::unordered_map<int32_t, std::unordered_map<uint32_t, FdSlot>> fd_tables;
	std::unordered_map<int32_t, uint32_t> next_fd;
	std::vector<std::pair<int32_t, uint32_t>> deferred_closed;

	std::mutex sig_m;
	std::unordered_set<int32_t> pending_signals;
	std::unordered_map<int32_t, minder_pal_condvar *> active_waiters;

	std::mutex lsm_m;
	minder::testing::LsmPolicy lsm;
	uint64_t fault_addr = 0;

	std::mutex nl_m;
	bool nl_listeners = true;
	std::vector<minder::testing::RecordedNlReport> nl_reports;

	std::mutex trace_m;
	std::vector<minder::testing::TraceEvent> trace_events;

	std::mutex pr_m;
	std::unordered_set<minder_pal_page_range *> page_ranges;

	std::mutex work_m;
	std::condition_variable work_cv;
	std::condition_variable work_done_cv;
	std::deque<std::pair<minder_pal_work_fn_t, void *>> work_queue;
	size_t active_workers = 0;
	bool stop_worker = false;
	std::thread worker_thread;
	bool worker_started = false;

	~GlobalState()
	{
		{
			std::lock_guard<std::mutex> lk(work_m);
			if (!worker_started)
				return;
			stop_worker = true;
		}
		work_cv.notify_all();
		if (worker_thread.joinable())
			worker_thread.join();
	}
};

GlobalState &gs()
{
	static GlobalState instance;
	return instance;
}

void ensure_worker_started()
{
	auto &g = gs();
	std::lock_guard<std::mutex> lk(g.work_m);
	if (!g.worker_started) {
		g.worker_started = true;
		g.stop_worker = false;
		g.worker_thread = std::thread([]() {
			auto &st = gs();
			for (;;) {
				std::pair<minder_pal_work_fn_t, void *> job;
				{
					std::unique_lock<std::mutex> ul(st.work_m);
					st.work_cv.wait(ul, [&]() {
						return st.stop_worker || !st.work_queue.empty();
					});
					if (st.stop_worker && st.work_queue.empty())
						return;
					job = st.work_queue.front();
					st.work_queue.pop_front();
					st.active_workers++;
				}
				job.first(job.second);
				{
					std::lock_guard<std::mutex> lk2(st.work_m);
					st.active_workers--;
					if (st.work_queue.empty() && st.active_workers == 0)
						st.work_done_cv.notify_all();
				}
			}
		});
	}
}

bool take_pending_signal(int32_t tid)
{
	auto &g = gs();
	std::lock_guard<std::mutex> lk(g.sig_m);
	auto it = g.pending_signals.find(tid);
	if (it != g.pending_signals.end()) {
		g.pending_signals.erase(it);
		return true;
	}
	return false;
}

bool has_pending_signal_locked(int32_t tid)
{
	return gs().pending_signals.count(tid) != 0;
}

uint32_t alloc_fd_slot_locked(GlobalState &g, int32_t tgid)
{
	uint32_t &nxt = g.next_fd[tgid];
	if (nxt < 10)
		nxt = 10;
	auto &tbl = g.fd_tables[tgid];
	while (tbl.count(nxt))
		++nxt;
	return nxt++;
}

} /* namespace */

/* -------------------------------------------------------------------------
 * TestHarness Implementation
 * ------------------------------------------------------------------------- */
namespace minder {
namespace testing {

void TestHarness::reset()
{
	flush_deferred_work();
	auto &g = gs();
	{
		std::lock_guard<std::mutex> lk(g.fd_m);
		for (auto &proc_kv : g.fd_tables) {
			for (auto &fd_kv : proc_kv.second) {
				if (fd_kv.second.file)
					minder_pal_fput(fd_kv.second.file);
			}
		}
		g.fd_tables.clear();
		g.next_fd.clear();
		g.deferred_closed.clear();
	}
	{
		std::lock_guard<std::mutex> lk(g.sig_m);
		g.pending_signals.clear();
	}
	{
		std::lock_guard<std::mutex> lk(g.lsm_m);
		g.lsm = LsmPolicy{};
		g.fault_addr = 0;
	}
	{
		std::lock_guard<std::mutex> lk(g.nl_m);
		g.nl_listeners = true;
		g.nl_reports.clear();
	}
	{
		std::lock_guard<std::mutex> lk(g.trace_m);
		g.trace_events.clear();
	}
	tls_id = ThreadIdentity{};
}

void TestHarness::set_identity(int32_t tgid, int32_t tid,
			       uint32_t euid, const char *secctx)
{
	tls_id.tgid = tgid;
	tls_id.tid = tid;
	tls_id.euid = euid;
	tls_id.secctx = secctx ? secctx : "";
}

int32_t TestHarness::current_tgid() { return tls_id.tgid; }
int32_t TestHarness::current_tid() { return tls_id.tid; }
uint32_t TestHarness::current_euid() { return tls_id.euid; }

TestHarness::ScopedIdentity::ScopedIdentity(
	int32_t tgid, int32_t tid, uint32_t euid, const char *secctx)
	: prev_tgid_(tls_id.tgid),
	  prev_tid_(tls_id.tid),
	  prev_euid_(tls_id.euid),
	  prev_secctx_(tls_id.secctx)
{
	set_identity(tgid, tid, euid, secctx);
}

TestHarness::ScopedIdentity::~ScopedIdentity()
{
	tls_id.tgid = prev_tgid_;
	tls_id.tid = prev_tid_;
	tls_id.euid = prev_euid_;
	tls_id.secctx = std::move(prev_secctx_);
}

uint32_t TestHarness::create_test_fd(int32_t tgid, const std::string &tag)
{
	auto &g = gs();
	auto *f = new minder_pal_file();
	f->label = tag;
	f->refs.store(1, std::memory_order_relaxed);

	std::lock_guard<std::mutex> lk(g.fd_m);
	uint32_t fd = alloc_fd_slot_locked(g, tgid);
	g.fd_tables[tgid][fd] = FdSlot{false, f};
	return fd;
}

bool TestHarness::has_fd(int32_t tgid, uint32_t fd)
{
	auto &g = gs();
	std::lock_guard<std::mutex> lk(g.fd_m);
	auto it = g.fd_tables.find(tgid);
	if (it == g.fd_tables.end())
		return false;
	auto it2 = it->second.find(fd);
	return it2 != it->second.end() && it2->second.file != nullptr;
}

std::string TestHarness::fd_tag(int32_t tgid, uint32_t fd)
{
	auto &g = gs();
	std::lock_guard<std::mutex> lk(g.fd_m);
	auto it = g.fd_tables.find(tgid);
	if (it == g.fd_tables.end())
		return "";
	auto it2 = it->second.find(fd);
	if (it2 == it->second.end() || !it2->second.file)
		return "";
	return it2->second.file->label;
}

void TestHarness::close_fd(int32_t tgid, uint32_t fd)
{
	minder_pal_file *to_put = nullptr;
	{
		auto &g = gs();
		std::lock_guard<std::mutex> lk(g.fd_m);
		auto it = g.fd_tables.find(tgid);
		if (it != g.fd_tables.end()) {
			auto it2 = it->second.find(fd);
			if (it2 != it->second.end()) {
				to_put = it2->second.file;
				it->second.erase(it2);
			}
		}
	}
	if (to_put)
		minder_pal_fput(to_put);
}

std::vector<std::pair<int32_t, uint32_t>> TestHarness::deferred_closed_fds()
{
	auto &g = gs();
	std::lock_guard<std::mutex> lk(g.fd_m);
	return g.deferred_closed;
}

void TestHarness::clear_deferred_closed_fds()
{
	auto &g = gs();
	std::lock_guard<std::mutex> lk(g.fd_m);
	g.deferred_closed.clear();
}

void TestHarness::inject_signal(int32_t tid)
{
	minder_pal_condvar *cv = nullptr;
	{
		auto &g = gs();
		std::lock_guard<std::mutex> lk(g.sig_m);
		g.pending_signals.insert(tid);
		auto it = g.active_waiters.find(tid);
		if (it != g.active_waiters.end())
			cv = it->second;
	}
	if (cv) {
		std::lock_guard<std::mutex> wlk(cv->waiters_m);
		cv->cv.notify_all();
	}
}

void TestHarness::clear_signal(int32_t tid)
{
	auto &g = gs();
	std::lock_guard<std::mutex> lk(g.sig_m);
	g.pending_signals.erase(tid);
}

void TestHarness::flush_deferred_work()
{
	auto &g = gs();
	std::unique_lock<std::mutex> ul(g.work_m);
	g.work_done_cv.wait(ul, [&]() {
		return g.work_queue.empty() && g.active_workers == 0;
	});
}

size_t TestHarness::simulate_shrinker_reclaim()
{
	auto &g = gs();
	std::vector<minder_pal_page_range *> snapshot;
	{
		std::lock_guard<std::mutex> lk(g.pr_m);
		snapshot.assign(g.page_ranges.begin(), g.page_ranges.end());
	}
	size_t reclaimed = 0;
	for (auto *pr : snapshot) {
		std::lock_guard<std::mutex> lk(pr->lock);
		for (size_t i = 0; i < pr->num_pages; ++i) {
			if (pr->pages[i].resident && pr->pages[i].use_count == 0) {
				pr->pages[i].resident = false;
				std::memset(pr->base + i * kPageSize, 0, kPageSize);
				++reclaimed;
			}
		}
	}
	return reclaimed;
}

size_t TestHarness::total_resident_pages()
{
	auto &g = gs();
	std::lock_guard<std::mutex> lk(g.pr_m);
	size_t cnt = 0;
	for (auto *pr : g.page_ranges) {
		std::lock_guard<std::mutex> lk2(pr->lock);
		for (const auto &p : pr->pages)
			if (p.resident)
				++cnt;
	}
	return cnt;
}

size_t TestHarness::total_in_use_pages()
{
	auto &g = gs();
	std::lock_guard<std::mutex> lk(g.pr_m);
	size_t cnt = 0;
	for (auto *pr : g.page_ranges) {
		std::lock_guard<std::mutex> lk2(pr->lock);
		for (const auto &p : pr->pages)
			if (p.use_count > 0)
				++cnt;
	}
	return cnt;
}

void TestHarness::set_lsm_policy(const LsmPolicy &policy)
{
	auto &g = gs();
	std::lock_guard<std::mutex> lk(g.lsm_m);
	g.lsm = policy;
}

void TestHarness::set_fault_addr(uint64_t bad_addr)
{
	auto &g = gs();
	std::lock_guard<std::mutex> lk(g.lsm_m);
	g.fault_addr = bad_addr;
}

void TestHarness::set_netlink_listeners(bool active)
{
	auto &g = gs();
	std::lock_guard<std::mutex> lk(g.nl_m);
	g.nl_listeners = active;
}

std::vector<RecordedNlReport> TestHarness::netlink_reports()
{
	auto &g = gs();
	std::lock_guard<std::mutex> lk(g.nl_m);
	return g.nl_reports;
}

void TestHarness::clear_netlink_reports()
{
	auto &g = gs();
	std::lock_guard<std::mutex> lk(g.nl_m);
	g.nl_reports.clear();
}

std::vector<TraceEvent> TestHarness::trace_events()
{
	auto &g = gs();
	std::lock_guard<std::mutex> lk(g.trace_m);
	return g.trace_events;
}

void TestHarness::clear_trace_events()
{
	auto &g = gs();
	std::lock_guard<std::mutex> lk(g.trace_m);
	g.trace_events.clear();
}

} /* namespace testing */
} /* namespace minder */

/* -------------------------------------------------------------------------
 * Extern "C" PAL Implementation
 * ------------------------------------------------------------------------- */
extern "C" {

void *minder_pal_alloc(size_t size, uint32_t flags)
{
	size_t sz = size ? size : 1;
	if (flags & MINDER_ALLOC_ZERO)
		return std::calloc(1, sz);
	return std::malloc(sz);
}

void minder_pal_free(void *ptr)
{
	std::free(ptr);
}

minder_pal_spinlock_t *minder_pal_spinlock_create(void)
{
	return new (std::nothrow) minder_pal_spinlock();
}

void minder_pal_spinlock_destroy(minder_pal_spinlock_t *lock)
{
	delete lock;
}

void minder_pal_spinlock_lock(minder_pal_spinlock_t *lock)
{
	lock->m.lock();
}

void minder_pal_spinlock_unlock(minder_pal_spinlock_t *lock)
{
	lock->m.unlock();
}

minder_pal_mutex_t *minder_pal_mutex_create(void)
{
	return new (std::nothrow) minder_pal_mutex();
}

void minder_pal_mutex_destroy(minder_pal_mutex_t *lock)
{
	delete lock;
}

void minder_pal_mutex_lock(minder_pal_mutex_t *lock)
{
	lock->m.lock();
}

void minder_pal_mutex_unlock(minder_pal_mutex_t *lock)
{
	lock->m.unlock();
}

minder_pal_condvar_t *minder_pal_condvar_create(void)
{
	return new (std::nothrow) minder_pal_condvar();
}

void minder_pal_condvar_destroy(minder_pal_condvar_t *cv)
{
	delete cv;
}

enum minder_wait_result minder_pal_condvar_wait_spin(
	minder_pal_condvar_t *cv,
	minder_pal_spinlock_t *spinlock,
	bool has_timeout,
	uint32_t timeout_ms,
	bool interruptible,
	bool freezable,
	uint32_t *remaining_ms)
{
	(void)freezable;
	int32_t my_tid = tls_id.tid;

	std::unique_lock<std::mutex> ul(cv->waiters_m);
	if (interruptible && take_pending_signal(my_tid)) {
		if (remaining_ms)
			*remaining_ms = timeout_ms;
		return MINDER_WAIT_SIGNAL;
	}

	uint64_t my_seq = cv->seq;
	{
		auto &g = gs();
		std::lock_guard<std::mutex> lk(g.sig_m);
		g.active_waiters[my_tid] = cv;
	}

	spinlock->m.unlock();

	auto start = std::chrono::steady_clock::now();
	bool signaled = false;
	bool timed_out = false;

	if (has_timeout) {
		auto dur = std::chrono::milliseconds(timeout_ms);
		bool ok = cv->cv.wait_for(ul, dur, [&]() {
			if (cv->seq != my_seq)
				return true;
			if (interruptible) {
				auto &g = gs();
				std::lock_guard<std::mutex> lk(g.sig_m);
				if (has_pending_signal_locked(my_tid))
					return true;
			}
			return false;
		});
		if (!ok)
			timed_out = true;
	} else {
		cv->cv.wait(ul, [&]() {
			if (cv->seq != my_seq)
				return true;
			if (interruptible) {
				auto &g = gs();
				std::lock_guard<std::mutex> lk(g.sig_m);
				if (has_pending_signal_locked(my_tid))
					return true;
			}
			return false;
		});
	}

	auto end = std::chrono::steady_clock::now();
	{
		auto &g = gs();
		std::lock_guard<std::mutex> lk(g.sig_m);
		auto it = g.active_waiters.find(my_tid);
		if (it != g.active_waiters.end() && it->second == cv)
			g.active_waiters.erase(it);
		if (interruptible && g.pending_signals.erase(my_tid) > 0)
			signaled = true;
	}

	if (remaining_ms) {
		auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
			end - start).count();
		if (elapsed >= static_cast<long long>(timeout_ms))
			*remaining_ms = 0;
		else
			*remaining_ms = static_cast<uint32_t>(
				timeout_ms - static_cast<uint32_t>(elapsed));
	}

	ul.unlock();
	spinlock->m.lock();

	if (signaled)
		return MINDER_WAIT_SIGNAL;
	if (timed_out)
		return MINDER_WAIT_TIMEOUT;
	return MINDER_WAIT_WOKEN;
}

void minder_pal_condvar_notify_one(minder_pal_condvar_t *cv)
{
	std::lock_guard<std::mutex> lk(cv->waiters_m);
	cv->seq++;
	cv->cv.notify_one();
}

void minder_pal_condvar_notify_sync(minder_pal_condvar_t *cv)
{
	minder_pal_condvar_notify_one(cv);
}

void minder_pal_condvar_notify_all(minder_pal_condvar_t *cv)
{
	std::lock_guard<std::mutex> lk(cv->waiters_m);
	cv->seq++;
	cv->cv.notify_all();
}

minder_pal_poll_t *minder_pal_poll_create(void)
{
	return new (std::nothrow) minder_pal_poll();
}

void minder_pal_poll_destroy(minder_pal_poll_t *poll)
{
	delete poll;
}

void minder_pal_poll_register(minder_pal_poll_t *poll, void *os_file,
			      void *os_poll_table)
{
	(void)poll;
	(void)os_file;
	(void)os_poll_table;
}

void minder_pal_poll_notify(minder_pal_poll_t *poll, bool sync)
{
	(void)sync;
	if (poll)
		poll->notify_count.fetch_add(1, std::memory_order_relaxed);
}

minder_pal_work_t *minder_pal_work_create(minder_pal_work_fn_t fn, void *ctx)
{
	ensure_worker_started();
	auto *w = new (std::nothrow) minder_pal_work();
	if (w) {
		w->fn = fn;
		w->ctx = ctx;
	}
	return w;
}

void minder_pal_work_destroy(minder_pal_work_t *work)
{
	delete work;
}

bool minder_pal_work_schedule(minder_pal_work_t *work)
{
	if (!work || !work->fn)
		return false;
	ensure_worker_started();
	auto &g = gs();
	{
		std::lock_guard<std::mutex> lk(g.work_m);
		g.work_queue.emplace_back(work->fn, work->ctx);
	}
	g.work_cv.notify_one();
	return true;
}

minder_pal_task_t *minder_pal_task_get_current_group_leader(void)
{
	auto *t = new (std::nothrow) minder_pal_task();
	if (t) {
		t->pid = tls_id.tgid;
		t->tgid = tls_id.tgid;
		t->refs.store(1, std::memory_order_relaxed);
	}
	return t;
}

minder_pal_task_t *minder_pal_task_get_current(void)
{
	auto *t = new (std::nothrow) minder_pal_task();
	if (t) {
		t->pid = tls_id.tid;
		t->tgid = tls_id.tgid;
		t->refs.store(1, std::memory_order_relaxed);
	}
	return t;
}

minder_pal_task_t *minder_pal_task_ref(minder_pal_task_t *task)
{
	if (task)
		task->refs.fetch_add(1, std::memory_order_relaxed);
	return task;
}

void minder_pal_task_unref(minder_pal_task_t *task)
{
	if (task && task->refs.fetch_sub(1, std::memory_order_acq_rel) == 1)
		delete task;
}

bool minder_pal_task_eq(const minder_pal_task_t *a, const minder_pal_task_t *b)
{
	if (!a || !b)
		return false;
	return a->pid == b->pid && a->tgid == b->tgid;
}

bool minder_pal_task_is_current_group_leader(const minder_pal_task_t *task)
{
	return task && task->tgid == tls_id.tgid;
}

int32_t minder_pal_task_pid(const minder_pal_task_t *task)
{
	return task ? task->pid : 0;
}

int32_t minder_pal_task_tgid_in_current_ns(const minder_pal_task_t *task)
{
	return task ? task->tgid : 0;
}

int32_t minder_pal_current_pid(void)
{
	return tls_id.tid;
}

int32_t minder_pal_current_tgid(void)
{
	return tls_id.tgid;
}

uint32_t minder_pal_current_euid(void)
{
	return tls_id.euid;
}

uint32_t minder_pal_uid_in_current_ns(uint32_t raw_uid)
{
	return raw_uid;
}

minder_pal_cred_t *minder_pal_cred_from_file(void *os_file)
{
	auto *c = new (std::nothrow) minder_pal_cred();
	if (!c)
		return nullptr;
	if (os_file) {
		auto *fh = static_cast<minder::testing::TestFileHandle *>(os_file);
		c->euid = fh->euid;
		c->secctx = fh->secctx;
	} else {
		c->euid = tls_id.euid;
		c->secctx = tls_id.secctx;
	}
	return c;
}

minder_pal_cred_t *minder_pal_cred_ref(minder_pal_cred_t *cred)
{
	if (cred)
		cred->refs.fetch_add(1, std::memory_order_relaxed);
	return cred;
}

void minder_pal_cred_unref(minder_pal_cred_t *cred)
{
	if (cred && cred->refs.fetch_sub(1, std::memory_order_acq_rel) == 1)
		delete cred;
}

int minder_pal_sec_set_context_mgr(const minder_pal_cred_t *mgr_cred)
{
	(void)mgr_cred;
	auto &g = gs();
	std::lock_guard<std::mutex> lk(g.lsm_m);
	return g.lsm.allow_set_context_mgr ? 0 : -MINDER_EPERM;
}

int minder_pal_sec_transaction(const minder_pal_cred_t *from_cred,
			       const minder_pal_cred_t *to_cred)
{
	auto &g = gs();
	std::lock_guard<std::mutex> lk(g.lsm_m);
	if (g.lsm.custom_txn) {
		return g.lsm.custom_txn(
			from_cred ? from_cred->secctx.c_str() : "",
			to_cred ? to_cred->secctx.c_str() : "");
	}
	return g.lsm.allow_transaction ? 0 : -MINDER_EPERM;
}

int minder_pal_sec_transfer_binder(const minder_pal_cred_t *from_cred,
				   const minder_pal_cred_t *to_cred)
{
	(void)from_cred;
	(void)to_cred;
	auto &g = gs();
	std::lock_guard<std::mutex> lk(g.lsm_m);
	return g.lsm.allow_transfer_binder ? 0 : -MINDER_EPERM;
}

int minder_pal_sec_transfer_file(const minder_pal_cred_t *from_cred,
				 const minder_pal_cred_t *to_cred,
				 minder_pal_file_t *file)
{
	(void)from_cred;
	(void)to_cred;
	(void)file;
	auto &g = gs();
	std::lock_guard<std::mutex> lk(g.lsm_m);
	return g.lsm.allow_transfer_file ? 0 : -MINDER_EPERM;
}

int minder_pal_sec_get_secctx(const minder_pal_cred_t *cred,
			      const char **out_ctx,
			      size_t *out_len,
			      void **out_handle)
{
	if (!cred)
		return -MINDER_EINVAL;
	size_t n = cred->secctx.size() + 1;
	char *buf = static_cast<char *>(std::malloc(n));
	if (!buf)
		return -MINDER_ENOMEM;
	std::memcpy(buf, cred->secctx.c_str(), n);
	*out_ctx = buf;
	*out_len = n;
	*out_handle = buf;
	return 0;
}

void minder_pal_sec_release_secctx(void *handle)
{
	std::free(handle);
}

int minder_pal_copy_from_user(void *dst, uint64_t user_addr, size_t len)
{
	if (len == 0)
		return 0;
	{
		auto &g = gs();
		std::lock_guard<std::mutex> lk(g.lsm_m);
		if (g.fault_addr != 0 &&
		    g.fault_addr >= user_addr &&
		    g.fault_addr < user_addr + len)
			return -MINDER_EFAULT;
	}
	if (!user_addr)
		return -MINDER_EFAULT;
	std::memcpy(dst, reinterpret_cast<const void *>(static_cast<uintptr_t>(user_addr)), len);
	return 0;
}

int minder_pal_copy_to_user(uint64_t user_addr, const void *src, size_t len)
{
	if (len == 0)
		return 0;
	{
		auto &g = gs();
		std::lock_guard<std::mutex> lk(g.lsm_m);
		if (g.fault_addr != 0 &&
		    g.fault_addr >= user_addr &&
		    g.fault_addr < user_addr + len)
			return -MINDER_EFAULT;
	}
	if (!user_addr)
		return -MINDER_EFAULT;
	std::memcpy(reinterpret_cast<void *>(static_cast<uintptr_t>(user_addr)), src, len);
	return 0;
}

minder_pal_file_t *minder_pal_fget(uint32_t fd)
{
	auto &g = gs();
	std::lock_guard<std::mutex> lk(g.fd_m);
	auto it = g.fd_tables.find(tls_id.tgid);
	if (it == g.fd_tables.end())
		return nullptr;
	auto it2 = it->second.find(fd);
	if (it2 == it->second.end() || !it2->second.file)
		return nullptr;
	it2->second.file->refs.fetch_add(1, std::memory_order_relaxed);
	return it2->second.file;
}

void minder_pal_fput(minder_pal_file_t *file)
{
	if (file && file->refs.fetch_sub(1, std::memory_order_acq_rel) == 1)
		delete file;
}

int minder_pal_fd_reserve(uint32_t *out_fd)
{
	auto &g = gs();
	std::lock_guard<std::mutex> lk(g.fd_m);
	uint32_t fd = alloc_fd_slot_locked(g, tls_id.tgid);
	g.fd_tables[tls_id.tgid][fd] = FdSlot{true, nullptr};
	*out_fd = fd;
	return 0;
}

void minder_pal_fd_cancel(uint32_t fd)
{
	auto &g = gs();
	std::lock_guard<std::mutex> lk(g.fd_m);
	auto it = g.fd_tables.find(tls_id.tgid);
	if (it == g.fd_tables.end())
		return;
	auto it2 = it->second.find(fd);
	if (it2 != it->second.end() && it2->second.reserved && !it2->second.file)
		it->second.erase(it2);
}

void minder_pal_fd_install(uint32_t fd, minder_pal_file_t *file)
{
	auto &g = gs();
	std::lock_guard<std::mutex> lk(g.fd_m);
	g.fd_tables[tls_id.tgid][fd] = FdSlot{false, file};
}

int minder_pal_deferred_close_fd(uint32_t fd)
{
	minder_pal_file *to_put = nullptr;
	{
		auto &g = gs();
		std::lock_guard<std::mutex> lk(g.fd_m);
		g.deferred_closed.emplace_back(tls_id.tgid, fd);
		auto it = g.fd_tables.find(tls_id.tgid);
		if (it != g.fd_tables.end()) {
			auto it2 = it->second.find(fd);
			if (it2 != it->second.end()) {
				to_put = it2->second.file;
				it->second.erase(it2);
			}
		}
	}
	if (!to_put)
		return -MINDER_EBADF;
	minder_pal_fput(to_put);
	return 0;
}

bool minder_pal_file_is_nonblock(void *os_file)
{
	if (!os_file)
		return false;
	return static_cast<minder::testing::TestFileHandle *>(os_file)->nonblock;
}

size_t minder_pal_page_size(void)
{
	return kPageSize;
}

minder_pal_page_range_t *minder_pal_page_range_create(void)
{
	auto *pr = new (std::nothrow) minder_pal_page_range();
	if (pr) {
		auto &g = gs();
		std::lock_guard<std::mutex> lk(g.pr_m);
		g.page_ranges.insert(pr);
	}
	return pr;
}

void minder_pal_page_range_destroy(minder_pal_page_range_t *pr)
{
	if (!pr)
		return;
	{
		auto &g = gs();
		std::lock_guard<std::mutex> lk(g.pr_m);
		g.page_ranges.erase(pr);
	}
	if (pr->base) {
		munmap(pr->base, pr->size);
		pr->base = nullptr;
	}
	delete pr;
}

int minder_pal_page_range_register_vma(minder_pal_page_range_t *pr,
				       void *os_vma,
				       uint64_t *out_addr,
				       size_t *out_size)
{
	if (!pr || !os_vma)
		return -MINDER_EINVAL;
	auto *vma = static_cast<minder::testing::TestVma *>(os_vma);
	if (vma->writable || vma->pgoff != 0)
		return -MINDER_EPERM;
	size_t sz = vma->size;
	if (sz == 0 || (sz % kPageSize) != 0)
		return -MINDER_EINVAL;
	if (sz > MINDER_SZ_4M)
		sz = MINDER_SZ_4M;

	std::lock_guard<std::mutex> lk(pr->lock);
	if (pr->base)
		return -MINDER_EBUSY;

	void *mapped = mmap(nullptr, sz, PROT_READ | PROT_WRITE,
			    MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (mapped == MAP_FAILED)
		return -MINDER_ENOMEM;

	pr->base = static_cast<uint8_t *>(mapped);
	pr->size = sz;
	pr->num_pages = sz / kPageSize;
	pr->pages.assign(pr->num_pages, PageSlot{});

	*out_addr = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(mapped));
	*out_size = sz;
	vma->addr = *out_addr;
	vma->size = sz;
	return 0;
}

int minder_pal_page_range_use(minder_pal_page_range_t *pr,
			      size_t start_page,
			      size_t end_page)
{
	if (!pr)
		return -MINDER_EINVAL;
	std::lock_guard<std::mutex> lk(pr->lock);
	if (!pr->base || end_page > pr->num_pages || start_page > end_page)
		return -MINDER_EINVAL;
	for (size_t i = start_page; i < end_page; ++i) {
		if (!pr->pages[i].resident) {
			std::memset(pr->base + i * kPageSize, 0, kPageSize);
			pr->pages[i].resident = true;
		}
		pr->pages[i].use_count++;
	}
	return 0;
}

void minder_pal_page_range_stop_using(minder_pal_page_range_t *pr,
				      size_t start_page,
				      size_t end_page)
{
	if (!pr)
		return;
	std::lock_guard<std::mutex> lk(pr->lock);
	if (!pr->base || end_page > pr->num_pages || start_page > end_page)
		return;
	for (size_t i = start_page; i < end_page; ++i) {
		if (pr->pages[i].use_count > 0)
			pr->pages[i].use_count--;
	}
}

int minder_pal_page_range_copy_from_user(minder_pal_page_range_t *pr,
					 size_t offset,
					 uint64_t user_addr,
					 size_t len)
{
	if (len == 0)
		return 0;
	if (!pr)
		return -MINDER_EINVAL;
	std::lock_guard<std::mutex> lk(pr->lock);
	if (!pr->base || offset + len > pr->size)
		return -MINDER_EFAULT;
	return minder_pal_copy_from_user(pr->base + offset, user_addr, len);
}

int minder_pal_page_range_read(minder_pal_page_range_t *pr,
			       size_t offset,
			       void *dst,
			       size_t len)
{
	if (len == 0)
		return 0;
	if (!pr)
		return -MINDER_EINVAL;
	std::lock_guard<std::mutex> lk(pr->lock);
	if (!pr->base || offset + len > pr->size)
		return -MINDER_EFAULT;
	std::memcpy(dst, pr->base + offset, len);
	return 0;
}

int minder_pal_page_range_write(minder_pal_page_range_t *pr,
				size_t offset,
				const void *src,
				size_t len)
{
	if (len == 0)
		return 0;
	if (!pr)
		return -MINDER_EINVAL;
	std::lock_guard<std::mutex> lk(pr->lock);
	if (!pr->base || offset + len > pr->size)
		return -MINDER_EFAULT;
	std::memcpy(pr->base + offset, src, len);
	return 0;
}

int minder_pal_page_range_zero(minder_pal_page_range_t *pr,
			       size_t offset,
			       size_t len)
{
	if (len == 0)
		return 0;
	if (!pr)
		return -MINDER_EINVAL;
	std::lock_guard<std::mutex> lk(pr->lock);
	if (!pr->base || offset + len > pr->size)
		return -MINDER_EFAULT;
	std::memset(pr->base + offset, 0, len);
	return 0;
}

uint64_t minder_pal_monotonic_ms(void)
{
	auto now = std::chrono::steady_clock::now().time_since_epoch();
	return static_cast<uint64_t>(
		std::chrono::duration_cast<std::chrono::milliseconds>(now).count());
}

void minder_pal_log(int level, const char *fmt, ...)
{
	(void)level;
	(void)fmt;
}

void minder_pal_seq_printf(void *seq, const char *fmt, ...)
{
	if (!seq)
		return;
	auto *out = static_cast<std::string *>(seq);
	char buf[1024];
	va_list ap;
	va_start(ap, fmt);
	int n = std::vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	if (n > 0) {
		size_t copy_len = static_cast<size_t>(n);
		if (copy_len < sizeof(buf)) {
			out->append(buf, copy_len);
		} else {
			std::string big(copy_len + 1, '\0');
			va_list ap2;
			va_start(ap2, fmt);
			std::vsnprintf(&big[0], big.size(), fmt, ap2);
			va_end(ap2);
			big.resize(copy_len);
			out->append(big);
		}
	}
}

void *minder_pal_proc_log_create(void *os_inode, int32_t pid)
{
	(void)os_inode;
	return new int32_t(pid);
}

void minder_pal_proc_log_destroy(void *handle)
{
	delete static_cast<int32_t *>(handle);
}

bool minder_pal_netlink_has_listeners(void)
{
	auto &g = gs();
	std::lock_guard<std::mutex> lk(g.nl_m);
	return g.nl_listeners;
}

int minder_pal_netlink_report(const struct minder_nl_report *report)
{
	if (!report)
		return -MINDER_EINVAL;
	auto &g = gs();
	std::lock_guard<std::mutex> lk(g.nl_m);
	if (!g.nl_listeners)
		return 0;
	minder::testing::RecordedNlReport rec;
	rec.error = report->error;
	rec.context = report->context ? report->context : "";
	rec.from_pid = report->from_pid;
	rec.from_tid = report->from_tid;
	rec.has_to_pid = report->has_to_pid;
	rec.to_pid = report->to_pid;
	rec.has_to_tid = report->has_to_tid;
	rec.to_tid = report->to_tid;
	rec.is_reply = report->is_reply;
	rec.flags = report->flags;
	rec.code = report->code;
	rec.data_size = report->data_size;
	g.nl_reports.push_back(std::move(rec));
	return 0;
}

static void record_trace(const char *name, int32_t dbg, uint32_t code, int32_t extra)
{
	auto &g = gs();
	std::lock_guard<std::mutex> lk(g.trace_m);
	g.trace_events.push_back(
		minder::testing::TraceEvent{name, dbg, code, extra});
}

void minder_pal_trace_ioctl(uint32_t cmd, uint64_t arg)
{
	(void)arg;
	record_trace("ioctl", 0, cmd, 0);
}

void minder_pal_trace_ioctl_done(int32_t ret)
{
	record_trace("ioctl_done", 0, 0, ret);
}

void minder_pal_trace_read_done(int32_t ret)
{
	record_trace("read_done", 0, 0, ret);
}

void minder_pal_trace_write_done(int32_t ret)
{
	record_trace("write_done", 0, 0, ret);
}

void minder_pal_trace_wait_for_work(bool proc_work,
				    bool transaction_stack,
				    bool thread_todo)
{
	record_trace("wait_for_work", 0,
		     (proc_work ? 1U : 0U) | (transaction_stack ? 2U : 0U) |
			     (thread_todo ? 4U : 0U),
		     0);
}

void minder_pal_trace_transaction(bool reply,
				  int32_t debug_id,
				  int32_t target_node_id,
				  int32_t to_proc_pid,
				  int32_t to_thread_pid,
				  uint32_t code,
				  uint32_t flags)
{
	(void)target_node_id;
	(void)to_thread_pid;
	(void)flags;
	record_trace(reply ? "transaction_reply" : "transaction",
		     debug_id, code, to_proc_pid);
}

void minder_pal_trace_transaction_received(int32_t debug_id)
{
	record_trace("transaction_received", debug_id, 0, 0);
}

void minder_pal_trace_transaction_fd_send(int32_t debug_id,
					  int32_t fd,
					  size_t offset)
{
	(void)offset;
	record_trace("transaction_fd_send", debug_id, 0, fd);
}

void minder_pal_trace_transaction_fd_recv(int32_t debug_id,
					  int32_t fd,
					  size_t offset)
{
	(void)offset;
	record_trace("transaction_fd_recv", debug_id, 0, fd);
}

void minder_pal_trace_command(uint32_t cmd)
{
	record_trace("command", 0, cmd, 0);
}

void minder_pal_trace_return(uint32_t ret)
{
	record_trace("return", 0, ret, 0);
}

} /* extern "C" */
