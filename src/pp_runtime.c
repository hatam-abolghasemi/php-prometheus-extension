/*
 * Runtime counters: errors, garbage collection, autoloading.
 *
 * Each hook is an engine function pointer or observer. Pointers are chained:
 * the previous value is saved and called, so other extensions wrapping the
 * same pointer keep working in any load order. PHP 7 has neither the error
 * observer nor zend_autoload: errors go through zend_error_cb, autoloading
 * through the handler of spl_autoload_call, which spl_autoload_register()
 * makes the engine's autoloader.
 */
#include "pp.h"

#include <string.h>
#include <time.h>

#if PHP_VERSION_ID >= 80000
#include "zend_observer.h"
#endif
#include "zend_gc.h"
#include "zend_execute.h"

static int (*prev_gc)(void);
#if PHP_VERSION_ID >= 80000
static zend_class_entry *(*prev_autoload)(zend_string *name, zend_string *lc_name);
static void (*prev_error_cb8)(int type, zend_string *file, const uint32_t line, zend_string *msg);
#else
#if PHP_VERSION_ID < 70200
typedef void (*zif_handler)(INTERNAL_FUNCTION_PARAMETERS);
#endif
static zif_handler prev_autoload_call;
static void (*prev_error_cb)(int type, const char *file, const uint32_t line, const char *format, va_list args);
#endif

static const char *level_names[15] = {
	"error", "warning", "parse", "notice", "core_error", "core_warning",
	"compile_error", "compile_warning", "user_error", "user_warning", "user_notice",
	"strict", "recoverable_error", "deprecated", "user_deprecated",
};

size_t pp_entry_label(char *out, size_t room)
{
	uint32_t eslot = PP_NO_SLOT;
	for (uint32_t d = PPG(frames) ? PPG(depth) : 0; d > 0; d--) {
		const pp_frame *f = &PPG(frames)[d - 1];
		if (!(f->flags & PP_FR_DEAD)) {
			eslot = f->eslot;
			break;
		}
	}
	if (eslot == PP_NO_SLOT) {
		return 0;
	}
	const char *n = eslot == PP_EP_OTHER ? "other" : pp_slots[eslot].name;
	size_t el = eslot == PP_EP_OTHER ? 5 : pp_slots[eslot].name_len;
	if (el > room) {
		el = room;
	}
	memcpy(out, n, el);
	return el;
}

/* one more of an error named in the function table; not counted when that is full */
static void count_named_error(const char *name, size_t len)
{
	uint64_t h = pp_fnv1a(name, len);
	pp_errc *e = &PPG(errs)[pp_mix(h) % PP_ERR_CACHE];
	if (e->hash != h || (e->retry_ns ? pp_mono_ns() >= e->retry_ns
			: __atomic_load_n(&pp_slots[e->slot].gen, __ATOMIC_RELAXED) != e->gen)) {
		e->slot = pp_shm_claim(name, len, 0, PP_KIND_EP_ERR);
		e->gen = __atomic_load_n(&pp_slots[e->slot].gen, __ATOMIC_RELAXED);
		e->retry_ns = e->slot < PP_FIRST_NAMED ? pp_mono_ns() + PP_ERR_RETRY_NS : 0;
		e->hash = h;
	}
	if (!e->retry_ns) {
		pp_add(&pp_slots[e->slot].calls[0], 1);
	}
}

/* entrypoint_errors: the error's level in the entrypoint that raised it ("" outside any) */
static void count_entry_error(int bit)
{
	char name[PP_NAME_MAX + 1];
	size_t len = strlen(level_names[bit]);
	memcpy(name, level_names[bit], len);
	name[len++] = PP_LABEL_SEP;
	len += pp_entry_label(name + len, PP_NAME_MAX - len);
	count_named_error(name, len); /* no room: counted in php_errors_total only */
}

/*
 * entrypoint_exceptions: the class of the exception that escaped an
 * entrypoint's call, counted in an EP_ERR slot named "\x1eClass\x1fentrypoint",
 * so it needs no slot kind of its own and is bounded like the errors. When
 * the table is full it is not counted here; the call still counts as
 * status="exception" in php_entrypoint_calls_total.
 */
void pp_count_entry_exception(uint32_t eslot)
{
	const zend_object *exc = EG(exception);
	if (!exc || eslot == PP_NO_SLOT) {
		return;
	}
	char name[PP_NAME_MAX + 1];
	size_t len = 0;
	name[len++] = PP_EXC_MARK;
	const zend_class_entry *ce = exc->ce;
	const char *cn = ZSTR_VAL(ce->name);
	size_t cl = ZSTR_LEN(ce->name), room = PP_NAME_MAX / 2;
	const char *tail = "";
	if (ce->ce_flags & ZEND_ACC_ANON_CLASS) {
		/* PHP 8 names it "Parent@anonymous\0<file>:<line>$n": up to the NUL.
		 * PHP 7 names every one "class@anonymous\0...": name it after its
		 * parent, as PHP 8 does, so the label is the same on both */
		cl = strnlen(cn, cl);
#if PHP_VERSION_ID < 80000
		if (ce->parent) {
			cn = ZSTR_VAL(ce->parent->name);
			cl = ZSTR_LEN(ce->parent->name);
			tail = "@anonymous";
			room -= 10;
		}
#endif
	}
	if (cl > room) {
		cl = room;
	}
	memcpy(name + len, cn, cl);
	len += cl;
	memcpy(name + len, tail, strlen(tail));
	len += strlen(tail);
	name[len++] = PP_LABEL_SEP;
	const char *n = eslot == PP_EP_OTHER ? "other" : pp_slots[eslot].name;
	size_t el = eslot == PP_EP_OTHER ? 5 : pp_slots[eslot].name_len;
	if (el > PP_NAME_MAX - len) {
		el = PP_NAME_MAX - len;
	}
	memcpy(name + len, n, el);
	len += el;
	count_named_error(name, len);
}

/*
 * Notified for every error raised, before error_reporting, @ and user error
 * handlers apply (zend_error_impl), so this counts errors raised, including
 * suppressed ones and ones a framework turns into exceptions.
 */
static void count_error(int type)
{
	int t = type & E_ALL;
	if (t == 0 || !pp_hdr) { /* observers can't be removed: errors after MSHUTDOWN land here */
		return;
	}
	pp_add(&pp_hdr->errors[__builtin_ctz((unsigned) t)], 1);
	if (UNEXPECTED(pp_cfg.entry_errors) && __builtin_ctz((unsigned) t) < 15) {
		count_entry_error(__builtin_ctz((unsigned) t));
	}

	/* these always bail out: the frames still open will be ended by
	 * zend_observer_fcall_end_all() and must be recorded as "abort".
	 * E_USER_ERROR can be handled by a user handler; then the next call that
	 * starts clears the flag. */
	if (t & (E_ERROR | E_CORE_ERROR | E_COMPILE_ERROR | E_PARSE | E_USER_ERROR)) {
		PPG(bailing) = true;
	}
}

#if PHP_VERSION_ID >= 80000
static void pp_error_cb(int type, zend_string *file, uint32_t line, zend_string *msg)
{
	(void) file;
	(void) line;
	(void) msg;
	count_error(type);
}

/*
 * The execute backend on 8.x (pp_hooks.c): a fatal error bails out past the
 * zend_execute_ex wrappers, so their ends never run; end the open calls here,
 * as abort. Called after the error observer above (which set bailing) and only
 * for errors that reach PHP's own handler, so an E_USER_ERROR a user handler
 * took does not end anything.
 */
static void pp_error_cb_execute(int type, zend_string *file, const uint32_t line, zend_string *msg)
{
	if (pp_hdr && PPG(bailing) && PPG(cache)) {
		pp_abort_all();
	}
	prev_error_cb8(type, file, line, msg);
}
#else
/*
 * 7.x: called for errors that reach PHP's own handler: all fatal ones, and
 * others unless a user error handler took them (it runs first and, when it
 * returns anything but false, the engine stops there). A fatal error bails
 * out right after this, past the call wrappers, so the open calls are ended
 * here, as abort, before passing it on.
 */
static void pp_error_cb74(int type, const char *file, const uint32_t line, const char *format, va_list args)
{
	count_error(type);
	if (pp_hdr && PPG(bailing) && PPG(cache)) {
		pp_abort_all();
	}
	prev_error_cb(type, file, line, format, args);
}
#endif

/* Automatic collection calls the same pointer: gc_adjust_threshold(gc_collect_cycles()) */
static int pp_gc(void)
{
#if PHP_VERSION_ID >= 70300
	zend_gc_status before, after;
	zend_gc_get_status(&before);
	int collected = prev_gc();
	zend_gc_get_status(&after);
	pp_add(&pp_hdr->gc_runs, after.runs - before.runs);
#else
	uint32_t before = GC_G(gc_runs);
	int collected = prev_gc();
	pp_add(&pp_hdr->gc_runs, GC_G(gc_runs) - before);
#endif
	if (collected > 0) {
		pp_add(&pp_hdr->gc_collected, (uint64_t) collected);
	}
	return collected;
}

#if PHP_VERSION_ID >= 80000
static zend_class_entry *pp_autoload(zend_string *name, zend_string *lc_name)
{
	uint64_t t0 = pp_mono_ns();
	zend_class_entry *ce = prev_autoload(name, lc_name);
	pp_add(&pp_hdr->autoload_calls, 1);
	pp_add(&pp_hdr->autoload_ns, pp_mono_ns() - t0);
	return ce;
}
#else
static ZEND_NAMED_FUNCTION(pp_autoload_call)
{
	uint64_t t0 = pp_mono_ns();
	prev_autoload_call(INTERNAL_FUNCTION_PARAM_PASSTHRU);
	pp_add(&pp_hdr->autoload_calls, 1);
	pp_add(&pp_hdr->autoload_ns, pp_mono_ns() - t0);
}

static zend_internal_function *autoload_call_fn(void)
{
	zend_function *f = zend_hash_str_find_ptr(CG(function_table), "spl_autoload_call",
		sizeof("spl_autoload_call") - 1);
	return f && f->type == ZEND_INTERNAL_FUNCTION ? &f->internal_function : NULL;
}
#endif

void pp_runtime_register(void)
{
#if PHP_VERSION_ID >= 80000
	zend_observer_error_register(pp_error_cb);
	if (pp_cfg.hook == PP_HOOK_EXECUTE) {
		prev_error_cb8 = zend_error_cb;
		zend_error_cb = pp_error_cb_execute;
	}
#else
	prev_error_cb = zend_error_cb;
	zend_error_cb = pp_error_cb74;
#endif

	prev_gc = gc_collect_cycles;
	gc_collect_cycles = pp_gc;

#if PHP_VERSION_ID >= 80000
	/* set by SPL's MINIT; the module depends on spl, so SPL ran first */
	if (zend_autoload) {
		prev_autoload = zend_autoload;
		zend_autoload = pp_autoload;
	}
#else
	/* registered by SPL's MINIT, which ran first: the module depends on spl */
	zend_internal_function *f = autoload_call_fn();
	if (f) {
		prev_autoload_call = f->handler;
		f->handler = pp_autoload_call;
	}
#endif
}

void pp_runtime_unregister(void)
{
	if (gc_collect_cycles == pp_gc) {
		gc_collect_cycles = prev_gc;
	}
#if PHP_VERSION_ID >= 80000
	if (zend_autoload == pp_autoload) {
		zend_autoload = prev_autoload;
	}
	if (zend_error_cb == pp_error_cb_execute) {
		zend_error_cb = prev_error_cb8;
	}
#else
	if (zend_error_cb == pp_error_cb74) {
		zend_error_cb = prev_error_cb;
	}
	zend_internal_function *f = autoload_call_fn();
	if (f && f->handler == pp_autoload_call) {
		f->handler = prev_autoload_call;
	}
#endif
}
