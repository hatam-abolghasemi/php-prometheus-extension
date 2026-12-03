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

#if PHP_VERSION_ID >= 80000
#include "zend_observer.h"
#endif
#include "zend_exceptions.h"

static zend_always_inline uint64_t now_ns(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts); /* vDSO on Linux: no syscall */
	return (uint64_t) ts.tv_sec * 1000000000u + (uint64_t) ts.tv_nsec;
}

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
 * excluded function) are skipped.
 */
static zend_always_inline int32_t find_parent(const zend_execute_data *ex)
{
	const pp_frame *fr = PPG(frames);
	uint32_t d = PPG(depth);
	const zend_execute_data *p = ex->prev_execute_data;

	/* the whole stack is searched: with interleaved coroutines a frame's own
	 * caller can sit below other coroutines' frames. Normally it is the top. */
	for (int hop = 0; p && hop < 8; hop++, p = p->prev_execute_data) {
		for (uint32_t i = d; i > 0; i--) {
			if (fr[i - 1].ex == p && !(fr[i - 1].flags & PP_FR_DEAD)) {
				return (int32_t) (i - 1);
			}
		}
	}
	return -1;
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

static void pp_begin(zend_execute_data *ex)
{
	/* a call starting means execution goes on: no bailout in progress */
	PPG(bailing) = false;

	if (UNEXPECTED(*pp_fork_flag == 0)
			&& __atomic_exchange_n(pp_fork_flag, 1, __ATOMIC_RELAXED) == 0) {
		/* first call in this process; the exchange lets only one of the
		 * threads that start at once (FrankenPHP worker mode) register it */
		pp_shm_register_pid();
	} else if (!pp_fork_flag_wipes && UNEXPECTED(++PPG(calls_since_pid_check) == 0x10000)) {
		PPG(calls_since_pid_check) = 0;
		pp_shm_register_pid(); /* no WIPEONFORK: catch forks now and then */
	}

	if (UNEXPECTED(PPG(depth) >= PPG(cap))) {
		return; /* counted at end as untimed */
	}

	int32_t parent = find_parent(ex);
	pp_frame *fr = PPG(frames);
	pp_frame *f = &fr[PPG(depth)++];
	bool timed;

	f->ex = ex;
	f->func = ex->func;
	f->parent = parent;
	f->flags = 0;
	f->child_ns = 0;
	f->child_cpu = 0;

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
	}

	if (timed) {
		f->flags |= PP_FR_TIMED;
		f->in_bytes = pp_cfg.collect_sizes ? arg_bytes(ex) : 0;
		if (pp_cfg.collect_cpu) {
			f->cpu0 = cpu_ns();
		}
		f->start_ns = now_ns();
	}
}

static zend_always_inline void observe(pp_slot *s, uint64_t ns)
{
	pp_add(&s->timed, 1);
	pp_add(&s->sum_ns, ns);
	if (pp_cfg.last_duration) {
		__atomic_store_n(&s->last_ns, ns, __ATOMIC_RELAXED);
	}
	if (pp_cfg.buckets) { /* off by default: histograms are opt-in */
		uint32_t b = 0, nb = pp_cfg.nbounds;
		while (b < nb && ns > pp_cfg.bounds_ns[b]) {
			b++;
		}
		pp_add(&s->buckets[b], 1);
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
	e->slot = pp_claim_for(f, e->cat);
	e->gen = (uint16_t) __atomic_load_n(&pp_slots[e->slot].gen, __ATOMIC_RELAXED);
	return &pp_slots[e->slot];
}

/* matched by the frame pointer only: on 7.4 the frame is gone, func is from begin */
static void pp_end_fn(const zend_execute_data *ex, const zend_function *func, zval *retval)
{
	uint64_t end = 0;
	pp_frame *fr = PPG(frames);
	uint32_t d = PPG(depth);
	int32_t i = -1;

	for (uint32_t k = d; k > 0; k--) {
		if (fr[k - 1].ex == ex && !(fr[k - 1].flags & PP_FR_DEAD)) {
			i = (int32_t) (k - 1);
			break;
		}
	}
	if (i >= 0 && (fr[i].flags & PP_FR_TIMED)) {
		end = now_ns();
	}

	uint8_t status = outcome();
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
			pp_add(&slot_of(e, func)->calls[status], 1);
		}
		pp_add(&pp_hdr->untimed_calls, 1);
		return;
	}

	pp_frame *f = &fr[i];
	int32_t parent = f->parent;
	uint64_t dur = 0, cpu = 0, peak = 0, retained = 0;

	if (f->flags & PP_FR_TIMED) {
		dur = end - f->start_ns;
		if (pp_cfg.collect_cpu) {
			cpu = cpu_ns() - f->cpu0;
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
	}

	if (!(pp_cfg.mode == PP_MODE_LEAF && (f->flags & PP_FR_HAD_CHILD))) {
		s = slot_of(e, func);
		pp_add(&s->calls[status], 1);
		if (f->flags & PP_FR_TIMED) {
			if (pp_cfg.mode == PP_MODE_SELF) {
				dur = dur > f->child_ns ? dur - f->child_ns : 0;
				cpu = cpu > f->child_cpu ? cpu - f->child_cpu : 0;
			}
			observe(s, dur);
			if (pp_cfg.collect_cpu) {
				pp_add(&s->cpu_ns, cpu);
			}
			if (pp_cfg.collect_memory) {
				pp_add(&s->mem_peak, peak);
				pp_add(&s->mem_retained, retained);
			}
			if (pp_cfg.collect_sizes) {
				pp_add(&s->in_bytes, f->in_bytes);
				pp_add(&s->out_bytes, retval ? zval_bytes(retval) : 0);
			}
		}
	}

	/* pop; a frame ended below the top (another coroutine's) is dropped once
	 * everything above it has ended */
	if ((uint32_t) i == d - 1) {
		d--;
		while (d && (fr[d - 1].flags & PP_FR_DEAD)) {
			d--;
		}
		PPG(depth) = d;
	} else {
		f->flags |= PP_FR_DEAD;
	}
}

static void pp_end(zend_execute_data *ex, zval *retval)
{
	pp_end_fn(ex, ex->func, retval);
}

void pp_abort_all(void)
{
	PPG(bailing) = true; /* outcome(): abort */
	while (PPG(frames) && PPG(depth) > 0) {
		pp_frame *top = &PPG(frames)[PPG(depth) - 1];
		if (top->flags & PP_FR_DEAD) {
			PPG(depth)--;
			continue;
		}
		pp_end_fn(top->ex, top->func, NULL); /* pops it */
	}
}

#if PHP_VERSION_ID >= 80000
/* Called once per function per request (the engine clears the install state
 * at every request start); the answer itself comes from the process cache. */
static zend_observer_fcall_handlers pp_observer_init(zend_execute_data *ex)
{
	zend_observer_fcall_handlers none = {NULL, NULL};
	const zend_function *f = ex->func;

	if (!f->common.function_name) {
		return none; /* a file's or eval's top-level code, not a function */
	}
	if (!PPG(cache) || (pp_resolve(f)->flags & PP_CE_EXCLUDED)) {
		return none;
	}
	return (zend_observer_fcall_handlers){pp_begin, pp_end};
}
#endif

static void (*prev_execute_ex)(zend_execute_data *ex);
#if PHP_VERSION_ID < 80000
static user_opcode_handler_t prev_exit_handler;
#endif

/*
 * Every user function call (and each generator resume) when zend_execute_ex is
 * replaced: the compiler then emits ZEND_DO_FCALL, which calls through it,
 * instead of ZEND_DO_UCALL, which would enter the function in the same VM
 * loop. A file's top-level code comes here too, without a function name.
 */
static void pp_execute_ex(zend_execute_data *ex)
{
	const zend_function *f = ex->func;
	/* a generator function's own call only creates the Generator: its body
	 * runs in the resumes, whose frames carry ZEND_CALL_GENERATOR (as on 8.x,
	 * each resume is one observation) */
	if (!f->common.function_name || !PPG(cache)
#ifdef ZEND_CALL_GENERATOR /* 7.1+; 7.0 creates the Generator without entering the function */
			|| ((f->common.fn_flags & ZEND_ACC_GENERATOR) && !(ZEND_CALL_INFO(ex) & ZEND_CALL_GENERATOR))
#endif
			|| (pp_resolve(f)->flags & PP_CE_EXCLUDED)) {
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
	pp_end_fn(ex, f, rv);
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
	if (!PPG(cache) || (pp_resolve(ex->func)->flags & PP_CE_EXCLUDED)) {
		goto passthrough;
	}
	pp_begin(ex);
	if (prev_execute_internal) {
		prev_execute_internal(ex, rv);
	} else {
		execute_internal(ex, rv);
	}
	/* a bailout inside skips this; the stack is reset at request end */
	pp_end(ex, rv);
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

static uint32_t pow2_at_least(uint32_t v)
{
	uint32_t p = 1;
	while (p < v) {
		p <<= 1;
	}
	return p;
}

/* Per-thread memory, allocated at the thread's first request, never per call. */
int pp_thread_alloc(void)
{
	if (PPG(frames)) {
		return SUCCESS;
	}
	uint32_t entries = pow2_at_least(pp_cfg.max_functions * 4 < 4096 ? 4096 : pp_cfg.max_functions * 4);
	PPG(frames) = pecalloc(pp_cfg.max_stack, sizeof(pp_frame), 1);
	PPG(cache) = pecalloc(entries, sizeof(pp_centry), 1);
	PPG(cache_mask) = entries - 1;
	PPG(cap) = pp_cfg.max_stack;
	PPG(depth) = 0;
	PPG(rng) = (2463534242u ^ (uint32_t) (uintptr_t) PPG(frames)) | 1;
	return SUCCESS;
}

void pp_thread_free(void)
{
	if (PPG(frames)) {
		pefree(PPG(frames), 1);
		pefree(PPG(cache), 1);
		PPG(frames) = NULL;
		PPG(cache) = NULL;
	}
}
