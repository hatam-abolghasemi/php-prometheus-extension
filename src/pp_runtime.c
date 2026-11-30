/*
 * Runtime counters: errors, garbage collection, autoloading.
 *
 * Each hook is an engine function pointer or observer that exists in PHP 8.1
 * through 8.4. Pointers are chained: the previous value is saved and called,
 * so other extensions wrapping the same pointer keep working in any load order.
 */
#include "pp.h"

#include <time.h>

#include "zend_observer.h"
#include "zend_gc.h"
#include "zend_execute.h"

static int (*prev_gc)(void);
static zend_class_entry *(*prev_autoload)(zend_string *name, zend_string *lc_name);

static uint64_t now_ns(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t) ts.tv_sec * 1000000000u + (uint64_t) ts.tv_nsec;
}

/*
 * Notified for every error raised, before error_reporting, @ and user error
 * handlers apply (zend_error_impl), so this counts errors raised, including
 * suppressed ones and ones a framework turns into exceptions.
 */
static void pp_error_cb(int type, zend_string *file, uint32_t line, zend_string *msg)
{
	(void) file;
	(void) line;
	(void) msg;
	int t = type & E_ALL;
	if (t == 0 || !pp_hdr) { /* observers can't be removed: errors after MSHUTDOWN land here */
		return;
	}
	pp_add(&pp_hdr->errors[__builtin_ctz((unsigned) t)], 1);

	/* these always bail out: the frames still open will be ended by
	 * zend_observer_fcall_end_all() and must be recorded as "abort".
	 * E_USER_ERROR can be handled by a user handler; then the next call that
	 * starts clears the flag. */
	if (t & (E_ERROR | E_CORE_ERROR | E_COMPILE_ERROR | E_PARSE | E_USER_ERROR)) {
		PPG(bailing) = true;
	}
}

/* Automatic collection calls the same pointer: gc_adjust_threshold(gc_collect_cycles()) */
static int pp_gc(void)
{
	zend_gc_status before, after;
	zend_gc_get_status(&before);
	int collected = prev_gc();
	zend_gc_get_status(&after);
	pp_add(&pp_hdr->gc_runs, after.runs - before.runs);
	if (collected > 0) {
		pp_add(&pp_hdr->gc_collected, (uint64_t) collected);
	}
	return collected;
}

static zend_class_entry *pp_autoload(zend_string *name, zend_string *lc_name)
{
	uint64_t t0 = now_ns();
	zend_class_entry *ce = prev_autoload(name, lc_name);
	pp_add(&pp_hdr->autoload_calls, 1);
	pp_add(&pp_hdr->autoload_ns, now_ns() - t0);
	return ce;
}

void pp_runtime_register(void)
{
	zend_observer_error_register(pp_error_cb);

	prev_gc = gc_collect_cycles;
	gc_collect_cycles = pp_gc;

	/* set by SPL's MINIT; the module depends on spl, so SPL ran first */
	if (zend_autoload) {
		prev_autoload = zend_autoload;
		zend_autoload = pp_autoload;
	}
}

void pp_runtime_unregister(void)
{
	if (gc_collect_cycles == pp_gc) {
		gc_collect_cycles = prev_gc;
	}
	if (zend_autoload == pp_autoload) {
		zend_autoload = prev_autoload;
	}
}
