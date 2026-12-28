/*
 * Errors worth a line in the logs, each once.
 *
 * Mainly: one line on standard error when a PHP process dies on a signal (SIGSEGV,
 * SIGBUS, SIGFPE, SIGILL, SIGABRT), with the code it was running.
 *
 * The dying process writes a record into the shared block and wakes the
 * listener, which writes the line: a php-fpm worker's own standard error goes
 * to /dev/null by default, and only one process sees every crash of the
 * group, so repeats become a count instead of a line each. Without a listener,
 * and in the CLI, whose container may end with it, the process writes the
 * first line itself.
 *
 * The signal still does what it did: the default action follows, so the exit
 * status, the core dump and the process manager's own log line are unchanged.
 * A signal something else already handles (Go in FrankenPHP, Apache, a
 * sanitizer) is left alone.
 *
 * Everything the handler calls is async-signal-safe. It reads engine memory
 * that the crash may have damaged, so a fault inside it is caught and that
 * piece of the line is left out.
 */
#include "pp_listener.h"

#include <setjmp.h>
#include <signal.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "php_prometheus.h"

#define ALT_STACK (64 * 1024) /* mapped per thread, touched only by a crash */
#define REPEAT_MS 600000      /* repeats of a line already written: one count per this long */
#define STALE_MS  1000        /* a record its process never finished is written as it is */

static const int signals[] = {SIGSEGV, SIGBUS, SIGFPE, SIGILL, SIGABRT};
#define NSIGNALS (sizeof(signals) / sizeof(signals[0]))

static bool        installed[NSIGNALS];
static int         wake_fd = -1;
static uint32_t    entered;          /* the crash being recorded: one per process */
static __thread bool reading;        /* this thread is reading memory that may be damaged */
static __thread sigjmp_buf unreadable;

static const char *signal_name(int sig)
{
	switch (sig) {
		case SIGSEGV: return "SIGSEGV";
		case SIGBUS:  return "SIGBUS";
		case SIGFPE:  return "SIGFPE";
		case SIGILL:  return "SIGILL";
		case SIGABRT: return "SIGABRT";
		default:      return "signal";
	}
}

/* names come from the application's code: nothing in them may break the line */
static void o_name(out_t *o, const char *s)
{
	for (; *s; s++) {
		char c = (unsigned char) *s < 0x20 || *s == 0x7f ? '?' : *s;
		o_mem(o, &c, 1);
	}
}

static void write_out(const out_t *o)
{
	ssize_t r = write(2, o->b, o->n); /* one write: lines of several processes don't mix */
	(void) r;
}

static void write_line(const pp_crash *c)
{
	char b[1024];
	out_t o = {b, 0, sizeof(b)};
	o_str(&o, "php_prometheus " PHP_PROMETHEUS_VERSION ": error: PHP process ");
	o_u64(&o, (uint64_t) c->pid);
	o_str(&o, " crashed: ");
	o_str(&o, signal_name(c->sig));
	if (c->function[0]) {
		o_str(&o, " in or after ");
		o_name(&o, c->function);
	}
	if (c->entrypoint[0]) {
		o_str(&o, ", entrypoint ");
		o_name(&o, c->entrypoint);
	}
	o_str(&o, " (PHP ");
	o_str(&o, pp_cfg.php_version);
	o_str(&o, pp_cfg.hook == PP_HOOK_EXECUTE ? ", function_hook=execute" : ", function_hook=observer");
	o_str(&o, "); repeats are logged as a count, every 10 minutes at most\n");
	write_out(&o);
}

/* ---------------------------------------------------------------- the dying process */

/* the innermost open calls that can still be read: normally the first one */
static void read_calls(pp_crash *c)
{
	volatile uint32_t i;
	volatile bool named = false;
	if (!PPG(frames)) {
		return;
	}
	for (i = PPG(depth) < PPG(cap) ? PPG(depth) : PPG(cap); i > 0; i--) {
		if (sigsetjmp(unreadable, 1) == 0) {
			reading = true;
			const pp_frame *f = &PPG(frames)[i - 1];
			if (!(f->flags & PP_FR_DEAD)) {
				if (!named) {
					char name[PP_NAME_MAX + 1];
					pp_display_name(f->func, name);
					memcpy(c->function, name, sizeof(name));
					named = true;
				}
				if (f->eslot < pp_hdr->nslots) {
					memcpy(c->entrypoint, pp_slots[f->eslot].name, sizeof(c->entrypoint));
					c->entrypoint[sizeof(c->entrypoint) - 1] = '\0';
				}
				i = 1; /* done */
			}
		}
		reading = false;
	}
}

static void record(int sig)
{
	pp_crash now;
	memset(&now, 0, sizeof(now));
	now.sig = sig;
	now.pid = (int32_t) getpid();
	read_calls(&now);
	uint64_t key = pp_mix(pp_fnv1a(now.function, strlen(now.function))
		^ pp_mix(pp_fnv1a(now.entrypoint, strlen(now.entrypoint)) + (uint64_t) sig)) | 1;

	for (uint32_t i = 0; i < PP_MAX_CRASHES; i++) {
		pp_crash *c = &pp_hdr->crashes[i];
		uint64_t have = 0;
		if (__atomic_compare_exchange_n(&c->key, &have, key, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
			c->sig = now.sig;
			c->pid = now.pid;
			memcpy(c->function, now.function, sizeof(c->function));
			memcpy(c->entrypoint, now.entrypoint, sizeof(c->entrypoint));
			if (pp_cfg.is_cli || wake_fd < 0) {
				write_line(c);
				__atomic_store_n(&c->logged, 1, __ATOMIC_RELAXED);
			}
		} else if (have != key && i + 1 < PP_MAX_CRASHES) {
			continue; /* the last record also counts every crash that found no room */
		}
		__atomic_fetch_add(&c->count, 1, __ATOMIC_RELEASE);
		return;
	}
}

static void on_crash(int sig, siginfo_t *info, void *ctx)
{
	(void) ctx;
	if (reading) {
		reading = false;
		siglongjmp(unreadable, 1);
	}
	if (__atomic_exchange_n(&entered, 1, __ATOMIC_ACQ_REL) == 0 && pp_hdr) {
		record(sig);
		if (wake_fd >= 0) {
			ssize_t r = write(wake_fd, "c", 1);
			(void) r;
		}
	}
	struct sigaction dfl;
	memset(&dfl, 0, sizeof(dfl));
	dfl.sa_handler = SIG_DFL;
	sigaction(sig, &dfl, NULL);
	/* a fault happens again at the same instruction, so a core dump shows it;
	 * a signal that was sent (kill, abort) has to be sent again */
	if (info->si_code <= 0) {
		raise(sig);
	}
}

/* fd: the listener's pipe, or -1 without a listener */
void pp_crash_register(int fd)
{
	if (!pp_cfg.log_errors) {
		return;
	}
	wake_fd = fd;
	for (size_t i = 0; i < NSIGNALS; i++) {
		struct sigaction old, sa;
		if (sigaction(signals[i], NULL, &old) != 0 || (old.sa_flags & SA_SIGINFO) || old.sa_handler != SIG_DFL) {
			continue;
		}
		memset(&sa, 0, sizeof(sa));
		sa.sa_sigaction = on_crash;
		/* NODEFER: a fault while reading damaged memory must reach the handler again */
		sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_NODEFER;
		sigemptyset(&sa.sa_mask);
		installed[i] = sigaction(signals[i], &sa, NULL) == 0;
	}
}

/* the module may be unloaded after this: no handler may point into it */
void pp_crash_unregister(void)
{
	for (size_t i = 0; i < NSIGNALS; i++) {
		struct sigaction cur;
		if (installed[i] && sigaction(signals[i], NULL, &cur) == 0
				&& (cur.sa_flags & SA_SIGINFO) && cur.sa_sigaction == on_crash) {
			memset(&cur, 0, sizeof(cur));
			cur.sa_handler = SIG_DFL;
			sigaction(signals[i], &cur, NULL);
		}
		installed[i] = false;
	}
	wake_fd = -1;
}

/* A stack of the handler's own: a recursion that used up the thread's stack
 * is a crash to log too. Left alone where the thread already has one. */
void pp_crash_thread(void)
{
	stack_t cur, own;
	if (!pp_cfg.log_errors || PPG(altstack) || sigaltstack(NULL, &cur) != 0 || !(cur.ss_flags & SS_DISABLE)) {
		return;
	}
	memset(&own, 0, sizeof(own));
	own.ss_sp = pp_lazy_alloc(ALT_STACK);
	own.ss_size = ALT_STACK;
	if (!own.ss_sp) {
		return;
	}
	if (sigaltstack(&own, NULL) != 0) {
		pp_lazy_free(own.ss_sp, ALT_STACK);
		return;
	}
	PPG(altstack) = own.ss_sp;
}

void pp_crash_thread_free(void)
{
	stack_t cur;
	if (!PPG(altstack)) {
		return;
	}
	if (sigaltstack(NULL, &cur) == 0 && cur.ss_sp == PPG(altstack)) {
		memset(&cur, 0, sizeof(cur));
		cur.ss_flags = SS_DISABLE;
		sigaltstack(&cur, NULL);
	}
	pp_lazy_free(PPG(altstack), ALT_STACK);
	PPG(altstack) = NULL;
}

/* This process could not get its memory: it runs, unmeasured. */
void pp_log_unmeasured(void)
{
	if (pp_cfg.log_errors && __atomic_fetch_add(&pp_hdr->unmeasured, 1, __ATOMIC_RELAXED) == 0 && wake_fd >= 0) {
		ssize_t r = write(wake_fd, "u", 1);
		(void) r;
	}
}

/* ---------------------------------------------------------------- the listener */

/*
 * Write what is new: a line for each new crash, and for one already logged a
 * count at most every REPEAT_MS. Returns the ms until there is more to write,
 * -1 when there is nothing. final: the group is gone, write it all now.
 */
int pp_log_report(uint64_t now, bool final)
{
	static bool unmeasured_logged;
	static uint64_t logged_ms[PP_MAX_CRASHES], seen_ms[PP_MAX_CRASHES];
	int next = -1;

	if (!unmeasured_logged && __atomic_load_n(&pp_hdr->unmeasured, __ATOMIC_RELAXED)) {
		char b[256];
		out_t o = {b, 0, sizeof(b)};
		o_str(&o, "php_prometheus " PHP_PROMETHEUS_VERSION ": error: out of memory for a PHP process's own tables; "
			"its calls are not measured\n");
		write_out(&o);
		unmeasured_logged = true;
	}
	for (uint32_t i = 0; i < PP_MAX_CRASHES; i++) {
		pp_crash *c = &pp_hdr->crashes[i];
		if (!__atomic_load_n(&c->key, __ATOMIC_ACQUIRE)) {
			break;
		}
		uint32_t count = __atomic_load_n(&c->count, __ATOMIC_ACQUIRE);
		uint32_t logged = __atomic_load_n(&c->logged, __ATOMIC_RELAXED);
		uint64_t due = now;
		if (!count && logged) {
			continue; /* its process wrote the line and is about to count it */
		}
		if (!count) { /* its process is writing it, or died doing that */
			seen_ms[i] = seen_ms[i] ? seen_ms[i] : now;
			due = seen_ms[i] + STALE_MS;
			count = 1;
		} else if (count <= logged) {
			logged_ms[i] = logged_ms[i] ? logged_ms[i] : now;
			continue;
		} else if (logged) {
			logged_ms[i] = logged_ms[i] ? logged_ms[i] : now;
			due = logged_ms[i] + REPEAT_MS;
		}
		if (!final && due > now) {
			int left = (int) (due - now);
			next = next < 0 || left < next ? left : next;
			continue;
		}
		if (logged) {
			char b[512];
			out_t o = {b, 0, sizeof(b)};
			o_str(&o, "php_prometheus " PHP_PROMETHEUS_VERSION ": error: ");
			o_u64(&o, count - logged);
			o_str(&o, i + 1 == PP_MAX_CRASHES ? " more crashes, this one or others: " : " more of this crash: ");
			o_str(&o, signal_name(c->sig));
			if (c->function[0]) {
				o_str(&o, " in or after ");
				o_name(&o, c->function);
			}
			o_str(&o, "\n");
			write_out(&o);
		} else {
			write_line(c);
			count = 1; /* the rest is the first count of repeats */
		}
		logged_ms[i] = now;
		__atomic_store_n(&c->logged, count, __ATOMIC_RELAXED);
		if (__atomic_load_n(&c->count, __ATOMIC_RELAXED) > count) {
			if (final) {
				i--; /* and now the repeats */
				continue;
			}
			next = next < 0 || REPEAT_MS < next ? REPEAT_MS : next;
		}
	}
	return next;
}
