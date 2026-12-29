/*
 * Shared block: one MAP_SHARED|MAP_ANONYMOUS mapping made at MINIT.
 *
 * Forked workers inherit it, threads share it by being in the same process,
 * so every worker of a process group adds into the same counters. Writers use
 * relaxed atomic adds; a slot is published with a release store of its state
 * and read with an acquire load (docs/design.md, section 4.2).
 */
#include "pp.h"

#include <errno.h>
#include <signal.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

/* Linux 4.14 has it, but glibc headers before 2.27 (Debian stretch, the
 * php:7.0 images) do not define it. madvise fails on older kernels and the
 * per-request pid check below is used instead. */
#if defined(__linux__) && !defined(MADV_WIPEONFORK)
# define MADV_WIPEONFORK 18
#endif

_Static_assert(sizeof(pp_slot) == 512, "pp_slot must stay 512 bytes");

volatile uint32_t *pp_fork_flag;
bool               pp_fork_flag_wipes;
static uint32_t    fork_flag_fallback = 1;
static int32_t     noted_pid;

pp_header *pp_hdr;
pp_slot   *pp_slots;
pp_open   *pp_opens;
pp_running *pp_runs;
pp_worker  *pp_workers;
pp_stmt_text *pp_stmt_texts;
int32_t     pp_my_worker = -1;
size_t     pp_shm_size;

uint64_t pp_fnv1a(const char *s, size_t len)
{
	uint64_t h = UINT64_C(0xcbf29ce484222325);
	for (size_t i = 0; i < len; i++) {
		h ^= (unsigned char) s[i];
		h *= UINT64_C(0x100000001b3);
	}
	return h | 1; /* never 0, so 0 can mean "unset" */
}

static size_t round_up(size_t v, size_t a)
{
	return (v + a - 1) / a * a;
}

int pp_shm_create(void)
{
	uint32_t nslots = PP_FIRST_NAMED + pp_cfg.max_functions + pp_cfg.max_entrypoints + pp_cfg.max_targets
		+ pp_cfg.max_queries;
	size_t head = round_up(sizeof(pp_header), 4096);
	size_t body = head + (size_t) nslots * sizeof(pp_slot);
	uint32_t nopen = pp_cfg.connections && pp_cfg.connection_lifetime ? PP_MAX_OPEN : 0;
	/* the optional tables, each only when its collector is on */
	uint32_t nrun = pp_cfg.entry_liveness ? PP_MAX_RUNNING : 0;
	size_t run_at = round_up(body + (size_t) nopen * sizeof(pp_open), 64);
	size_t work_at = round_up(run_at + (size_t) nrun * sizeof(pp_running), 64);
	size_t stmt_at = round_up(work_at + (pp_cfg.worker_lifecycle ? PP_MAX_PIDS * sizeof(pp_worker) : 0), 64);
	uint32_t ntext = pp_cfg.query_fingerprint ? pp_cfg.max_queries : 0;
	size_t size = round_up(stmt_at + (size_t) ntext * sizeof(pp_stmt_text), 4096);

	void *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
	if (p == MAP_FAILED) {
		return FAILURE;
	}
	/* anonymous mappings are zero-filled: every slot starts EMPTY */
	pp_hdr = p;
	pp_slots = (pp_slot *) ((char *) p + head);
	pp_opens = nopen ? (pp_open *) ((char *) p + body) : NULL;
	pp_runs = nrun ? (pp_running *) ((char *) p + run_at) : NULL;
	pp_workers = pp_cfg.worker_lifecycle ? (pp_worker *) ((char *) p + work_at) : NULL;
	pp_hdr->max_running = nrun;
	pp_hdr->running_offset = (uint32_t) run_at;
	pp_hdr->workers_offset = pp_workers ? (uint32_t) work_at : 0;
	pp_stmt_texts = ntext ? (pp_stmt_text *) ((char *) p + stmt_at) : NULL;
	pp_hdr->stmts_offset = ntext ? (uint32_t) stmt_at : 0;
	pp_shm_size = size;
	pp_hdr->max_open = nopen;
	pp_hdr->open_offset = (uint32_t) body;

	pp_hdr->magic = PP_SHM_MAGIC;
	pp_hdr->version = PP_SHM_VERSION;
	pp_hdr->slot_size = sizeof(pp_slot);
	pp_hdr->max_functions = pp_cfg.max_functions;
	pp_hdr->max_entrypoints = pp_cfg.max_entrypoints;
	pp_hdr->max_targets = pp_cfg.max_targets;
	pp_hdr->max_queries = pp_cfg.max_queries;
	pp_hdr->nslots = nslots;
	pp_hdr->nbounds = pp_cfg.nbounds;
	pp_hdr->mode = pp_cfg.mode;
	pp_hdr->flags = (pp_cfg.collect_cpu ? PP_F_CPU : 0)
		| (pp_cfg.collect_memory ? PP_F_MEMORY : 0)
		| (pp_cfg.collect_sizes ? PP_F_SIZES : 0)
		| (pp_cfg.duration_histogram ? PP_F_HIST : 0)
		| (pp_cfg.category_histogram ? PP_F_CAT_HIST : 0)
		| (pp_cfg.last_duration ? PP_F_LAST : 0)
		| (pp_cfg.zero_series ? PP_F_ZERO : 0)
		| (pp_cfg.entrypoints ? PP_F_EP : 0)
		| (pp_cfg.entrypoints && pp_cfg.entry_histogram ? PP_F_EP_HIST : 0)
		| (pp_cfg.entrypoints && pp_cfg.entry_cpu ? PP_F_EP_CPU : 0)
		| (pp_cfg.connections ? PP_F_CONN : 0)
		| (pp_cfg.connections && pp_cfg.connection_histogram ? PP_F_CONN_HIST : 0)
		| (nopen ? PP_F_CONN_LIFE : 0)
		| (pp_cfg.entrypoints && pp_cfg.entry_errors ? PP_F_EP_ERR : 0)
		| (pp_cfg.entry_connections ? PP_F_EP_CONN : 0)
		| (pp_cfg.entry_exceptions ? PP_F_EP_EXC : 0)
		| (pp_cfg.function_metrics ? PP_F_FN : 0)
		| (pp_cfg.caller_cats ? PP_F_CALLER : 0)
		| (pp_cfg.run_metrics ? PP_F_RUN : 0)
		| (nrun ? PP_F_LIVE : 0)
		| (pp_workers ? PP_F_LIFE : 0)
		| (pp_cfg.max_queries ? PP_F_QUERY : 0)
		| (ntext ? PP_F_QFP : 0);
	pp_hdr->fn_series = pp_cfg.function_metrics ? pp_cfg.function_series : 0;
	pp_hdr->fn_cats = pp_cfg.fn_cats;
	snprintf(pp_hdr->process_manager, sizeof(pp_hdr->process_manager), "%s", pp_cfg.process_manager);
	pp_hdr->gauge_expiry_s = pp_cfg.gauge_expiry_s;
	pp_hdr->slot_idle_expiry_s = pp_cfg.slot_idle_expiry_s;
	pp_hdr->ncats = pp_cfg.ncats;
	pp_hdr->total_bytes = size;
	memcpy(pp_hdr->bounds_ns, pp_cfg.bounds_ns, sizeof(pp_hdr->bounds_ns));
	memcpy(pp_hdr->cat_names, pp_cfg.cat_names, sizeof(pp_hdr->cat_names));

	/* hidden per-category slots: everything not tracked by name lands here
	 * ("other"), and what recycled slots had counted (written by the listener) */
	for (uint32_t c = 0; c < PP_MAX_CATS; c++) {
		pp_slots[c].category = (uint8_t) c;
		pp_slots[c].state = PP_SLOT_READY;
		pp_slots[PP_RETIRED_BASE + c].category = (uint8_t) c;
		pp_slots[PP_RETIRED_BASE + c].state = PP_SLOT_READY;
	}
	/* the same two for entrypoints */
	pp_slots[PP_EP_OTHER].kind = PP_KIND_ENTRY;
	pp_slots[PP_EP_OTHER].state = PP_SLOT_READY;
	pp_slots[PP_EP_RETIRED].kind = PP_KIND_ENTRY;
	pp_slots[PP_EP_RETIRED].state = PP_SLOT_READY;
	/* target="other": named like the target slots, so the listener writes them the same way */
	for (uint8_t t = 1; t < PP_CT_END; t++) {
		for (int p = 0; p < 2; p++) {
			pp_slot *s = &pp_slots[PP_TG_OTHER + t * 2 + p];
			s->name_len = (uint16_t) snprintf(s->name, sizeof(s->name), "%s\x1fother\x1f%d", pp_conn_type_name(t), p);
			s->kind = PP_KIND_CONN;
			s->state = PP_SLOT_READY;
		}
	}
	/* name="other",caller="other": caller pairs over max_functions, by category */
	for (uint32_t c = 0; c < PP_MAX_CATS; c++) {
		pp_slot *s = &pp_slots[PP_CALLER_OTHER + c];
		s->name_len = (uint16_t) snprintf(s->name, sizeof(s->name), "other\x1fother");
		s->category = (uint8_t) c;
		s->kind = PP_KIND_CALLER;
		s->state = PP_SLOT_READY;
	}
	/* client operations over max_queries, and their errors: every label "other" */
	pp_slots[PP_QUERY_OTHER].name_len = (uint16_t) snprintf(pp_slots[PP_QUERY_OTHER].name,
		sizeof(pp_slots[PP_QUERY_OTHER].name), "other\x1fother\x1fother\x1fother\x1fother");
	pp_slots[PP_QUERY_OTHER].kind = PP_KIND_QUERY;
	pp_slots[PP_QUERY_OTHER].state = PP_SLOT_READY;
	pp_slots[PP_QERR_OTHER].name_len = (uint16_t) snprintf(pp_slots[PP_QERR_OTHER].name,
		sizeof(pp_slots[PP_QERR_OTHER].name), "other\x1fother\x1fother\x1fother\x1fother\x1fother");
	pp_slots[PP_QERR_OTHER].kind = PP_KIND_CLERR;
	pp_slots[PP_QERR_OTHER].state = PP_SLOT_READY;
	memcpy(pp_slots[PP_HTTP_OTHER].name, "other", 6);
	pp_slots[PP_HTTP_OTHER].name_len = 5;
	pp_slots[PP_HTTP_OTHER].kind = PP_KIND_HTTP;
	pp_slots[PP_HTTP_OTHER].state = PP_SLOT_READY;
	return SUCCESS;
}

/* Write a claimed slot's identity and publish it. */
static uint32_t fill(uint32_t idx, uint64_t h, const char *name, size_t len, uint8_t category, uint16_t kind)
{
	pp_slot *s = &pp_slots[idx];
	/* first: a process killed before the last line leaves the slot CLAIMING,
	 * and this says whose it was */
	__atomic_store_n(&s->claimer, (uint32_t) getpid(), __ATOMIC_RELEASE);
	s->hash = h;
	s->name_len = (uint16_t) len;
	memcpy(s->name, name, len);
	s->name[len] = '\0';
	s->category = category;
	s->kind = kind;
	__atomic_store_n(&s->state, PP_SLOT_READY, __ATOMIC_RELEASE);
	return idx;
}

static bool cas_state(pp_slot *s, uint32_t from, uint32_t to)
{
	return __atomic_compare_exchange_n(&s->state, &from, to, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}

/*
 * Find or create the named slot for a display name. Runs on a name-cache miss
 * only: normally once per function per process. Lock-free, so a worker killed
 * mid-claim cannot block anyone: its slot stays CLAIMING and is skipped until
 * the listener frees it.
 * Returns the hidden slot of the category when every named slot is taken.
 *
 * Open addressing: a name's slot is at or after its hash in the probe order,
 * and an EMPTY slot ends the search, since slots never go back to EMPTY. A
 * recycled slot is a TOMBSTONE instead: the search goes on past it, and the
 * first one seen is reused when the name isn't found. Losing the race for it
 * means someone else just claimed it, perhaps for this very name: search again.
 */
uint32_t pp_shm_claim(const char *name, size_t len, uint8_t category, uint16_t want)
{
	/* one name can have a function slot and an entrypoint slot: they are
	 * different slots, so start them at different places in the probe order */
	uint64_t h = pp_fnv1a(name, len) ^ ((uint64_t) want * UINT64_C(0x9e3779b97f4a7c14));
	/* entrypoints and targets have regions of their own: functions never crowd them out */
	uint32_t base = PP_FIRST_NAMED, n = pp_hdr->max_functions;
	if (want & (PP_KIND_QUERY | PP_KIND_CLERR)) {
		base += pp_hdr->max_functions + pp_hdr->max_entrypoints + pp_hdr->max_targets;
		n = pp_hdr->max_queries;
	} else if (want & PP_KIND_TARGET) {
		base += pp_hdr->max_functions + pp_hdr->max_entrypoints;
		n = pp_hdr->max_targets;
	} else if (want & PP_KIND_ENTRY) {
		base += pp_hdr->max_functions;
		n = pp_hdr->max_entrypoints;
	}
	uint16_t kind = want;

	for (int attempt = 0; attempt < 4; attempt++) {
		int64_t tomb = -1;
		bool restart = false;

		for (uint32_t k = 0; k < n && !restart; k++) {
			uint32_t idx = base + (uint32_t) ((h + k) % n);
			pp_slot *s = &pp_slots[idx];
			uint32_t st = __atomic_load_n(&s->state, __ATOMIC_ACQUIRE);

			if (st == PP_SLOT_TOMBSTONE) {
				if (tomb < 0) {
					tomb = idx;
				}
				continue;
			}
			if (st == PP_SLOT_EMPTY) {
				if (tomb >= 0) {
					if (cas_state(&pp_slots[tomb], PP_SLOT_TOMBSTONE, PP_SLOT_CLAIMING)) {
						return fill((uint32_t) tomb, h, name, len, category, kind);
					}
					restart = true;
					continue;
				}
				if (cas_state(s, PP_SLOT_EMPTY, PP_SLOT_CLAIMING)) {
					return fill(idx, h, name, len, category, kind);
				}
				st = __atomic_load_n(&s->state, __ATOMIC_ACQUIRE);
			}
			if (st == PP_SLOT_CLAIMING) {
				/* another worker is writing this slot's name: wait up to 10 ms,
				 * unless it is gone */
				uint32_t by = __atomic_load_n(&s->claimer, __ATOMIC_ACQUIRE);
				bool gone = by && kill((pid_t) by, 0) != 0 && errno == ESRCH;
				uint64_t until = pp_mono_ns() + 10000000u;
				while ((st = __atomic_load_n(&s->state, __ATOMIC_ACQUIRE)) == PP_SLOT_CLAIMING
						&& !gone && pp_mono_ns() < until) {
#if defined(__x86_64__) || defined(__i386__)
					__builtin_ia32_pause();
#elif defined(__aarch64__)
					__asm__ __volatile__("yield");
#endif
				}
				if (st == PP_SLOT_CLAIMING) {
					/* the claimer is gone or very slow; a later slot may end up with
					 * the same name, which the listener merges at scrape time */
					kind = want | PP_KIND_AFTER_SKIP;
					continue;
				}
			}
			/* a RETIRING slot is never a match: its name gets a new slot */
			if (st == PP_SLOT_READY && s->hash == h && s->name_len == len
					&& (s->kind & PP_KIND_MASK) == want && memcmp(s->name, name, len) == 0) {
				return idx;
			}
		}
		if (restart) {
			continue;
		}
		if (tomb >= 0 && cas_state(&pp_slots[tomb], PP_SLOT_TOMBSTONE, PP_SLOT_CLAIMING)) {
			return fill((uint32_t) tomb, h, name, len, category, kind);
		}
		if (tomb < 0) {
			break;
		}
	}
	/* full: the hidden slot, exported as name="other" (or entrypoint="other",
	 * or caller="other"); a target's caller passes its hidden slot as the category */
	if (want & (PP_KIND_QUERY | PP_KIND_CLERR)) {
		return want & PP_KIND_CLERR ? PP_QERR_OTHER : PP_QUERY_OTHER;
	}
	if (want & PP_KIND_CALLER) {
		return PP_CALLER_OTHER + (category < PP_MAX_CATS ? category : 0);
	}
	return (want & PP_KIND_ENTRY) ? PP_EP_OTHER : category;
}

int pp_fork_flag_init(void)
{
	pp_fork_flag = &fork_flag_fallback;
#ifdef MADV_WIPEONFORK
	void *p = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (p != MAP_FAILED) {
		if (madvise(p, 4096, MADV_WIPEONFORK) == 0) {
			pp_fork_flag = p; /* 0: the process that started PHP registers at its first call */
			pp_fork_flag_wipes = true;
			return SUCCESS;
		}
		munmap(p, 4096);
	}
#endif
	return FAILURE;
}

/*
 * Without WIPEONFORK: called at every request start, registers this process
 * the first time it sees a new pid (a forked worker), so the worker count
 * is right from the first request instead of after 65536 calls.
 */
void pp_shm_note_process(void)
{
	int32_t pid = (int32_t) getpid();
	if (__atomic_load_n(&noted_pid, __ATOMIC_RELAXED) != pid
			&& __atomic_exchange_n(&noted_pid, pid, __ATOMIC_RELAXED) != pid) {
		pp_shm_register_pid();
	}
}

/*
 * Note this process in the pid table so the listener can report how many
 * processes run code. Called at a process's first observed call (see
 * pp_fork_flag), so forked workers that never start a request are seen too.
 */
void pp_shm_register_pid(void)
{
	int32_t pid = (int32_t) getpid();
	for (int pass = 0; pass < 2; pass++) {
		for (uint32_t i = 0; i < PP_MAX_PIDS; i++) {
			int32_t cur = __atomic_load_n(&pp_hdr->pids[i], __ATOMIC_RELAXED);
			if (cur == pid) {
				pp_my_worker = (int32_t) i;
				return;
			}
		}
		for (uint32_t i = 0; i < PP_MAX_PIDS; i++) {
			int32_t cur = __atomic_load_n(&pp_hdr->pids[i], __ATOMIC_RELAXED);
			bool free_slot = cur == 0 || (pass == 1 && kill(cur, 0) == -1 && errno == ESRCH);
			if (free_slot && __atomic_compare_exchange_n(&pp_hdr->pids[i], &cur, pid, false,
					__ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
				if (pp_workers) { /* a new process: its own age, units and memory */
					struct timespec ts;
					clock_gettime(CLOCK_REALTIME, &ts);
					__atomic_store_n(&pp_workers[i].units, 0, __ATOMIC_RELAXED);
					__atomic_store_n(&pp_workers[i].memory, 0, __ATOMIC_RELAXED);
					__atomic_store_n(&pp_workers[i].started_ms,
						(uint64_t) ts.tv_sec * 1000u + (uint64_t) ts.tv_nsec / 1000000u, __ATOMIC_RELEASE);
				}
				pp_my_worker = (int32_t) i;
				return;
			}
		}
	}
	pp_my_worker = -1; /* the table is full: this process has no worker entry */
}
