/*
 * The hot path: begin and end of every observed call.
 *
 * Two backends, chosen at MINIT (pp_cfg.hook, see php_prometheus.c):
 *
 * observer (8.x default):
 *   PHP 8.2+: the Observer API sees user and internal functions.
 *   PHP 8.1:  the Observer API sees user functions only (it asserts on
 *             internal ones), so internal functions go through a
 *             zend_execute_internal wrapper. One hook per function type:
 *             nothing is counted twice.
 * execute (7.x always; 8.1.0 to 8.1.2 by default; any 8.x on request):
 *   user functions go through a zend_execute_ex wrapper, internal ones
 *   through the zend_execute_internal wrapper. A fatal error unwinds with a
 *   longjmp that skips the wrappers' ends, so calls still open are ended as
 *   "abort" just before (pp_abort_all, from the error callback; on 7.x also
 *   from a ZEND_EXIT opcode handler, since exit() is an exception from 8.0).
 *
 * Per call: no allocation, no lock, no syscall besides vDSO clock reads.
 */
#include "pp.h"

#include <time.h>
#include <stddef.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <unistd.h>
#if defined(__linux__) && PHP_VERSION_ID < 80300
#include <sys/auxv.h>
#endif
#if defined(ZTS) && PHP_VERSION_ID < 80300
#include <pthread.h>
#endif

#if PHP_VERSION_ID >= 80000
#include "zend_observer.h"
#endif
#include "zend_exceptions.h"

static zend_always_inline uint64_t cpu_ns(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts); /* a real syscall: sampled only */
	return (uint64_t) ts.tv_sec * 1000000000u + (uint64_t) ts.tv_nsec;
}

static zend_always_inline bool roll(void)
{
	if (pp_cfg.sample_rate == 1) {
		return true;
	}
	uint32_t x = PPG(rng); /* xorshift32: cheap, no aliasing with call patterns */
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	PPG(rng) = x;
	return x % pp_cfg.sample_rate == 0;
}

/* shallow size: string length, array element count, anything else 0 */
static zend_always_inline uint64_t zval_bytes(zval *z)
{
	ZVAL_DEREF(z);
	switch (Z_TYPE_P(z)) {
		case IS_STRING: return ZSTR_LEN(Z_STR_P(z));
		case IS_ARRAY:  return zend_hash_num_elements(Z_ARRVAL_P(z));
		default:        return 0;
	}
}

/* Reads types and lengths only: never __toString, never object internals. */
static uint64_t arg_bytes(const zend_execute_data *ex)
{
	uint32_t n = ZEND_CALL_NUM_ARGS(ex);
	if (ex->func->type == ZEND_USER_FUNCTION && n > ex->func->op_array.num_args) {
		n = ex->func->op_array.num_args; /* extra args were moved past the temporaries */
	}
	if (n > 16) {
		n = 16;
	}
	uint64_t total = 0;
	for (uint32_t i = 1; i <= n; i++) {
		total += zval_bytes(ZEND_CALL_ARG(ex, i));
	}
	return total;
}

/*
 * Nearest open, observed caller: walk the frame's own prev_execute_data chain,
 * which always belongs to the same coroutine, and match it against the top of
 * the shadow stack. Unobserved frames in between (an included file, an
 * excluded function) are skipped, and so are transparent entrypoint frames,
 * which are no one's parent. *any is the nearest frame of any kind, for the
 * entrypoint a call runs in.
 */
static zend_always_inline int32_t find_parent(const zend_execute_data *ex, int32_t *any)
{
	const pp_frame *fr = PPG(frames);
	uint32_t d = PPG(depth);
	const zend_execute_data *p = ex->prev_execute_data;

	*any = -1;
	/* the whole stack is searched: with interleaved coroutines a frame's own
	 * caller can sit below other coroutines' frames. Normally it is the top. */
	for (int hop = 0; p && hop < 8; hop++, p = p->prev_execute_data) {
		for (uint32_t i = d; i > 0; i--) {
			if (fr[i - 1].ex == p && !(fr[i - 1].flags & PP_FR_DEAD)) {
				if (*any < 0) {
					*any = (int32_t) (i - 1);
				}
				if (!(fr[i - 1].flags & PP_FR_TRANSPARENT)) {
					return (int32_t) (i - 1);
				}
				break;
			}
		}
	}
	return -1;
}

static zend_always_inline bool is_do_call(zend_uchar op)
{
	return op == ZEND_DO_FCALL || op == ZEND_DO_ICALL || op == ZEND_DO_UCALL || op == ZEND_DO_FCALL_BY_NAME;
}

/*
 * The dispatcher frame is making a call (its opline is a DO_*CALL): is that
 * call's target decided at runtime? Walk back to the INIT opcode that opened
 * it, past nested calls in its arguments. $callable(...), call_user_func(),
 * $obj->$method() and Class::$method() are dynamic; foo(), $obj->foo(),
 * new Foo are not. Only for calls whose caller is a dispatcher: a few per
 * request. Anything else (autoloading during a "new", a destructor or an error
 * handler run in the middle of an opcode) is not a call site: false.
 */
static bool dynamic_call(const zend_execute_data *caller, bool *is_call)
{
	const zend_op_array *op = &caller->func->op_array;
	const zend_op *o = caller->opline;

	*is_call = false;
	if (!o || o < op->opcodes || o >= op->opcodes + op->last || !is_do_call(o->opcode)) {
		return false;
	}
	*is_call = true;
	int level = 0;
	for (const zend_op *q = o - 1; q >= op->opcodes; q--) {
		switch (q->opcode) {
			case ZEND_DO_FCALL: case ZEND_DO_ICALL: case ZEND_DO_UCALL: case ZEND_DO_FCALL_BY_NAME:
				level++;
				break;
			case ZEND_INIT_FCALL: case ZEND_INIT_FCALL_BY_NAME: case ZEND_INIT_NS_FCALL_BY_NAME:
			case ZEND_NEW:
#ifdef ZEND_INIT_PARENT_PROPERTY_HOOK_CALL
			case ZEND_INIT_PARENT_PROPERTY_HOOK_CALL:
#endif
				if (level-- == 0) {
					return false;
				}
				break;
			case ZEND_INIT_DYNAMIC_CALL: case ZEND_INIT_USER_CALL:
				if (level-- == 0) {
					return true;
				}
				break;
			case ZEND_INIT_METHOD_CALL: case ZEND_INIT_STATIC_METHOD_CALL:
				if (level-- == 0) {
					return q->op2_type != IS_CONST;
				}
				break;
		}
	}
	return false;
}

/*
 * Whether this call is an entrypoint: its name matches php_prometheus.entrypoints,
 * or its caller, the nearest user function
 * up the chain after skipping internal frames (call_user_func_array and the
 * like) and entrypoint_passthrough frames, matches entrypoint_callers, and
 * called it through a callable: the controller a dispatcher resolved, not the
 * dispatcher's own helpers, events and constructors. A call through an
 * internal function or a passthrough is through a callable by nature; the
 * dispatcher must still be making a call there (not autoloading). Two cache
 * lookups per call in the usual case; only with entrypoint_callers set.
 */
static bool entry_call(const zend_execute_data *ex)
{
	const zend_function *f = ex->func;
	if (f->type != ZEND_USER_FUNCTION || (f->common.fn_flags & ZEND_ACC_GENERATOR)) {
		return false;
	}
	uint8_t own = pp_resolve(f)->flags;
	if (own & PP_CE_NAMED) {
		return true; /* php_prometheus.entrypoints: an entrypoint whoever calls it */
	}
	if ((own & PP_CE_PASSTHROUGH) || !pp_cfg.entry_callers.n) {
		return false;
	}
	bool through = false; /* an internal frame or a passthrough between */
	const zend_execute_data *p = ex->prev_execute_data;
	for (int hop = 0; p && hop < 16; hop++, p = p->prev_execute_data) {
		const zend_function *pf = p->func;
		if (!pf || pf->type != ZEND_USER_FUNCTION) {
			through = through || pf;
			continue;
		}
		if (!pf->common.function_name) {
			return false; /* a file's top-level code */
		}
		uint8_t fl = pp_resolve(pf)->flags;
		if (fl & PP_CE_PASSTHROUGH) {
			through = true;
			continue;
		}
		if (!(fl & PP_CE_DISPATCHER)) {
			return false;
		}
		bool is_call;
		bool dyn = dynamic_call(p, &is_call);
		return is_call && (through || dyn);
	}
	return false;
}

static zend_always_inline uint8_t outcome(void)
{
	zend_object *exc = EG(exception);
	if (exc) {
#if PHP_VERSION_ID >= 80000
		/* exit() unwinds as an internal exception since PHP 8.0 */
		return zend_is_unwind_exit(exc) ? PP_ABORT : PP_EXCEPTION;
#else
		return PPG(bailing) ? PP_ABORT : PP_EXCEPTION;
#endif
	}
	/* set by the error observer on fatal errors and timeouts; the bailout then
	 * ends open frames through zend_observer_fcall_end_all() */
	return PPG(bailing) ? PP_ABORT : PP_OK;
}

/*
 * collect_cpu: the CPU clock costs two syscalls per call (~350 ns or more), so
 * it is read only for functions whose average timed duration so far is at
 * least cpu_min_duration, and for functions whose slot has no timed call yet
 * (sampling), and always for functions of entrypoint_label_categories. Not
 * for a function without a slot: its first call (the slot is claimed at its
 * end), and in leaf mode a function that calls others, which never records
 * anything. Plain loads of the function's slot; a stale value
 * after recycling only decides one call.
 */
static zend_always_inline bool cpu_worth_it(const zend_function *f)
{
	if (!pp_cfg.cpu_min_ns) {
		return true;
	}
	const pp_centry *e = pp_resolve(f);
	if (UNEXPECTED(pp_cfg.entry_label_cats & (UINT32_C(1) << e->cat))) {
		return true; /* counted per entrypoint, in slots of their own: always measured */
	}
	if (e->slot == PP_SLOT_PENDING) {
		return false;
	}
	const pp_slot *s = &pp_slots[e->slot];
	uint64_t timed = __atomic_load_n(&s->timed, __ATOMIC_RELAXED);
	return !timed || __atomic_load_n(&s->sum_ns, __ATOMIC_RELAXED) / timed >= pp_cfg.cpu_min_ns;
}

/* The entrypoint's own slot, claimed at its first call per process. */
static uint32_t entry_slot(pp_centry *e, const zend_function *f)
{
	if (EXPECTED(e->eslot != PP_SLOT_PENDING)) {
		if (e->eslot < PP_FIRST_NAMED
				|| EXPECTED((uint16_t) __atomic_load_n(&pp_slots[e->eslot].gen, __ATOMIC_RELAXED) == e->egen)) {
			return e->eslot;
		}
	}
	uint32_t idx = pp_claim_for(f, 0, PP_KIND_ENTRY);
	e->eslot = idx;
	e->egen = (uint16_t) __atomic_load_n(&pp_slots[idx].gen, __ATOMIC_RELAXED);
	return idx;
}

/*
 * entrypoint_liveness: note an entrypoint call in progress, so a handler
 * stuck for minutes shows before it ends. One CAS on a free entry of a shared
 * table, per entrypoint call (a few per request), never per function call.
 * The search starts at a place of its own per thread, so threads rarely meet.
 */
static void running_take(pp_frame *f)
{
	f->run_idx = PP_NO_SLOT;
	if (f->eslot == PP_NO_SLOT) {
		return;
	}
	int32_t pid = (int32_t) getpid();
	uint32_t n = pp_hdr->max_running, start = (PPG(owner) * 61u + PPG(nrunning)) % n;
	for (uint32_t k = 0; k < n; k++) {
		uint32_t i = (start + k) % n;
		int32_t zero = 0;
		if (__atomic_load_n(&pp_runs[i].pid, __ATOMIC_RELAXED) == 0
				&& __atomic_compare_exchange_n(&pp_runs[i].pid, &zero, -1, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
			pp_runs[i].owner = PPG(owner);
			pp_runs[i].slot = f->eslot;
			pp_runs[i].started_ns = f->ep_ns;
			__atomic_store_n(&pp_runs[i].pid, pid, __ATOMIC_RELEASE);
			f->run_idx = i;
			PPG(nrunning)++;
			return;
		}
	}
	pp_add(&pp_hdr->running_untracked, 1);
}

static void running_free(uint32_t i)
{
	int32_t pid = (int32_t) getpid();
	/* only while still ours: the listener frees the entries of dead processes */
	__atomic_compare_exchange_n(&pp_runs[i].pid, &pid, 0, false, __ATOMIC_RELEASE, __ATOMIC_RELAXED);
	PPG(nrunning)--;
}

/* Request end: entries of calls that never ended (an abandoned coroutine).
 * Scans the table only when this thread still holds some. */
void pp_running_forget(void)
{
	if (!pp_runs || !PPG(nrunning)) {
		return;
	}
	int32_t pid = (int32_t) getpid();
	for (uint32_t i = 0; i < pp_hdr->max_running; i++) {
		int32_t p = pid;
		if (pp_runs[i].owner == PPG(owner) && __atomic_load_n(&pp_runs[i].pid, __ATOMIC_ACQUIRE) == pid) {
			__atomic_compare_exchange_n(&pp_runs[i].pid, &p, 0, false, __ATOMIC_RELEASE, __ATOMIC_RELAXED);
		}
	}
	PPG(nrunning) = 0;
}

/*
 * entry_only: the call is an entrypoint whose function is not observed
 * (excluded): it gets a transparent frame, for the entrypoint's metrics only.
 */
/*
 * The first hook in a new process (any call: an observed one, a connect, a
 * client operation) registers it and drops what the parent held. Every hook
 * checks, not only observed calls: a connection opened before the process's
 * first observed call would otherwise be taken for the parent's and dropped.
 */
void pp_note_fork(void)
{
	if (UNEXPECTED(*pp_fork_flag == 0)
			&& __atomic_exchange_n(pp_fork_flag, 1, __ATOMIC_RELAXED) == 0) {
		/* first call in this process; the exchange lets only one of the
		 * threads that start at once (FrankenPHP worker mode) register it */
		pp_shm_register_pid();
		if (pp_cfg.flush_ns) {
			pp_flush_forget(); /* held counts copied from the parent at fork */
		}
		if (PPG(nlconns)) {
			pp_open_forget(false); /* the parent's open connections, not ours */
		}
	} else if (!pp_fork_flag_wipes && UNEXPECTED(++PPG(calls_since_pid_check) == 0x10000)) {
		PPG(calls_since_pid_check) = 0;
		pp_shm_register_pid(); /* no WIPEONFORK: catch forks now and then */
	}
}

static void pp_begin_impl(zend_execute_data *ex, bool entry_only)
{
	if (UNEXPECTED(PPG(quiet))) {
		return; /* the extension's own calls (curl_getinfo, ...) */
	}
	/* a call starting means execution goes on: no bailout in progress */
	PPG(bailing) = false;

	pp_note_fork();

	if (UNEXPECTED(PPG(depth) >= PPG(cap))) {
		return; /* counted at end as untimed */
	}

	bool entry = entry_only || (UNEXPECTED(pp_cfg.entrypoints) && entry_call(ex));
	int32_t any;
	int32_t parent = find_parent(ex, &any);
	pp_frame *fr = PPG(frames);
	uint32_t self = PPG(depth)++;
	pp_frame *f = &fr[self];
	bool timed;

	f->ex = ex;
	f->func = ex->func;
	f->parent = parent;
	f->flags = 0;
	f->child_ns = 0;
	f->child_cpu = 0;
	f->entry = -1;
	f->eslot = PP_NO_SLOT;

	if (UNEXPECTED(pp_cfg.entrypoints)) {
		/* the entrypoint the call runs in: it counts the call (a nested
		 * entrypoint too, as one call) unless the call is not observed */
		int32_t outer = any >= 0 ? fr[any].entry : -1;
		if (entry) {
			f->flags |= PP_FR_ENTRY | (entry_only ? PP_FR_TRANSPARENT : 0);
			f->entry = (int32_t) self;
			f->eslot = entry_slot(pp_resolve(ex->func), ex->func);
			f->ep_calls = 0;
			f->up = outer;
		} else if (any >= 0) {
			f->entry = outer;
			f->eslot = fr[any].eslot;
		}
		if (outer >= 0 && !entry_only) {
			fr[outer].ep_calls++;
		}
	}

	if (UNEXPECTED(entry_only)) {
		/* no function series, no parent: the entrypoint's time and memory only */
		if (pp_cfg.collect_memory) {
			f->mem0 = f->mem_max = zend_memory_usage(0);
		}
		f->ep_ns = pp_mono_ns();
		if (UNEXPECTED(pp_runs)) {
			running_take(f);
		}
		if (pp_cfg.entry_cpu) {
			f->ep_cpu0 = cpu_ns(); /* after the wall clock: see begin below */
		}
		return;
	}

	if (parent >= 0) {
		pp_frame *pf = &fr[parent];
		pf->flags |= PP_FR_HAD_CHILD;
		/* self mode needs every child of a timed frame timed, so the parent's
		 * self time is exact: sampling picks whole subtrees there */
		timed = (pp_cfg.mode == PP_MODE_SELF && (pf->flags & PP_FR_TIMED)) || roll();
	} else {
		timed = roll();
	}

	if (pp_cfg.collect_memory) {
		size_t u = zend_memory_usage(0); /* reads the heap's size field, no syscall */
		f->mem0 = f->mem_max = u;
		if (parent >= 0 && fr[parent].mem_max < u) {
			fr[parent].mem_max = u;
		}
		if (f->entry >= 0 && f->entry != parent && fr[f->entry].mem_max < u) {
			fr[f->entry].mem_max = u;
		}
	}

	if (timed) {
		f->flags |= PP_FR_TIMED;
		f->in_bytes = pp_cfg.collect_sizes ? arg_bytes(ex) : 0;
		if (pp_cfg.collect_cpu && cpu_worth_it(ex->func)) {
			f->flags |= PP_FR_CPU;
		}
	}
	if (timed || entry) {
		uint64_t t = pp_mono_ns();
		f->start_ns = t;
		f->ep_ns = t;
	}
	if (UNEXPECTED(entry && pp_runs)) {
		running_take(f);
	}
	/* The CPU clock is read inside the wall clock window, last here and first
	 * at the end: its own syscall and the bookkeeping around it then fall
	 * outside both, so CPU time never exceeds the duration. */
	if (f->flags & PP_FR_CPU) {
		f->cpu0 = cpu_ns();
	}
	if (entry && pp_cfg.entry_cpu) {
		f->ep_cpu0 = (f->flags & PP_FR_CPU) ? f->cpu0 : cpu_ns();
	}
}

static void pp_begin(zend_execute_data *ex)
{
	pp_begin_impl(ex, false);
}

uint8_t pp_outcome(void)
{
	return outcome();
}

const zend_function *pp_caller_of(const zend_execute_data *ex)
{
	int32_t any;
	int32_t p = PPG(frames) ? find_parent(ex, &any) : -1;
	return p >= 0 ? PPG(frames)[p].func : NULL;
}

/*
 * flush_interval: the hot path adds to this thread's private copy of a slot
 * (plain adds, no shared cache line) and pp_flush() adds those to the shared
 * slots with atomics, once per request or interval. 0: atomics on every call.
 * The last-value gauge is held too and stored at the flush: one store per call
 * to a shared line moves it between cores as much as an add does.
 */
/* a delta's size: with the buckets only when a histogram can write them */
static size_t delta_size;

static zend_always_inline pp_delta *delta_at(uint32_t k)
{
	return (pp_delta *) (PPG(deltas) + (size_t) k * delta_size);
}

static zend_always_inline pp_counts *acc(pp_slot *s)
{
	if (EXPECTED(!pp_cfg.flush_ns)) {
		return &s->n;
	}
	uint32_t i = (uint32_t) (s - pp_slots);
	uint32_t k = PPG(didx)[i];
	if (UNEXPECTED(!k)) { /* the first count in this slot since the last flush */
		k = ++PPG(ndirty);
		PPG(didx)[i] = k;
		delta_at(k - 1)->slot = i;
		delta_at(k - 1)->gen = __atomic_load_n(&s->gen, __ATOMIC_RELAXED);
	}
	return &delta_at(k - 1)->n;
}

#define ACC(d, field, v) do { \
		if (EXPECTED(!pp_cfg.flush_ns)) { pp_add(&(d)->field, (v)); } else { (d)->field += (v); } \
	} while (0)

static void flush_slot(pp_delta *d)
{
	pp_slot *s = &pp_slots[d->slot];
	/* recycled since the first count (an idle long-running worker): the
	 * counts belong to the function that had it, which is gone */
	if (__atomic_load_n(&s->gen, __ATOMIC_RELAXED) == d->gen) {
		uint64_t *dv = (uint64_t *) &d->n, *sv = (uint64_t *) &s->n;
		for (size_t k = 0; k < (delta_size - offsetof(pp_delta, n)) / sizeof(uint64_t); k++) {
			if (dv[k] && &dv[k] != &d->n.last_ns && &dv[k] != &d->n.last_end_ms) {
				pp_add(&sv[k], dv[k]);
			}
		}
		/* the two gauges: stored, not added */
		if (d->n.last_ns) {
			__atomic_store_n(&s->last_ns, d->n.last_ns, __ATOMIC_RELAXED);
		}
		if (d->n.last_end_ms) {
			__atomic_store_n(&s->last_end_ms, d->n.last_end_ms, __ATOMIC_RELAXED);
		}
	}
	PPG(didx)[d->slot] = 0;
	memset(&d->n, 0, delta_size - offsetof(pp_delta, n));
}

/*
 * A fork's child holds its parent's counts until it drops them: at its first
 * call when WIPEONFORK tells (pp_begin_impl), else by comparing pids. Request
 * and thread end always compare (a child may make no call at all); the hot
 * path only without WIPEONFORK (kernels before 4.14), so it makes no syscall.
 */
static void flush_now(bool check_pid)
{
	if (!pp_cfg.flush_ns || !PPG(deltas) || !pp_slots) {
		return;
	}
	if (check_pid && UNEXPECTED(PPG(delta_pid) != (int) getpid())) {
		pp_flush_forget();
		return;
	}
	for (uint32_t k = 0; k < PPG(ndirty); k++) {
		flush_slot(delta_at(k));
	}
	PPG(ndirty) = 0;
	PPG(flush_at) = pp_mono_ns() + pp_cfg.flush_ns;
}

void pp_flush(void)
{
	flush_now(true);
}

void pp_flush_forget(void)
{
	if (!PPG(deltas)) {
		return;
	}
	for (uint32_t k = 0; k < PPG(ndirty); k++) {
		PPG(didx)[delta_at(k)->slot] = 0;
		memset(&delta_at(k)->n, 0, delta_size - offsetof(pp_delta, n));
	}
	PPG(ndirty) = 0;
	PPG(delta_pid) = (int) getpid();
}

/* one call in a slot that isn't a function's own: a caller pair, a query */
void pp_count(pp_slot *s, uint8_t status, uint64_t ns, bool timed)
{
	pp_counts *d = acc(s);
	ACC(d, calls[status], 1);
	if (timed) {
		ACC(d, timed, 1);
		ACC(d, sum_ns, ns);
	}
}

void pp_count_op(pp_slot *s, uint8_t status, uint64_t ns, bool timed, uint64_t msgs, uint64_t bytes,
	uint64_t misses, uint64_t redeliv)
{
	pp_counts *d = acc(s);
	ACC(d, calls[status], 1);
	if (timed) {
		ACC(d, timed, 1);
		ACC(d, sum_ns, ns);
		if (pp_cfg.last_duration) {
			if (EXPECTED(!pp_cfg.flush_ns)) {
				__atomic_store_n(&s->last_ns, ns ? ns : 1, __ATOMIC_RELAXED);
			} else {
				d->last_ns = ns ? ns : 1; /* 0 means "none": a 0 ns operation is 1 ns */
			}
		}
	}
	/* what an operation moved, in the counters a client slot doesn't use otherwise */
	if (msgs) {
		ACC(d, mem_peak, msgs);
	}
	if (bytes) {
		ACC(d, mem_retained, bytes);
	}
	if (misses) {
		ACC(d, in_bytes, misses);
	}
	if (redeliv) {
		ACC(d, out_bytes, redeliv);
	}
}

static zend_always_inline void observe(pp_slot *s, uint64_t ns)
{
	pp_counts *d = acc(s);
	ACC(d, timed, 1);
	ACC(d, sum_ns, ns);
	if (pp_cfg.last_duration) {
		if (EXPECTED(!pp_cfg.flush_ns)) {
			__atomic_store_n(&s->last_ns, ns, __ATOMIC_RELAXED);
		} else {
			d->last_ns = ns; /* stored at the flush: a store per call still moves the line */
		}
	}
	if (pp_cfg.buckets) { /* off by default: histograms are opt-in */
		uint32_t b = 0, nb = pp_cfg.nbounds;
		while (b < nb && ns > pp_cfg.bounds_ns[b]) {
			b++;
		}
		ACC(d, buckets[b], 1);
	}
}

/*
 * The function's slot. Claimed at its first recorded call, once per function
 * per process; claimed again when the listener has recycled it since (its gen
 * changed), which costs one load of a line that is written only then.
 */
static zend_always_inline pp_slot *slot_of(pp_centry *e, const zend_function *f)
{
	if (EXPECTED(e->slot != PP_SLOT_PENDING)) {
		pp_slot *s = &pp_slots[e->slot];
		if (e->slot < PP_FIRST_NAMED || EXPECTED((uint16_t) __atomic_load_n(&s->gen, __ATOMIC_RELAXED) == e->gen)) {
			return s;
		}
	}
	e->slot = pp_claim_for(f, e->cat, 0);
	e->gen = (uint16_t) __atomic_load_n(&pp_slots[e->slot].gen, __ATOMIC_RELAXED);
	return &pp_slots[e->slot];
}

/* An entrypoint's own series: always inclusive, always timed. A nested
 * entrypoint's calls count in the one it runs in too, as its time does. */
static void record_entry(pp_frame *fr, const pp_frame *f, uint8_t status, uint64_t end, uint64_t cpu_end)
{
	if (f->up >= 0 && (uint32_t) f->up < PPG(depth)
			&& (fr[f->up].flags & (PP_FR_ENTRY | PP_FR_DEAD)) == PP_FR_ENTRY) {
		fr[f->up].ep_calls += f->ep_calls;
	}
	if (UNEXPECTED(pp_runs) && f->run_idx != PP_NO_SLOT) {
		running_free(f->run_idx);
	}
	/* worker_lifecycle: one more unit of work for this process, and its memory now */
	if (UNEXPECTED(pp_workers) && f->up < 0 && pp_my_worker >= 0) {
		pp_add(&pp_workers[pp_my_worker].units, 1);
		__atomic_store_n(&pp_workers[pp_my_worker].memory, (uint64_t) zend_memory_usage(0), __ATOMIC_RELAXED);
	}
	if (f->eslot == PP_NO_SLOT) {
		return;
	}
	pp_slot *s = &pp_slots[f->eslot];
	pp_counts *d = acc(s);
	uint64_t ns = end - f->ep_ns;
	if (UNEXPECTED(pp_runs)) {
		uint64_t ms = pp_unix_ms();
		if (EXPECTED(!pp_cfg.flush_ns)) {
			__atomic_store_n(&s->last_end_ms, ms, __ATOMIC_RELAXED);
		} else {
			d->last_end_ms = ms; /* stored at the flush, like the last duration */
		}
	}

	ACC(d, calls[status], 1);
	ACC(d, timed, 1);
	ACC(d, sum_ns, ns);
	if (status == PP_EXCEPTION && UNEXPECTED(pp_cfg.entry_exceptions)) {
		pp_count_entry_exception(f->eslot);
	}
	if (pp_cfg.last_duration) {
		if (EXPECTED(!pp_cfg.flush_ns)) {
			__atomic_store_n(&s->last_ns, ns, __ATOMIC_RELAXED);
		} else {
			d->last_ns = ns; /* stored at the flush: a store per call still moves the line */
		}
	}
	if (pp_cfg.entry_histogram) {
		uint32_t b = 0, nb = pp_cfg.nbounds;
		while (b < nb && ns > pp_cfg.bounds_ns[b]) {
			b++;
		}
		ACC(d, buckets[b], 1);
	}
	if (pp_cfg.entry_cpu) {
		uint64_t cpu = cpu_end - f->ep_cpu0;
		ACC(d, cpu_ns, cpu < ns ? cpu : ns);
	}
	if (f->ep_calls) {
		ACC(d, inner_calls, f->ep_calls);
	}
	if (pp_cfg.collect_memory) {
		size_t u = zend_memory_usage(0);
		ACC(d, mem_peak, f->mem_max - f->mem0);
		ACC(d, mem_retained, u > f->mem0 ? u - f->mem0 : 0);
	}
}

/* pop frame i; a frame ended below the top (another coroutine's) is dropped
 * once everything above it has ended */
static zend_always_inline void pop(pp_frame *fr, uint32_t i)
{
	uint32_t d = PPG(depth);
	if (i == d - 1) {
		d--;
		while (d && (fr[d - 1].flags & PP_FR_DEAD)) {
			d--;
		}
		PPG(depth) = d;
	} else {
		fr[i].flags |= PP_FR_DEAD;
	}
}

/* With entrypoint_label_categories: the function's slot inside the entrypoint
 * it runs in, for named functions of those categories. */
static zend_always_inline pp_slot *slot_for(pp_centry *e, const zend_function *f, uint32_t eslot)
{
	if (UNEXPECTED(pp_cfg.entry_label_cats & (UINT32_C(1) << e->cat))
			&& (e->slot == PP_SLOT_PENDING || e->slot >= PP_FIRST_NAMED)) {
		return pp_label_slot(f, e, eslot);
	}
	return slot_of(e, f);
}

/*
 * matched by the frame pointer only: on 7.4 the frame is gone, func is from
 * begin. entry_only: the end of a call seen for its entrypoint only, which
 * counts nothing when it turned out not to be one.
 */
static void pp_end_fn(const zend_execute_data *ex, const zend_function *func, zval *retval, bool entry_only)
{
	uint64_t end = 0, cpu_end = 0;
	pp_frame *fr = PPG(frames);
	uint32_t d = PPG(depth);
	int32_t i = -1;

	if (UNEXPECTED(PPG(quiet))) {
		return;
	}
	/* a safe point to grow the name cache: no entry pointer is held here */
	if (UNEXPECTED(PPG(cache_used) * 2 > PPG(cache_mask))) {
		pp_cache_grow();
	}

	for (uint32_t k = d; k > 0; k--) {
		if (fr[k - 1].ex == ex && !(fr[k - 1].flags & PP_FR_DEAD)) {
			i = (int32_t) (k - 1);
			break;
		}
	}
	if (i >= 0) {
		/* CPU first, then wall: the CPU window stays inside the wall one */
		if ((fr[i].flags & PP_FR_CPU) || ((fr[i].flags & PP_FR_ENTRY) && pp_cfg.entry_cpu)) {
			cpu_end = cpu_ns();
		}
		if (fr[i].flags & (PP_FR_TIMED | PP_FR_ENTRY)) {
			end = pp_mono_ns();
			/* long-running workers (Swoole, RoadRunner, CLI) never end a request */
			if (UNEXPECTED(pp_cfg.flush_ns && end >= PPG(flush_at))) {
				flush_now(!pp_fork_flag_wipes);
			}
			/* connection_lifetime in long-running workers: a closed connection's
			 * object is gone; checked against the object store once a second */
			if (UNEXPECTED(PPG(nlconns) && end >= PPG(sweep_at))) {
				pp_open_sweep();
			}
		}
	}

	uint8_t status = outcome();

	if (UNEXPECTED(entry_only) || (i >= 0 && (fr[i].flags & PP_FR_TRANSPARENT))) {
		if (i < 0 || !(fr[i].flags & PP_FR_TRANSPARENT)) {
			return;
		}
		pp_frame *f = &fr[i];
		if (pp_cfg.collect_memory) {
			size_t u = zend_memory_usage(0);
			if (u > f->mem_max) {
				f->mem_max = u;
			}
		}
		record_entry(fr, f, status, end, cpu_end);
		pop(fr, (uint32_t) i);
		return;
	}

	pp_centry *e = pp_resolve(func);
	pp_slot *s;

	if (UNEXPECTED(i < 0)) {
		/* After a fatal error the execute backend has already ended every open
		 * call as abort (pp_abort_all). On some PHP 8 builds (seen on 8.3) the
		 * zend_execute_ex wrappers still get to their end afterwards: those
		 * calls are not on the stack any more, and must not count twice. */
		if (PPG(bailing) && pp_cfg.hook == PP_HOOK_EXECUTE) {
			return;
		}
		/* the stack was full at begin: count it, but no time and no leaf test */
		if (pp_cfg.mode != PP_MODE_LEAF) {
			pp_counts *d = acc(slot_for(e, func, PP_NO_SLOT));
			ACC(d, calls[status], 1);
		}
		pp_add(&pp_hdr->untimed_calls, 1);
		return;
	}

	pp_frame *f = &fr[i];
	int32_t parent = f->parent;
	uint64_t dur = 0, cpu = 0, peak = 0, retained = 0;

	if (f->flags & PP_FR_TIMED) {
		dur = end - f->start_ns;
		if (f->flags & PP_FR_CPU) {
			cpu = cpu_end - f->cpu0;
			if (cpu > dur) {
				cpu = dur; /* the two clocks tick at different granularities */
			}
		}
		if (parent >= 0) {
			fr[parent].child_ns += dur;
			fr[parent].child_cpu += cpu;
		}
	}
	if (pp_cfg.collect_memory) {
		size_t u = zend_memory_usage(0);
		if (u > f->mem_max) {
			f->mem_max = u;
		}
		peak = f->mem_max - f->mem0;
		retained = u > f->mem0 ? u - f->mem0 : 0;
		if (parent >= 0 && fr[parent].mem_max < f->mem_max) {
			fr[parent].mem_max = f->mem_max;
		}
		if (f->entry >= 0 && f->entry != i && f->entry != parent && fr[f->entry].mem_max < f->mem_max) {
			fr[f->entry].mem_max = f->mem_max;
		}
	}

	if (!(pp_cfg.mode == PP_MODE_LEAF && (f->flags & PP_FR_HAD_CHILD))) {
		s = slot_for(e, func, f->eslot);
		pp_counts *d = acc(s);
		ACC(d, calls[status], 1);
		if (f->flags & PP_FR_TIMED) {
			if (pp_cfg.mode == PP_MODE_SELF) {
				dur = dur > f->child_ns ? dur - f->child_ns : 0;
				cpu = cpu > f->child_cpu ? cpu - f->child_cpu : 0;
				if (cpu > dur) {
					cpu = dur;
				}
			}
			observe(s, dur);
			if (f->flags & PP_FR_CPU) {
				ACC(d, cpu_ns, cpu);
				ACC(d, cpu_calls, 1);
			}
			if (pp_cfg.collect_memory) {
				ACC(d, mem_peak, peak);
				ACC(d, mem_retained, retained);
			}
			if (pp_cfg.collect_sizes) {
				ACC(d, in_bytes, f->in_bytes);
				ACC(d, out_bytes, retval ? zval_bytes(retval) : 0);
			}
		}
	}
	/* caller_categories: the call again, in the slot of its pair with the
	 * nearest observed function below it */
	if (UNEXPECTED(pp_cfg.caller_cats & (UINT32_C(1) << e->cat))) {
		/* the whole call, whatever the mode */
		pp_count(pp_caller_slot(func, e, parent >= 0 ? fr[parent].func : NULL), status, end - f->start_ns,
			(f->flags & PP_FR_TIMED) != 0);
	}
	if (UNEXPECTED(f->flags & PP_FR_ENTRY)) {
		record_entry(fr, f, status, end, cpu_end);
	}
	pop(fr, (uint32_t) i);
}

void pp_abort_all(void)
{
	PPG(bailing) = true; /* so outcome() reports every call as abort */
	PPG(quiet) = false; /* it ends here too, in a call of the extension's own: pp_end_fn must pop the frames */
	while (PPG(frames) && PPG(depth) > 0) {
		pp_frame *top = &PPG(frames)[PPG(depth) - 1];
		if (top->flags & PP_FR_DEAD) {
			PPG(depth)--;
			continue;
		}
		pp_end_fn(top->ex, top->func, NULL, (top->flags & PP_FR_TRANSPARENT) != 0); /* pops the frame, so the loop ends */
	}
	/* open connect calls (a timeout during a connect): failed connects. The
	 * observer ends them itself (zend_observer_fcall_end_all) */
	while (pp_cfg.hook == PP_HOOK_EXECUTE && PPG(cdepth) > 0) {
		zend_execute_data *ex = (zend_execute_data *) PPG(conns)[PPG(cdepth) - 1].ex;
		pp_conn_end(ex, ex->func, NULL, PPG(cache) ? pp_resolve(ex->func)->conn : 0);
	}
	if (pp_cfg.hook == PP_HOOK_EXECUTE) {
		pp_client_abort_all();
	}
}

#if PHP_VERSION_ID >= 80000
static void pp_end(zend_execute_data *ex, zval *retval)
{
	pp_end_fn(ex, ex->func, retval, false);
}

/* handlers of an entrypoint that is not observed as a function */
static void pp_begin_ep(zend_execute_data *ex)
{
	if (entry_call(ex)) {
		pp_begin_impl(ex, true);
	}
}

static void pp_end_ep(zend_execute_data *ex, zval *retval)
{
	pp_end_fn(ex, ex->func, retval, true);
}

/* connect functions, curl transfer ends and client operations: hooked whether
 * or not they are observed as functions */
static void pp_begin_any(zend_execute_data *ex)
{
	const pp_centry *e = pp_resolve(ex->func);
	uint8_t query = e->query, conn = e->conn;
	bool observed = !(e->flags & PP_CE_EXCLUDED);
	if (query) {
		pp_client_begin(ex, query);
	}
	if (conn) {
		pp_conn_begin(ex);
	}
	if (observed) {
		pp_begin(ex);
	}
}

static void pp_end_any(zend_execute_data *ex, zval *retval)
{
	const pp_centry *e = pp_resolve(ex->func);
	uint8_t query = e->query, conn = e->conn;
	bool observed = !(e->flags & PP_CE_EXCLUDED);
	/* e may move from here: pp_end can grow the cache */
	if (observed) {
		pp_end(ex, retval);
	}
	if (conn) {
		pp_conn_end(ex, ex->func, retval, conn);
	}
	if (query) {
		pp_client_end(ex, retval);
	}
}

/* Called once per function per request (the engine clears the install state
 * at every request start); the answer itself comes from the process cache. */
static zend_observer_fcall_handlers pp_observer_init(zend_execute_data *ex)
{
	zend_observer_fcall_handlers none = {NULL, NULL};
	const zend_function *f = ex->func;

	if (!f->common.function_name) {
		return none; /* a file's or eval's top-level code, not a function */
	}
	if (!PPG(cache)) {
		return none;
	}
	const pp_centry *e = pp_resolve(f);
	if (UNEXPECTED(e->conn || e->query)) {
		return (zend_observer_fcall_handlers){pp_begin_any, pp_end_any};
	}
	if (e->flags & PP_CE_EXCLUDED) {
		/* not observed, but an entrypoint (a controller outside the app's
		 * code, an error controller): handlers for its entrypoint series only.
		 * Decided at its first call in the request, like every handler. */
		if (UNEXPECTED(pp_cfg.entrypoints) && entry_call(ex)) {
			return (zend_observer_fcall_handlers){pp_begin_ep, pp_end_ep};
		}
		return none;
	}
	return (zend_observer_fcall_handlers){pp_begin, pp_end};
}
#endif

/*
 * What the end of a call reads of its function, kept for the functions the
 * call itself can free: a closure released by its last call, and a closure
 * over a built-in, whose handler also clears the frame's func. The strings
 * are held; a bailout skips the release, and the request's memory goes then.
 */
static zend_always_inline void hold_function(zend_function *h, const zend_function *f)
{
	h->type = f->type;
	h->common.fn_flags = f->common.fn_flags;
	h->common.scope = f->common.scope;
	h->common.function_name = zend_string_copy(f->common.function_name);
	if (f->type == ZEND_USER_FUNCTION) {
		h->op_array.filename = zend_string_copy(f->op_array.filename);
		h->op_array.line_start = f->op_array.line_start;
	}
}

static zend_always_inline void release_function(zend_function *h)
{
	zend_string_release(h->common.function_name);
	if (h->type == ZEND_USER_FUNCTION) {
		zend_string_release(h->op_array.filename);
	}
}

static void (*prev_execute_ex)(zend_execute_data *ex);
#if PHP_VERSION_ID < 80000
static user_opcode_handler_t prev_exit_handler;
#endif

/* f is the function called, ef what its end reads: f itself, or its held copy */
static zend_always_inline void execute_user(zend_execute_data *ex, const zend_function *f, const zend_function *ef)
{
	const pp_centry *ce = pp_resolve(f);
	uint8_t query = ce->query;
	if (UNEXPECTED(query)) {
		/* a client library's operation (Predis, php-amqplib): ex is freed by the
		 * return, so its end matches by pointer only */
		zval tmp, *crv = NULL;
		ZVAL_UNDEF(&tmp);
		if (!(f->common.fn_flags & ZEND_ACC_GENERATOR)) {
			/* an unused result is freed by the return: keep it for the end */
			if (!ex->return_value) {
				ex->return_value = &tmp;
			}
			crv = ex->return_value;
		}
		bool observed = !(ce->flags & PP_CE_EXCLUDED);
		pp_client_begin(ex, query);
		if (observed) {
			pp_begin(ex);
		}
		prev_execute_ex(ex);
		if (observed) {
			pp_end_fn(ex, ef, crv == &tmp ? NULL : crv, false);
		}
		pp_client_end(ex, crv);
		zval_ptr_dtor(&tmp);
		return;
	}
	if (ce->flags & PP_CE_EXCLUDED) {
		if (UNEXPECTED(pp_cfg.entrypoints) && entry_call(ex)) {
			pp_begin_impl(ex, true); /* an entrypoint not observed as a function */
			prev_execute_ex(ex);
			pp_end_fn(ex, ef, NULL, true);
			return;
		}
		prev_execute_ex(ex);
		return;
	}
	/* the caller's slot, still valid after the return; NULL when the caller
	 * doesn't use the result, so output sizes count used results only. A
	 * generator's frame has the Generator object there, not a zval: never read
	 * it (the zval type would come from the object's handle number). */
	zval *rv = (f->common.fn_flags & ZEND_ACC_GENERATOR) ? NULL : ex->return_value;
	pp_begin(ex);
	prev_execute_ex(ex);         /* frees ex on return */
	pp_end_fn(ex, ef, rv, false);
}

/* apart, so that only closures pay the copy's room on the C stack */
static zend_never_inline void execute_closure(zend_execute_data *ex, const zend_function *f)
{
	zend_function held;
	hold_function(&held, f);
	execute_user(ex, f, &held);
	release_function(&held);
}

#if PHP_VERSION_ID < 80300 /* later engines check it themselves (zend.max_allowed_stack_size) */
/*
 * Where this thread's C stack ends, for the check in pp_execute_ex. The last
 * sixteenth is kept for what the deepest call still does: built-in functions,
 * the error handler, destructors. Unknown (an unlimited stack, an unknown
 * thread, not Linux): no check, reserve 0.
 */
static void stack_bounds(void)
{
	PPG(stack_reserve) = 0;
#ifdef __linux__
	uintptr_t here = (uintptr_t) __builtin_frame_address(0), lo = 0;
	size_t size = 0;
	struct rlimit rl;
	/* the main thread's stack grows down to RLIMIT_STACK below its top page,
	 * where the kernel puts the program's file name */
	uintptr_t top = ((uintptr_t) getauxval(AT_EXECFN) + 4096) & ~(uintptr_t) 4095;
	if (getrlimit(RLIMIT_STACK, &rl) == 0 && rl.rlim_cur != RLIM_INFINITY && rl.rlim_cur < top) {
		size = (size_t) rl.rlim_cur;
		lo = top - size;
	}
	if (!size || here < lo || here >= top) {
		size = 0;
#ifdef ZTS /* a thread's stack: libpthread is linked only into thread-safe builds */
		pthread_attr_t attr;
		void *addr;
		if (pthread_getattr_np(pthread_self(), &attr) == 0) {
			if (pthread_attr_getstack(&attr, &addr, &size) == 0) {
				lo = (uintptr_t) addr;
			}
			pthread_attr_destroy(&attr);
		}
		if (here < lo || here - lo >= size) {
			size = 0;
		}
#endif
	}
	PPG(stack_lo) = lo;
	PPG(stack_reserve) = size / 16;
#endif
}

static zend_never_inline void stack_exhausted(void)
{
	PPG(stack_reserve) /= 2; /* the error's own calls run in the reserve; whole again at the next request */
	zend_error(E_ERROR, "Maximum call stack size reached: with php_prometheus on this PHP version, "
		"each nested call uses the C stack (ulimit -s). Infinite recursion?");
}
#endif

/*
 * Every user function call (and each generator resume) when zend_execute_ex is
 * replaced: the compiler then emits ZEND_DO_FCALL, which calls through it,
 * instead of ZEND_DO_UCALL, which would enter the function in the same VM
 * loop. A file's top-level code comes here too, without a function name.
 */
static void pp_execute_ex(zend_execute_data *ex)
{
#if PHP_VERSION_ID < 80300
	/* each PHP call is C stack here: end a runaway recursion as a PHP error, as
	 * memory_limit would without the wrapper, before the stack's end kills the
	 * process. One comparison: true only inside the last part of this stack,
	 * so a coroutine's own stack (Swoole) never matches. */
	if (UNEXPECTED((uintptr_t) __builtin_frame_address(0) - PPG(stack_lo) < PPG(stack_reserve))) {
		stack_exhausted();
	}
#endif
	const zend_function *f = ex->func;
	/* a generator function's own call only creates the Generator: its body
	 * runs in the resumes, whose frames carry ZEND_CALL_GENERATOR (as on 8.x,
	 * each resume is one observation). A __call or __callStatic trampoline is
	 * freed by its own call, which runs the magic method through here again:
	 * that call is the one observed, as with the Observer API. */
	if (!f->common.function_name || !PPG(cache)
			|| (f->common.fn_flags & ZEND_ACC_CALL_VIA_TRAMPOLINE)
#ifdef ZEND_CALL_GENERATOR /* 7.1+; 7.0 creates the Generator without entering the function */
			|| ((f->common.fn_flags & ZEND_ACC_GENERATOR) && !(ZEND_CALL_INFO(ex) & ZEND_CALL_GENERATOR))
#endif
			) {
		prev_execute_ex(ex);
		return;
	}
	if (UNEXPECTED(f->common.fn_flags & ZEND_ACC_CLOSURE)) {
		execute_closure(ex, f);
	} else {
		execute_user(ex, f, f);
	}
}

#if PHP_VERSION_ID < 80000
/* exit() bails out without an exception on 7.x: end the open calls first */
static int pp_exit_handler(zend_execute_data *ex)
{
	if (PPG(cache)) {
		pp_abort_all();
	}
	return prev_exit_handler ? prev_exit_handler(ex) : ZEND_USER_OPCODE_DISPATCH;
}
#endif

static void (*prev_execute_internal)(zend_execute_data *ex, zval *rv);

static void pp_execute_internal(zend_execute_data *ex, zval *rv)
{
	/* the engine's nameless dummy, zend_pass_function: `new` with arguments
	 * on a class without a constructor runs it to free them */
	if (!PPG(cache) || !ex->func->common.function_name) {
		goto passthrough;
	}
	const pp_centry *e = pp_resolve(ex->func);
	uint8_t conn = e->conn, query = e->query;
	zend_function held;
	if (UNEXPECTED(conn || query)) {
		hold_function(&held, ex->func);
		bool observed = !(e->flags & PP_CE_EXCLUDED);
		if (query) {
			pp_client_begin(ex, query);
		}
		if (conn) {
			pp_conn_begin(ex);
		}
		if (observed) {
			pp_begin(ex);
		}
		if (prev_execute_internal) {
			prev_execute_internal(ex, rv);
		} else {
			execute_internal(ex, rv);
		}
		if (observed) {
			pp_end_fn(ex, &held, rv, false);
		}
		if (conn) {
			pp_conn_end(ex, &held, rv, conn);
		}
		if (query) {
			pp_client_end(ex, rv);
		}
		release_function(&held);
		return;
	}
	if (e->flags & PP_CE_EXCLUDED) {
		goto passthrough;
	}
	hold_function(&held, ex->func);
	pp_begin(ex);
	if (prev_execute_internal) {
		prev_execute_internal(ex, rv);
	} else {
		execute_internal(ex, rv);
	}
	/* a bailout inside skips this; the stack is reset at request end */
	pp_end_fn(ex, &held, rv, false);
	release_function(&held);
	return;

passthrough:
	if (prev_execute_internal) {
		prev_execute_internal(ex, rv);
	} else {
		execute_internal(ex, rv);
	}
}

static bool internal_hooked, execute_hooked;

static void hook_internal(void)
{
	prev_execute_internal = zend_execute_internal;
	zend_execute_internal = pp_execute_internal;
	internal_hooked = true;
}

void pp_hooks_register(void)
{
#if PHP_VERSION_ID >= 80000
	if (pp_cfg.hook == PP_HOOK_OBSERVER) {
		/* must run in MINIT: observers are fixed at zend_observer_post_startup */
		zend_observer_fcall_register(pp_observer_init);
#if PHP_VERSION_ID < 80200
		hook_internal();
#endif
		return;
	}
#endif
	prev_execute_ex = zend_execute_ex;
	zend_execute_ex = pp_execute_ex;
	execute_hooked = true;
#if PHP_VERSION_ID < 80000
	prev_exit_handler = zend_get_user_opcode_handler(ZEND_EXIT);
	zend_set_user_opcode_handler(ZEND_EXIT, pp_exit_handler);
#endif
	hook_internal();
}

void pp_hooks_unregister(void)
{
	if (execute_hooked && zend_execute_ex == pp_execute_ex) {
		zend_execute_ex = prev_execute_ex;
	}
#if PHP_VERSION_ID < 80000
	if (execute_hooked && zend_get_user_opcode_handler(ZEND_EXIT) == pp_exit_handler) {
		zend_set_user_opcode_handler(ZEND_EXIT, prev_exit_handler);
	}
#endif
	if (internal_hooked && zend_execute_internal == pp_execute_internal) {
		zend_execute_internal = prev_execute_internal;
	}
	execute_hooked = internal_hooked = false;
}

/*
 * Memory a thread may need but mostly won't touch: mapped, not written, so
 * its pages cost nothing until used. calloc() can't promise that: from the
 * heap it writes every byte to zero it.
 */
void *pp_lazy_alloc(size_t size)
{
	void *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	return p == MAP_FAILED ? NULL : p;
}

void pp_lazy_free(void *p, size_t size)
{
	if (p) {
		munmap(p, size);
	}
}

#define PP_CACHE_FIRST 1024 /* name cache entries at first: it doubles as functions are seen */

/* Per-thread memory, allocated at the thread's first request, never per call. */
int pp_thread_alloc(void)
{
#if PHP_VERSION_ID < 80300
	if (pp_cfg.hook == PP_HOOK_EXECUTE) {
		stack_bounds(); /* every request: the limit can change, and the whole reserve is back */
	}
#endif
	if (PPG(frames)) {
		return SUCCESS;
	}
	PPG(frames) = pp_lazy_alloc((size_t) pp_cfg.max_stack * sizeof(pp_frame)); /* used only as deep as calls go */
	PPG(cache) = pecalloc(PP_CACHE_FIRST, sizeof(pp_centry), 1);
	if (!PPG(frames) || !PPG(cache)) {
		pp_thread_free();
		return FAILURE;
	}
	pp_crash_thread();
	PPG(cache_mask) = PP_CACHE_FIRST - 1;
	PPG(cache_used) = 0;
	PPG(cap) = pp_cfg.max_stack;
	PPG(depth) = 0;
	PPG(rng) = (2463534242u ^ (uint32_t) (uintptr_t) PPG(frames)) | 1;
	if (pp_hdr && pp_runs) {
		PPG(owner) = __atomic_add_fetch(&pp_hdr->owner_seq, 1, __ATOMIC_RELAXED);
		PPG(nrunning) = 0;
	}
	if (pp_cfg.flush_ns && pp_hdr) {
		/* packed: only as many deltas as slots counted in between flushes */
		delta_size = pp_cfg.buckets || pp_cfg.entry_histogram ? sizeof(pp_delta) : offsetof(pp_delta, n.buckets);
		PPG(deltas) = pp_lazy_alloc((size_t) pp_hdr->nslots * delta_size);
		PPG(didx) = pp_lazy_alloc((size_t) pp_hdr->nslots * sizeof(uint32_t));
		PPG(ndirty) = 0;
		PPG(flush_at) = pp_mono_ns() + pp_cfg.flush_ns;
		PPG(delta_pid) = (int) getpid();
	}
	return SUCCESS;
}

void pp_thread_free(void)
{
	pp_crash_thread_free();
	pp_conn_free();
	if (PPG(deltas)) {
		pp_flush(); /* a ZTS thread ending (FrankenPHP); no-op once the block is unmapped */
		pp_lazy_free(PPG(deltas), (size_t) pp_hdr->nslots * delta_size);
		pp_lazy_free(PPG(didx), (size_t) pp_hdr->nslots * sizeof(uint32_t));
		PPG(deltas) = NULL;
		PPG(didx) = NULL;
		PPG(ndirty) = 0;
	}
	pp_client_free();
	pp_lazy_free(PPG(frames), (size_t) pp_cfg.max_stack * sizeof(pp_frame));
	PPG(frames) = NULL;
	if (PPG(cache)) {
		pefree(PPG(cache), 1);
		PPG(cache) = NULL;
	}
}
