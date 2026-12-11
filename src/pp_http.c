/*
 * The listener: a process forked at MINIT that serves GET /metrics.
 *
 * It reads the shared block, writes to it only to recycle idle slots, and
 * never calls into the Zend engine. The
 * fork may happen in a multi-threaded process (FrankenPHP, ZTS Apache), where
 * only async-signal-safe calls are safe in the child, so after the fork this
 * file uses raw syscalls only: no malloc, no stdio, no locale, no printf.
 * Numbers are formatted by hand from integers.
 *
 * Lifetime: every PHP process of the group holds the write end of a pipe
 * (inherited by fork, closed by exec). When the last one is gone, read()
 * returns EOF and the listener exits. No process manager is involved.
 */
#include "pp.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif

#include "php_prometheus.h"

#define MAX_CONNS   16
#define IN_CAP      4096
#define OUT_CAP     (24 * 1024)
#define UNIT_MAX    (10 * 1024)  /* largest block one step writes: one function's histogram */
#define READ_MS     5000
#define WRITE_MS    10000
#define MAX_ALIASES 64
#define ANNOUNCE_MS 10000   /* the startup line waits this long (see listener_main) */
#define RETRY_MS    1000    /* bind retries while the port is taken... */
#define WARN_MS     30000   /* ...quietly for this long, then one warning */
#define RETRY_MAX_MS 30000  /* and backing off up to this */

static int live_fd = -1; /* write end, held by PHP processes */

/* ---------------------------------------------------------------- output */

typedef struct {
	char  *b;
	size_t n;
	size_t cap;
} out_t;

static void o_mem(out_t *o, const char *s, size_t len)
{
	if (len > o->cap - o->n) {
		len = o->cap - o->n; /* cannot happen: a step only runs with UNIT_MAX free */
	}
	memcpy(o->b + o->n, s, len);
	o->n += len;
}

static void o_str(out_t *o, const char *s)
{
	o_mem(o, s, strlen(s));
}

static void o_u64(out_t *o, uint64_t v)
{
	char t[24];
	int i = 23;
	t[i] = 0;
	do {
		t[--i] = (char) ('0' + v % 10);
		v /= 10;
	} while (v);
	o_mem(o, t + i, (size_t) (23 - i));
}

/* nanoseconds as decimal seconds: 1500000 -> "0.0015" */
static void o_secs(out_t *o, uint64_t ns)
{
	o_u64(o, ns / 1000000000u);
	uint64_t frac = ns % 1000000000u;
	if (frac) {
		char t[10];
		int last = 0;
		for (int i = 8; i >= 0; i--) {
			t[i] = (char) ('0' + frac % 10);
			frac /= 10;
		}
		for (int i = 0; i < 9; i++) {
			if (t[i] != '0') {
				last = i;
			}
		}
		o_mem(o, ".", 1);
		o_mem(o, t, (size_t) last + 1);
	}
}

/* label value escaping per the text format: \ " and newline */
static void o_label(out_t *o, const char *s, size_t len)
{
	for (size_t i = 0; i < len; i++) {
		char c = s[i];
		if (c == '\\') {
			o_mem(o, "\\\\", 2);
		} else if (c == '"') {
			o_mem(o, "\\\"", 2);
		} else if (c == '\n') {
			o_mem(o, "\\n", 2);
		} else {
			o_mem(o, &c, 1);
		}
	}
}

static void o_family(out_t *o, const char *name, const char *type, const char *help)
{
	o_str(o, "# HELP ");
	o_str(o, name);
	o_str(o, " ");
	o_str(o, help);
	o_str(o, "\n# TYPE ");
	o_str(o, name);
	o_str(o, " ");
	o_str(o, type);
	o_str(o, "\n");
}

/* ---------------------------------------------------------------- snapshot */

typedef struct {
	uint64_t calls[3], sum, last, timed, cpu, cpu_calls, peak, retained, in, out, inner;
	uint64_t b[PP_MAX_BUCKETS];
} snap_t;

typedef struct {
	uint64_t calls, timed, sum;
	uint64_t b[PP_MAX_BUCKETS];
} agg_t;

static void snap_add(snap_t *d, const pp_slot *s, uint32_t nb)
{
	for (int i = 0; i < 3; i++) {
		d->calls[i] += __atomic_load_n(&s->calls[i], __ATOMIC_RELAXED);
	}
	d->sum += __atomic_load_n(&s->sum_ns, __ATOMIC_RELAXED);
	d->timed += __atomic_load_n(&s->timed, __ATOMIC_RELAXED);
	d->cpu += __atomic_load_n(&s->cpu_ns, __ATOMIC_RELAXED);
	d->cpu_calls += __atomic_load_n(&s->cpu_calls, __ATOMIC_RELAXED);
	d->peak += __atomic_load_n(&s->mem_peak, __ATOMIC_RELAXED);
	d->retained += __atomic_load_n(&s->mem_retained, __ATOMIC_RELAXED);
	d->in += __atomic_load_n(&s->in_bytes, __ATOMIC_RELAXED);
	d->out += __atomic_load_n(&s->out_bytes, __ATOMIC_RELAXED);
	d->inner += __atomic_load_n(&s->inner_calls, __ATOMIC_RELAXED);
	uint64_t last = __atomic_load_n(&s->last_ns, __ATOMIC_RELAXED);
	if (last) {
		d->last = last;
	}
	for (uint32_t i = 0; i <= nb; i++) {
		d->b[i] += __atomic_load_n(&s->buckets[i], __ATOMIC_RELAXED);
	}
}

/*
 * Activity, for gauge expiry: per slot, the call count the last scrape saw and
 * when it last changed. Kept in the listener only and updated at each scrape,
 * so the hot path pays nothing for it. A function is active while its count
 * changed within php_prometheus.gauge_expiry seconds.
 */
typedef struct {
	uint64_t calls;
	uint64_t changed_ms;
	uint64_t retire_ms; /* when the listener marked the slot RETIRING */
	uint32_t top;       /* function_metrics = top: TOP_* sets the slot belongs to, until it is recycled */
} seen_t;

#define TOP_TIME   1u /* the function series with the most own time */
#define TOP_MEMORY 2u /* ... with the most retained memory */
#define TOP_CALLER 4u /* the caller pairs with the most time */
#define TOP_QUERY  8u /* the query shapes with the most time */

static seen_t *seen;

/* ---------------------------------------------------------------- connections */

enum { C_FREE, C_READ, C_WRITE };

enum {
	F_CALLS, F_TIME, F_LAST, F_HIST, F_CPU, F_CPU_CALLS, F_PEAK, F_RETAINED, F_IN, F_OUT,
	F_EP_CALLS, F_EP_TIME, F_EP_LAST, F_EP_HIST, F_EP_PEAK, F_EP_RETAINED, F_EP_CPU, F_EP_FN_CALLS, F_EP_ERR, F_EP_EXC,
	F_CALLER_CALLS, F_CALLER_TIME, F_DB_CALLS, F_DB_TIME, F_DB_INFO, F_EP_RUNNING, F_EP_OLDEST, F_EP_LAST_END, F_RUN, F_WORKER,
	F_CN_OPENED, F_CN_TIME, F_CN_LAST, F_CN_HIST, F_CN_OPEN, F_CN_AGE, F_HTTP_REQ, F_HTTP_PHASE,
	F_EPCN_OPENED, F_EPCN_TIME, F_EPHTTP_REQ,
	F_CAT_CALLS, F_CAT_TIME, F_CAT_HIST, F_RUNTIME, F_META, F_END
};

typedef struct {
	int      fd;
	int      state;
	uint64_t deadline;
	char     in[IN_CAP];
	size_t   inlen;
	char     out[OUT_CAP];
	size_t   outlen, outpos;
	bool     metrics;   /* streaming a scrape */
	bool     finished;  /* nothing more to generate */
	int      fam;
	uint32_t idx;
	uint64_t t0;
	uint64_t now_ms;
	/* computed once at the start of a scrape */
	agg_t    cats[PP_MAX_CATS];
	snap_t   other;
	snap_t   cat_other[PP_MAX_CATS]; /* function_metrics = top: functions outside the top set, by category */
	uint32_t *hid;       /* ... caller pairs outside it, sorted by function: written as caller="other" */
	uint32_t nhid;
	uint32_t *qhid;      /* ... query shapes outside it, sorted by all but the caller */
	uint32_t nqhid;
	uint64_t tracked, ep_tracked, tg_tracked, sampled, workers;
	uint32_t naliases;
	uint32_t alias_from[MAX_ALIASES], alias_to[MAX_ALIASES];
} conn_t;

static conn_t conns[MAX_CONNS];
static uint64_t last_scrape_ns;

static uint64_t mono_ns(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t) ts.tv_sec * 1000000000u + (uint64_t) ts.tv_nsec;
}

static uint64_t mono_ms(void)
{
	return mono_ns() / 1000000u;
}

static bool is_alias(const conn_t *c, uint32_t idx)
{
	for (uint32_t i = 0; i < c->naliases; i++) {
		if (c->alias_from[i] == idx) {
			return true;
		}
	}
	return false;
}

static bool zeros(void)
{
	return pp_hdr->flags & PP_F_ZERO;
}

/* written in scrapes: READY, or RETIRING until it is folded away */
static bool live(uint32_t st)
{
	return st == PP_SLOT_READY || st == PP_SLOT_RETIRING;
}

static uint64_t take(uint64_t *p)
{
	return __atomic_exchange_n(p, 0, __ATOMIC_RELAXED);
}

/* Recycled slot: its counts move into its category's retired slot, so
 * category totals never go down, and the slot becomes claimable. */
static void fold(uint32_t i)
{
	pp_slot *s = &pp_slots[i];
	pp_slot *r = (s->kind & PP_KIND_ENTRY) ? &pp_slots[PP_EP_RETIRED]
		: &pp_slots[PP_RETIRED_BASE + (s->category < PP_MAX_CATS ? s->category : 0)];
	pp_slot drop; /* a caller pair or a query counts calls its function's slot has already counted */
	if (s->kind & (PP_KIND_CALLER | PP_KIND_QUERY)) {
		memset(&drop, 0, sizeof(drop));
		r = &drop;
	}

	/* a second bump: a cache that resolved the slot while it was being marked
	 * RETIRING holds the first bump's gen, and must not write here later */
	__atomic_add_fetch(&s->gen, 1, __ATOMIC_RELAXED);
	for (int k = 0; k < 3; k++) {
		pp_add(&r->calls[k], take(&s->calls[k]));
	}
	pp_add(&r->sum_ns, take(&s->sum_ns));
	pp_add(&r->timed, take(&s->timed));
	pp_add(&r->cpu_ns, take(&s->cpu_ns));
	pp_add(&r->cpu_calls, take(&s->cpu_calls));
	pp_add(&r->mem_peak, take(&s->mem_peak));
	pp_add(&r->mem_retained, take(&s->mem_retained));
	pp_add(&r->in_bytes, take(&s->in_bytes));
	pp_add(&r->out_bytes, take(&s->out_bytes));
	pp_add(&r->inner_calls, take(&s->inner_calls));
	__atomic_store_n(&s->last_end_ms, 0, __ATOMIC_RELAXED);
	for (int b = 0; b < PP_MAX_BUCKETS; b++) {
		pp_add(&r->buckets[b], take(&s->buckets[b]));
	}
	__atomic_store_n(&s->last_ns, 0, __ATOMIC_RELAXED);
	s->hash = 0;
	s->name_len = 0;
	s->name[0] = '\0';
	s->kind = 0;
	memset(&seen[i], 0, sizeof(seen[i]));
	__atomic_store_n(&s->state, PP_SLOT_TOMBSTONE, __ATOMIC_RELEASE);
	pp_add(&pp_hdr->recycled_slots, 1);
}

/*
 * Slot recycling, at scrape time, in two steps so no worker is mid-write:
 * a slot idle for slot_idle_expiry seconds is marked RETIRING (and its gen
 * bumped, so every process cache resolves the function again, to a new
 * slot); after a grace period its counts are folded into the category's
 * retired slot and it becomes a TOMBSTONE, free to claim. Only while fewer
 * than a tenth of the named slots are free: a table with room keeps every
 * series.
 */
/* one region of named slots: [lo, lo + n) */
static void recycle_region(uint64_t now_ms, uint64_t expiry_ms, uint32_t lo, uint32_t n)
{
	uint64_t grace_ms = expiry_ms < 5000 ? expiry_ms : 5000;
	uint32_t used = 0;

	for (uint32_t i = lo; i < lo + n; i++) {
		uint32_t st = __atomic_load_n(&pp_slots[i].state, __ATOMIC_ACQUIRE);
		if (st == PP_SLOT_RETIRING && now_ms - seen[i].retire_ms >= grace_ms) {
			fold(i);
		} else if (st == PP_SLOT_READY || st == PP_SLOT_CLAIMING || st == PP_SLOT_RETIRING) {
			used++;
		}
	}
	uint32_t want_free = (n + 9) / 10;
	if (n - used >= want_free) {
		return;
	}
	uint32_t need = want_free - (n - used);
	for (uint32_t i = lo; i < lo + n && need; i++) {
		pp_slot *s = &pp_slots[i];
		uint32_t expected = PP_SLOT_READY;
		if (seen[i].changed_ms && now_ms - seen[i].changed_ms >= expiry_ms
				&& !(s->kind & PP_KIND_EP_ERR) /* folding would add errors to a category's calls */
				&& __atomic_compare_exchange_n(&s->state, &expected, PP_SLOT_RETIRING, false,
					__ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
			__atomic_add_fetch(&s->gen, 1, __ATOMIC_RELAXED);
			seen[i].retire_ms = now_ms;
			need--;
		}
	}
}

/* functions and entrypoints each in their own region, each over 90% full */
static void recycle(uint64_t now_ms)
{
	uint64_t expiry_ms = (uint64_t) pp_hdr->slot_idle_expiry_s * 1000u;
	if (!expiry_ms || !seen) {
		return;
	}
	recycle_region(now_ms, expiry_ms, PP_FIRST_NAMED, pp_hdr->max_functions);
	if (pp_hdr->max_entrypoints) {
		recycle_region(now_ms, expiry_ms, PP_FIRST_NAMED + pp_hdr->max_functions, pp_hdr->max_entrypoints);
	}
	if (pp_hdr->max_queries) {
		recycle_region(now_ms, expiry_ms, PP_FIRST_NAMED + pp_hdr->max_functions + pp_hdr->max_entrypoints
			+ pp_hdr->max_targets, pp_hdr->max_queries);
	}
}

/* per slot, the call count at this scrape and when it last changed */
static void track_activity(uint64_t now_ms)
{
	if (!seen) {
		return;
	}
	uint32_t ns = pp_hdr->nslots;
	for (uint32_t i = PP_FIRST_NAMED; i < ns; i++) {
		const pp_slot *s = &pp_slots[i];
		if (!live(__atomic_load_n(&s->state, __ATOMIC_ACQUIRE))) {
			continue;
		}
		uint64_t calls = __atomic_load_n(&s->calls[0], __ATOMIC_RELAXED)
			+ __atomic_load_n(&s->calls[1], __ATOMIC_RELAXED)
			+ __atomic_load_n(&s->calls[2], __ATOMIC_RELAXED);
		if (calls != seen[i].calls) {
			seen[i].calls = calls;
			seen[i].changed_ms = now_ms;
		}
	}
}

static bool active(const conn_t *c, uint32_t idx)
{
	uint64_t expiry = pp_hdr->gauge_expiry_s;
	return expiry == 0 || !seen || c->now_ms - seen[idx].changed_ms <= expiry * 1000u;
}

/*
 * A slot claimed after skipping a stuck claim may share its name with another
 * slot: merge it into that one, so no series is duplicated. True when slot i
 * is such an alias.
 */
static bool find_alias(conn_t *c, uint32_t i, const pp_slot *s)
{
	uint32_t ns = pp_hdr->nslots;
	if (!(s->kind & PP_KIND_AFTER_SKIP) || c->naliases >= MAX_ALIASES) {
		return false;
	}
	for (uint32_t j = PP_FIRST_NAMED; j < ns; j++) {
		const pp_slot *t = &pp_slots[j];
		if (j != i && live(__atomic_load_n(&t->state, __ATOMIC_ACQUIRE))
				&& t->hash == s->hash && t->name_len == s->name_len
				&& (t->kind & PP_KIND_MASK) == (s->kind & PP_KIND_MASK)
				&& memcmp(t->name, s->name, s->name_len) == 0
				&& !((t->kind & PP_KIND_AFTER_SKIP) && j > i)) {
			c->alias_from[c->naliases] = i;
			c->alias_to[c->naliases++] = j;
			return true;
		}
	}
	return false;
}

/* the slot an alias is merged into, or the slot itself */
static uint32_t alias_target(const conn_t *c, uint32_t i)
{
	for (uint32_t a = 0; a < c->naliases; a++) {
		if (c->alias_from[a] == i) {
			return c->alias_to[a];
		}
	}
	return i;
}

/* a plain function slot (TOP_TIME, TOP_MEMORY), a caller pair (TOP_CALLER)
 * or a query shape (TOP_QUERY) */
static bool top_candidate(uint32_t i, uint32_t set)
{
	const pp_slot *s = &pp_slots[i];
	if (!live(__atomic_load_n(&s->state, __ATOMIC_ACQUIRE))) {
		return false;
	}
	uint16_t k = s->kind & PP_KIND_MASK;
	return set == TOP_CALLER ? k == PP_KIND_CALLER : set == TOP_QUERY ? k == PP_KIND_QUERY : k == 0;
}

static uint32_t query_lo(void)
{
	return PP_FIRST_NAMED + pp_hdr->max_functions + pp_hdr->max_entrypoints + pp_hdr->max_targets;
}

/*
 * function_metrics = top: fill one set up to n members, highest value first.
 * Sticky: a member stays while its slot lives (fold() clears it), so its
 * series never come and go between scrapes; a newcomer waits for a free
 * place. Ranked on totals since the slot was claimed, which move slowly.
 * Aliases are ranked through the slot they merge into.
 */
static void rank_top(const conn_t *c, uint32_t n, uint32_t set)
{
	uint32_t lo = PP_FIRST_NAMED, hi = PP_FIRST_NAMED + pp_hdr->max_functions, have = 0;
	if (set == TOP_QUERY) {
		lo = query_lo();
		hi = lo + pp_hdr->max_queries;
	}
	for (uint32_t i = lo; i < hi; i++) {
		if ((seen[i].top & set) && top_candidate(i, set)) {
			have++;
		}
	}
	while (have < n) {
		uint32_t best = 0;
		uint64_t bv = 0;
		for (uint32_t i = lo; i < hi; i++) {
			if ((seen[i].top & set) || !top_candidate(i, set) || is_alias(c, i)) {
				continue;
			}
			const pp_slot *s = &pp_slots[i];
			uint64_t v = __atomic_load_n(set == TOP_MEMORY ? &s->mem_retained : &s->sum_ns, __ATOMIC_RELAXED);
			if (v > bv) {
				bv = v;
				best = i;
			}
		}
		if (!bv) {
			break; /* nothing measured left: the set stays smaller */
		}
		seen[best].top |= set;
		have++;
	}
}

/* whether a slot of the function region gets series of its own */
static bool shown(const conn_t *c, uint32_t i)
{
	if (!pp_hdr->fn_series || !seen) {
		return true;
	}
	const pp_slot *s = &pp_slots[i];
	uint16_t k = s->kind & PP_KIND_MASK;
	if (k != 0 && k != PP_KIND_CALLER && k != PP_KIND_QUERY) {
		return true; /* entrypoint-labelled functions and the rest: always */
	}
	uint32_t t = alias_target(c, i);
	return (seen[t].top & (k == PP_KIND_CALLER ? TOP_CALLER : k == PP_KIND_QUERY ? TOP_QUERY
		: TOP_TIME | TOP_MEMORY)) != 0;
}

/* "function<0x1f>caller", "type<0x1f>...<0x1f>caller": the length of all
 * but the caller, the part a caller="other" series is grouped by */
static size_t fn_part(const pp_slot *s)
{
	const char *p = s->name + s->name_len;
	while (p > s->name && p[-1] != PP_LABEL_SEP) {
		p--;
	}
	return p > s->name ? (size_t) (p - 1 - s->name) : s->name_len;
}

static int hid_cmp(uint32_t a, uint32_t b)
{
	const pp_slot *x = &pp_slots[a], *y = &pp_slots[b];
	if (x->category != y->category) {
		return x->category < y->category ? -1 : 1;
	}
	size_t lx = fn_part(x), ly = fn_part(y);
	int r = memcmp(x->name, y->name, lx < ly ? lx : ly);
	return r ? r : (lx < ly ? -1 : lx > ly);
}

static void sift(uint32_t *v, uint32_t r, uint32_t end)
{
	for (uint32_t ch; (ch = 2 * r + 1) < end; r = ch) {
		if (ch + 1 < end && hid_cmp(v[ch], v[ch + 1]) < 0) {
			ch++;
		}
		if (hid_cmp(v[r], v[ch]) >= 0) {
			return;
		}
		uint32_t t = v[r];
		v[r] = v[ch];
		v[ch] = t;
	}
}

/* heapsort: no libc qsort in the listener (it may allocate) */
static void hid_sort(uint32_t *v, uint32_t n)
{
	if (n < 2) {
		return;
	}
	for (uint32_t i = n / 2; i-- > 0; ) {
		sift(v, i, n);
	}
	for (uint32_t end = n - 1; end > 0; end--) {
		uint32_t t = v[0];
		v[0] = v[end];
		v[end] = t;
		sift(v, 0, end);
	}
}

/* function_metrics = top: pick the sets, and sum what stays outside them */
static void prepare_top(conn_t *c)
{
	uint32_t nb = pp_hdr->nbounds, n = pp_hdr->fn_series;
	c->nhid = 0;
	c->nqhid = 0;
	if (!n || !seen) {
		return;
	}
	rank_top(c, n, TOP_TIME);
	if (pp_hdr->flags & PP_F_MEMORY) {
		rank_top(c, n, TOP_MEMORY);
	}
	if (pp_hdr->flags & PP_F_CALLER) {
		rank_top(c, n, TOP_CALLER);
	}
	if (pp_hdr->flags & PP_F_QUERY) {
		rank_top(c, n, TOP_QUERY);
	}
	c->nqhid = 0;
	for (uint32_t i = query_lo(); c->qhid && i < query_lo() + pp_hdr->max_queries; i++) {
		if (live(__atomic_load_n(&pp_slots[i].state, __ATOMIC_ACQUIRE)) && !shown(c, i)) {
			c->qhid[c->nqhid++] = i;
		}
	}
	hid_sort(c->qhid, c->nqhid);
	for (uint32_t i = PP_FIRST_NAMED; i < PP_FIRST_NAMED + pp_hdr->max_functions; i++) {
		const pp_slot *s = &pp_slots[i];
		if (!live(__atomic_load_n(&s->state, __ATOMIC_ACQUIRE)) || shown(c, i)) {
			continue;
		}
		uint16_t k = s->kind & PP_KIND_MASK;
		if (k == 0) {
			snap_add(&c->cat_other[s->category < PP_MAX_CATS ? s->category : 0], s, nb);
		} else if (k == PP_KIND_CALLER && c->hid) {
			c->hid[c->nhid++] = i;
		}
	}
	hid_sort(c->hid, c->nhid);
}

static void scrape_prepare(conn_t *c)
{
	uint32_t nb = pp_hdr->nbounds, ns = pp_hdr->nslots;

	memset(c->cats, 0, sizeof(c->cats));
	memset(&c->other, 0, sizeof(c->other));
	memset(c->cat_other, 0, sizeof(c->cat_other));
	c->tracked = c->ep_tracked = c->tg_tracked = c->sampled = c->workers = 0;
	c->naliases = 0;
	c->t0 = mono_ns();
	c->now_ms = c->t0 / 1000000u;

	track_activity(c->now_ms);
	recycle(c->now_ms);

	for (uint32_t i = 0; i < ns; i++) {
		const pp_slot *s = &pp_slots[i];
		if (!live(__atomic_load_n(&s->state, __ATOMIC_ACQUIRE))) {
			continue;
		}
		if (i == PP_EP_OTHER || i == PP_EP_RETIRED || (i >= PP_CALLER_OTHER && i < PP_FIRST_NAMED)) {
			continue; /* entrypoints, caller pairs and queries are not more calls: no category totals */
		}
		if (s->kind & (PP_KIND_CALLER | PP_KIND_QUERY)) {
			find_alias(c, i, s);
			continue;
		}
		if (s->kind & PP_KIND_ENTRY) {
			c->ep_tracked++;
			continue;
		}
		if (s->kind & PP_KIND_EP_ERR) {
			continue; /* errors, not calls */
		}
		if (s->kind & PP_KIND_TARGET) {
			/* connects and transfers: no category totals, and no "tracked"
			 * count for the hidden target="other" slots */
			if (i >= PP_FIRST_NAMED && !find_alias(c, i, s)) {
				c->tg_tracked++;
			}
			continue;
		}
		snap_t v;
		memset(&v, 0, sizeof(v));
		snap_add(&v, s, nb);
		uint64_t calls = v.calls[0] + v.calls[1] + v.calls[2];
		agg_t *a = &c->cats[s->category < PP_MAX_CATS ? s->category : 0];
		a->calls += calls;
		a->timed += v.timed;
		a->sum += v.sum;
		for (uint32_t b = 0; b <= nb; b++) {
			a->b[b] += v.b[b];
		}
		c->sampled += v.timed;
		if (i < PP_MAX_CATS) {
			snap_add(&c->other, s, nb);
			continue;
		}
		if (i < PP_FIRST_NAMED) {
			continue; /* retired: counted in its category only */
		}
		c->tracked += !find_alias(c, i, s);
	}
	prepare_top(c);
	for (uint32_t i = 0; i < PP_MAX_PIDS; i++) {
		int32_t pid = __atomic_load_n(&pp_hdr->pids[i], __ATOMIC_RELAXED);
		if (pid <= 0 || !(kill(pid, 0) == 0 || errno == EPERM)) {
			continue;
		}
		bool dup = false; /* a pid registered twice is still one process */
		for (uint32_t j = 0; j < i && !dup; j++) {
			dup = __atomic_load_n(&pp_hdr->pids[j], __ATOMIC_RELAXED) == pid;
		}
		c->workers += !dup;
	}
	/* in-progress entrypoint calls of processes that are gone: free them */
	int32_t rlast = 0;
	bool rlast_alive = false;
	for (uint32_t i = 0; i < pp_hdr->max_running; i++) {
		int32_t pid = __atomic_load_n(&pp_runs[i].pid, __ATOMIC_ACQUIRE);
		if (pid <= 0) {
			continue;
		}
		if (pid != rlast) {
			rlast = pid;
			rlast_alive = kill(pid, 0) == 0 || errno == EPERM;
		}
		if (!rlast_alive) {
			__atomic_compare_exchange_n(&pp_runs[i].pid, &pid, 0, false, __ATOMIC_RELEASE, __ATOMIC_RELAXED);
		}
	}
	/* open connections of processes that are gone: free them */
	int32_t last = 0;
	bool last_alive = false;
	for (uint32_t i = 0; i < pp_hdr->max_open; i++) {
		int32_t pid = __atomic_load_n(&pp_opens[i].pid, __ATOMIC_ACQUIRE);
		if (pid <= 0) {
			continue;
		}
		if (pid != last) {
			last = pid;
			last_alive = kill(pid, 0) == 0 || errno == EPERM;
		}
		if (!last_alive) {
			__atomic_compare_exchange_n(&pp_opens[i].pid, &pid, 0, false, __ATOMIC_RELEASE, __ATOMIC_RELAXED);
		}
	}
}

/* open connections of one target slot: how many, and since when the oldest */
static void open_of(uint32_t slot, uint64_t *n, uint64_t *oldest)
{
	for (uint32_t i = 0; i < pp_hdr->max_open; i++) {
		if (__atomic_load_n(&pp_opens[i].pid, __ATOMIC_ACQUIRE) > 0 && pp_opens[i].slot == slot) {
			uint64_t t = pp_opens[i].opened_ns;
			if (!*n || t < *oldest) {
				*oldest = t;
			}
			(*n)++;
		}
	}
}

/* ---------------------------------------------------------------- exposition */

static const char *level_names[16] = {
	"error", "warning", "parse", "notice", "core_error", "core_warning",
	"compile_error", "compile_warning", "user_error", "user_warning", "user_notice",
	"strict", "recoverable_error", "deprecated", "user_deprecated", NULL,
};

static const char *mode_names[] = {"leaf", "self", "inclusive"};

static const char *cat_name(uint8_t cat)
{
	return pp_hdr->cat_names[cat < pp_hdr->ncats ? cat : 0];
}

/* name="...",category="..." and, for a function inside an entrypoint (its
 * slot name is "function<0x1f>entrypoint"), entrypoint="..."; the last value's
 * quote left open when close is false */
static void o_fn_labels(out_t *o, const char *name, size_t len, uint8_t cat, bool close)
{
	const char *sep = memchr(name, PP_LABEL_SEP, len);
	o_str(o, "name=\"");
	o_label(o, name, sep ? (size_t) (sep - name) : len);
	o_str(o, "\",category=\"");
	o_str(o, cat_name(cat));
	if (sep) {
		o_str(o, "\",entrypoint=\"");
		o_label(o, sep + 1, len - (size_t) (sep + 1 - name));
	}
	if (close) {
		o_str(o, "\"");
	}
}

/* metric{name="...",category="..." (the caller closes the brace) */
static void o_name_label(out_t *o, const char *metric, const char *suffix,
		const char *name, size_t len, uint8_t cat)
{
	o_str(o, metric);
	o_str(o, suffix);
	o_str(o, "{");
	o_fn_labels(o, name, len, cat, true);
}

/* type="...",target="...",persistent="..." of a connect slot, named
 * "type<0x1f>target<0x1f>0|1"; the last quote left open when close is false */
static void o_cn_labels(out_t *o, const char *name, size_t len, bool close)
{
	const char *a = memchr(name, PP_LABEL_SEP, len);
	const char *b = a ? memchr(a + 1, PP_LABEL_SEP, len - (size_t) (a + 1 - name)) : NULL;
	if (!a || !b) {
		a = b = name; /* never written that way */
	}
	o_str(o, "type=\"");
	o_label(o, name, (size_t) (a - name));
	o_str(o, "\",target=\"");
	o_label(o, a + 1, b > a ? (size_t) (b - a - 1) : 0);
	o_str(o, "\",persistent=\"");
	o_str(o, b + 1 < name + len && b[1] == '1' ? "true" : "false");
	if (close) {
		o_str(o, "\"");
	}
}

#define HIST_CONN (-2) /* o_hist: labels of a connect slot */

/* lname="lval", or for function histograms (cat >= 0) the function's labels;
 * the caller closes the last quote */
static void o_hist_labels(out_t *o, const char *lname, const char *lval, size_t lval_len, int cat)
{
	if (cat == HIST_CONN) {
		o_cn_labels(o, lval, lval_len, false);
		return;
	}
	if (cat >= 0) {
		o_fn_labels(o, lval, lval_len, (uint8_t) cat, false);
		return;
	}
	o_str(o, lname);
	o_str(o, "=\"");
	o_label(o, lval, lval_len);
}

static void o_hist(out_t *o, const char *metric, const char *lname, const char *lval,
		size_t lval_len, int cat, const uint64_t *b, uint64_t sum)
{
	uint32_t nb = pp_hdr->nbounds;
	uint64_t cum = 0;
	for (uint32_t i = 0; i <= nb; i++) {
		cum += b[i];
		o_str(o, metric);
		o_str(o, "_bucket{");
		o_hist_labels(o, lname, lval, lval_len, cat);
		o_str(o, "\",le=\"");
		if (i < nb) {
			o_secs(o, pp_hdr->bounds_ns[i]);
		} else {
			o_str(o, "+Inf");
		}
		o_str(o, "\"} ");
		o_u64(o, cum);
		o_str(o, "\n");
	}
	o_str(o, metric);
	o_str(o, "_sum{");
	o_hist_labels(o, lname, lval, lval_len, cat);
	o_str(o, "\"} ");
	o_secs(o, sum);
	o_str(o, "\n");
	o_str(o, metric);
	o_str(o, "_count{");
	o_hist_labels(o, lname, lval, lval_len, cat);
	o_str(o, "\"} ");
	o_u64(o, cum);
	o_str(o, "\n");
}

static void o_simple(out_t *o, const char *name, const char *type, const char *help, uint64_t v, bool secs)
{
	o_family(o, name, type, help);
	o_str(o, name);
	o_str(o, " ");
	if (secs) {
		o_secs(o, v);
	} else {
		o_u64(o, v);
	}
	o_str(o, "\n");
}

static const struct { const char *name, *type, *help; uint32_t need; } fams[] = {
	{"php_function_calls_total", "counter",
	 "Calls of each observed function by outcome: ok returned, exception threw, abort ended by exit(), "
	 "a fatal error or a timeout. In leaf mode only calls that called no observed function. "
	 "category is the function's category (\"other\": the application's own code and anything uncategorized). "
	 "name=\"other\" counts functions over php_prometheus.max_functions or outside php_prometheus.include, "
	 "one series per category.", 0},
	{"php_function_duration_seconds_total", "counter",
	 "Total wall time of sampled calls: full time in inclusive mode, time minus observed children in self mode, "
	 "calls that called no observed function in leaf mode. Divide by calls for the average "
	 "(by calls / php_prometheus.sample_rate when sampling).", 0},
	{"php_function_duration_seconds", "gauge",
	 "Duration of the most recent sampled call of each function, in any worker; left out once the function "
	 "has had no call for php_prometheus.gauge_expiry seconds.", PP_F_LAST},
	{"php_function_duration_seconds_histogram", "histogram",
	 "Durations of sampled calls, measured as in php_function_duration_seconds_total.", PP_F_HIST},
	{"php_function_cpu_seconds_total", "counter",
	 "Thread CPU time of the sampled calls counted in php_function_cpu_calls_total, minus their measured "
	 "children in self mode. Divide by php_function_cpu_calls_total for the average.", PP_F_CPU},
	{"php_function_cpu_calls_total", "counter",
	 "Sampled calls whose CPU time was read: every sampled call of a function averaging at least "
	 "php_prometheus.cpu_min_duration, none of a faster one.", PP_F_CPU},
	{"php_function_memory_peak_bytes_total", "counter",
	 "Sum over sampled calls of the highest PHP heap usage seen at function boundaries during the call, "
	 "minus usage at its start. Divide by calls for the average.", PP_F_MEMORY},
	{"php_function_memory_retained_bytes_total", "counter",
	 "Sum over sampled calls of PHP heap usage at the end minus at the start, 0 when negative.", PP_F_MEMORY},
	{"php_function_input_size_total", "counter",
	 "Sum over sampled calls of the first 16 arguments' sizes: string length, array element count, "
	 "other types 0.", PP_F_SIZES},
	{"php_function_output_size_total", "counter",
	 "Sum over sampled calls of the return value's size: string length, array element count, "
	 "other types 0.", PP_F_SIZES},
};

/*
 * One function's lines for one family. Without php_prometheus.zero_series,
 * a series whose value is 0 is not written (no exception or abort line until
 * one happens), and the last-value gauge only while the function is active.
 */
static void o_slot_family(out_t *o, int fam, const char *name, size_t len, uint8_t cat, const snap_t *v,
	bool is_active)
{
	const char *m = fams[fam].name;
	bool z = zeros();

	if (fam == F_CALLS) {
		static const char *st[3] = {"ok", "exception", "abort"};
		for (int i = 0; i < 3; i++) {
			if (v->calls[i] || z) {
				o_name_label(o, m, "", name, len, cat);
				o_str(o, ",status=\"");
				o_str(o, st[i]);
				o_str(o, "\"} ");
				o_u64(o, v->calls[i]);
				o_str(o, "\n");
			}
		}
		return;
	}
	if (fam == F_LAST) {
		if (v->timed && is_active) {
			o_name_label(o, m, "", name, len, cat);
			o_str(o, "} ");
			o_secs(o, v->last);
			o_str(o, "\n");
		}
		return;
	}
	if (!v->timed && !z) {
		return; /* never measured: nothing true to say */
	}
	if (fam == F_HIST) {
		o_hist(o, m, "name", name, len, cat, v->b, v->sum);
		return;
	}
	uint64_t x = fam == F_TIME ? v->sum : fam == F_CPU ? v->cpu : fam == F_CPU_CALLS ? v->cpu_calls : fam == F_PEAK ? v->peak
		: fam == F_RETAINED ? v->retained : fam == F_IN ? v->in : v->out;
	o_name_label(o, m, "", name, len, cat);
	o_str(o, "} ");
	if (fam == F_TIME || fam == F_CPU) {
		o_secs(o, x);
	} else {
		o_u64(o, x);
	}
	o_str(o, "\n");
}

static const struct { const char *name, *type, *help; uint32_t need; } ep_fams[] = {
	{"php_entrypoint_calls_total", "counter",
	 "Calls of each entrypoint (a function called by one of php_prometheus.entrypoint_callers) by outcome: "
	 "ok returned, exception threw, abort ended by exit(), a fatal error or a timeout. "
	 "entrypoint=\"other\" counts entrypoints over php_prometheus.max_functions.", 0},
	{"php_entrypoint_duration_seconds_total", "counter",
	 "Total wall time of entrypoint calls, inclusive of everything they called, whatever php_prometheus.mode is. "
	 "Every call is timed.", 0},
	{"php_entrypoint_duration_seconds", "gauge",
	 "Duration of the most recent call of each entrypoint, in any worker; left out once the entrypoint "
	 "has had no call for php_prometheus.gauge_expiry seconds.", PP_F_LAST},
	{"php_entrypoint_duration_seconds_histogram", "histogram",
	 "Durations of entrypoint calls, inclusive.", PP_F_EP_HIST},
	{"php_entrypoint_memory_peak_bytes_total", "counter",
	 "Sum over entrypoint calls of the highest PHP heap usage seen at observed function boundaries during "
	 "the call, minus usage at its start. Divide by calls for the average.", PP_F_MEMORY},
	{"php_entrypoint_memory_retained_bytes_total", "counter",
	 "Sum over entrypoint calls of PHP heap usage at the call's end minus usage at its start, when it grew: "
	 "memory the call left allocated. In long-running workers, an entrypoint whose value keeps growing "
	 "per call leaks.", PP_F_MEMORY},
	{"php_entrypoint_cpu_seconds_total", "counter",
	 "Thread CPU time of entrypoint calls, inclusive. duration minus cpu is time spent waiting "
	 "(I/O, sleep, locks). Under coroutines, an upper bound: other coroutines on the thread count too.", PP_F_EP_CPU},
	{"php_entrypoint_function_calls_total", "counter",
	 "Observed function calls made during entrypoint calls, nested ones included (a nested entrypoint's "
	 "count in the one it runs in too). Divide by php_entrypoint_calls_total for calls per request: it "
	 "jumps when a deploy adds a loop or an N+1.", 0},
};

static const struct { const char *name, *type, *help; uint32_t need; } cn_fams[] = {
	{"php_connections_opened_total", "counter",
	 "Connects by type (the client: pdo, mysqli, pgsql, redis, amqp, socket, swoole, http for curl), "
	 "target (host:port, unix:<path> or localhost, read from the connect call's arguments, never user, "
	 "password or database), persistent and status (ok, or error: false returned, an exception, or a timeout). "
	 "A persistent connect call that reuses the process's connection counts too. target=\"other\": "
	 "targets over php_prometheus.max_targets or outside php_prometheus.connection_targets.", 0},
	{"php_connection_connect_seconds_total", "counter",
	 "Total wall time of connect calls, failed ones included; curl: the time to the connection "
	 "(DNS, TCP and TLS) of transfers that made one. Divide by php_connections_opened_total for the average.", 0},
	{"php_connection_connect_seconds", "gauge",
	 "Duration of the most recent connect to each target, in any worker; left out once the target has had "
	 "no connect for php_prometheus.gauge_expiry seconds.", PP_F_LAST},
	{"php_connection_connect_seconds_histogram", "histogram",
	 "Durations of connect calls.", PP_F_CONN_HIST},
	{"php_connections_open", "gauge",
	 "Connections open now, by type, target and persistent: successful connects whose object (PDO, mysqli, "
	 "Redis, ...) or resource still exists and was not closed. Checked at each request end and once a second "
	 "in long-running workers. A persistent connection counts while a request holds it. "
	 "php_prometheus.connection_lifetime.", PP_F_CONN_LIFE},
	{"php_connection_age_seconds_max", "gauge",
	 "Age of the oldest open connection to each target, in seconds. php_prometheus.connection_lifetime.", PP_F_CONN_LIFE},
	{"php_http_client_requests_total", "counter",
	 "curl transfers by target (scheme://host:port of the effective URL) and connection: new when the "
	 "transfer opened a connection, reused when it used one from libcurl's cache. Transfers that failed "
	 "to connect are in php_connections_opened_total{type=\"http\",status=\"error\"} instead.", 0},
	{"php_http_client_phase_seconds_total", "counter",
	 "Total time of curl transfers by phase: dns, connect (TCP) and tls on new connections, ttfb "
	 "(request sent to first response byte) on every transfer. Divide by php_http_client_requests_total.", 0},
};

/* One connection slot's lines for one family. hidden: a target="other" slot */
static void o_cn_family(out_t *o, int fam, const pp_slot *s, const snap_t *v, bool is_active, bool hidden)
{
	const char *m = cn_fams[fam - F_CN_OPENED].name;
	bool z = zeros();

	if (fam == F_HTTP_REQ || fam == F_HTTP_PHASE) {
		static const char *conn[2] = {"new", "reused"};
		static const char *phase[4] = {"dns", "connect", "tls", "ttfb"};
		uint64_t ph[4] = {v->cpu, v->peak, v->retained, v->in};
		if (!(v->calls[0] + v->calls[1]) && !z) {
			return;
		}
		for (int k = 0; k < (fam == F_HTTP_REQ ? 2 : 4); k++) {
			uint64_t x = fam == F_HTTP_REQ ? v->calls[k] : ph[k];
			if (fam == F_HTTP_REQ && !x && !z) {
				continue;
			}
			o_str(o, m);
			o_str(o, "{target=\"");
			o_label(o, s->name, s->name_len);
			o_str(o, fam == F_HTTP_REQ ? "\",connection=\"" : "\",phase=\"");
			o_str(o, fam == F_HTTP_REQ ? conn[k] : phase[k]);
			o_str(o, "\"} ");
			if (fam == F_HTTP_REQ) {
				o_u64(o, x);
			} else {
				o_secs(o, x);
			}
			o_str(o, "\n");
		}
		return;
	}
	if (fam == F_CN_OPENED) {
		static const char *st[2] = {"ok", "error"};
		for (int k = 0; k < 2; k++) {
			if (v->calls[k] || z) {
				o_str(o, m);
				o_str(o, "{");
				o_cn_labels(o, s->name, s->name_len, true);
				o_str(o, ",status=\"");
				o_str(o, st[k]);
				o_str(o, "\"} ");
				o_u64(o, v->calls[k]);
				o_str(o, "\n");
			}
		}
		return;
	}
	if (!v->timed && !z) {
		return;
	}
	if (fam == F_CN_LAST && (hidden || !v->timed || !is_active)) {
		return;
	}
	if (fam == F_CN_HIST) {
		o_hist(o, m, "", s->name, s->name_len, HIST_CONN, v->b, v->sum);
		return;
	}
	o_str(o, m);
	o_str(o, "{");
	o_cn_labels(o, s->name, s->name_len, true);
	o_str(o, "} ");
	o_secs(o, fam == F_CN_TIME ? v->sum : v->last);
	o_str(o, "\n");
}

/* One entrypoint's lines for one family; the same zero rules as functions. */
static void o_ep_family(out_t *o, int fam, const char *name, size_t len, const snap_t *v, bool is_active)
{
	const char *m = ep_fams[fam - F_EP_CALLS].name;
	bool z = zeros();

	if (fam == F_EP_FN_CALLS) {
		if (v->inner || z) {
			o_str(o, m);
			o_str(o, "{entrypoint=\"");
			o_label(o, name, len);
			o_str(o, "\"} ");
			o_u64(o, v->inner);
			o_str(o, "\n");
		}
		return;
	}

	if (fam == F_EP_CALLS) {
		static const char *st[3] = {"ok", "exception", "abort"};
		for (int i = 0; i < 3; i++) {
			if (v->calls[i] || z) {
				o_str(o, m);
				o_str(o, "{entrypoint=\"");
				o_label(o, name, len);
				o_str(o, "\",status=\"");
				o_str(o, st[i]);
				o_str(o, "\"} ");
				o_u64(o, v->calls[i]);
				o_str(o, "\n");
			}
		}
		return;
	}
	if (!v->timed && !z) {
		return;
	}
	if (fam == F_EP_LAST && !(v->timed && is_active)) {
		return;
	}
	if (fam == F_EP_HIST) {
		o_hist(o, m, "entrypoint", name, len, -1, v->b, v->sum);
		return;
	}
	o_str(o, m);
	o_str(o, "{entrypoint=\"");
	o_label(o, name, len);
	o_str(o, "\"} ");
	if (fam == F_EP_PEAK || fam == F_EP_RETAINED) {
		o_u64(o, fam == F_EP_PEAK ? v->peak : v->retained);
	} else {
		o_secs(o, fam == F_EP_TIME ? v->sum : fam == F_EP_CPU ? v->cpu : v->last);
	}
	o_str(o, "\n");
}

static void o_cat_line(out_t *o, const char *metric, const char *cat, uint64_t v, bool secs)
{
	o_str(o, metric);
	o_str(o, "{category=\"");
	o_str(o, cat);
	o_str(o, "\"} ");
	if (secs) {
		o_secs(o, v);
	} else {
		o_u64(o, v);
	}
	o_str(o, "\n");
}

/* entrypoint calls in progress for one entrypoint slot: how many, and since when the oldest */
static void running_of(uint32_t slot, uint64_t *n, uint64_t *oldest)
{
	for (uint32_t i = 0; i < pp_hdr->max_running; i++) {
		if (__atomic_load_n(&pp_runs[i].pid, __ATOMIC_ACQUIRE) > 0 && pp_runs[i].slot == slot) {
			uint64_t t = pp_runs[i].started_ns;
			if (!*n || t < *oldest) {
				*oldest = t;
			}
			(*n)++;
		}
	}
}

static uint64_t unix_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_REALTIME, &ts);
	return (uint64_t) ts.tv_sec * 1000u + (uint64_t) ts.tv_nsec / 1000000u;
}

static void o_gauge_line(out_t *o, const char *metric, const char *lname, const char *lval, size_t llen,
	uint64_t v, bool secs)
{
	o_str(o, metric);
	if (lname) {
		o_str(o, "{");
		o_str(o, lname);
		o_str(o, "=\"");
		o_label(o, lval, llen);
		o_str(o, "\"}");
	}
	o_str(o, " ");
	if (secs) {
		o_secs(o, v);
	} else {
		o_u64(o, v);
	}
	o_str(o, "\n");
}

/*
 * One step of the liveness families: php_entrypoints_in_progress,
 * php_entrypoint_oldest_in_progress_seconds (every entrypoint slot, then
 * entrypoint="other") and php_entrypoint_last_end_time_seconds (named slots).
 * False once the family is out.
 */
static bool scrape_live(conn_t *c, out_t *o)
{
	static const struct { const char *name, *help; } fams[3] = {
		{"php_entrypoints_in_progress",
		 "Entrypoint calls running now, in any worker. php_prometheus.entrypoint_liveness."},
		{"php_entrypoint_oldest_in_progress_seconds",
		 "How long the oldest entrypoint call still running has run: a stuck handler shows here before it "
		 "ends. php_prometheus.entrypoint_liveness."},
		{"php_entrypoint_last_end_time_seconds",
		 "Unix time when the last call of each entrypoint ended, in any worker; time() minus it is how long "
		 "a worker has done nothing. php_prometheus.entrypoint_liveness."},
	};
	const int k = c->fam - F_EP_RUNNING;
	uint32_t lo = PP_FIRST_NAMED + pp_hdr->max_functions, hi = lo + pp_hdr->max_entrypoints;
	bool z = zeros();

	if (c->idx == 0) {
		o_family(o, fams[k].name, "gauge", fams[k].help);
		c->idx = lo;
	}
	while (c->idx <= hi) {
		uint32_t i = c->idx++;
		bool other = i == hi;
		uint32_t slot = other ? PP_EP_OTHER : i;
		const pp_slot *s = &pp_slots[slot];
		if (!other && (!live(__atomic_load_n(&s->state, __ATOMIC_ACQUIRE)) || !(s->kind & PP_KIND_ENTRY)
				|| is_alias(c, i))) {
			continue;
		}
		const char *name = other ? "other" : s->name;
		size_t len = other ? 5 : s->name_len;
		if (c->fam == F_EP_LAST_END) {
			uint64_t ms = other ? 0 : __atomic_load_n(&s->last_end_ms, __ATOMIC_RELAXED);
			for (uint32_t a = 0; !other && a < c->naliases; a++) {
				if (c->alias_to[a] == i) {
					uint64_t m = __atomic_load_n(&pp_slots[c->alias_from[a]].last_end_ms, __ATOMIC_RELAXED);
					ms = m > ms ? m : ms;
				}
			}
			if (!ms) {
				continue;
			}
			o_gauge_line(o, fams[k].name, "entrypoint", name, len, ms * 1000000u, true);
			return true;
		}
		uint64_t n = 0, oldest = 0;
		running_of(slot, &n, &oldest);
		for (uint32_t a = 0; !other && a < c->naliases; a++) {
			if (c->alias_to[a] == i) {
				running_of(c->alias_from[a], &n, &oldest);
			}
		}
		if (!n && !(z && c->fam == F_EP_RUNNING && !other)) {
			continue;
		}
		if (c->fam == F_EP_RUNNING) {
			o_gauge_line(o, fams[k].name, "entrypoint", name, len, n, false);
		} else {
			uint64_t now = mono_ns();
			o_gauge_line(o, fams[k].name, "entrypoint", name, len, now > oldest ? now - oldest : 0, true);
		}
		return true;
	}
	return false;
}

/* php_run_*: the CLI run of this process group, once it started */
static void o_run(out_t *o)
{
	uint32_t st = __atomic_load_n(&pp_hdr->run_state, __ATOMIC_ACQUIRE);
	if (!st) {
		return;
	}
	o_family(o, "php_run_start_time_seconds", "gauge",
		"Unix time the CLI run (the process group's script) started. php_prometheus.run_metrics.");
	o_gauge_line(o, "php_run_start_time_seconds", NULL, NULL, 0, pp_hdr->run_start_ms * 1000000u, true);
	if (st != 2) {
		return; /* still running: no end, duration or exit code yet */
	}
	uint64_t end = pp_hdr->run_end_ms, start = pp_hdr->run_start_ms;
	o_family(o, "php_run_end_time_seconds", "gauge",
		"Unix time the CLI run ended: after its shutdown functions, before the linger.");
	o_gauge_line(o, "php_run_end_time_seconds", NULL, NULL, 0, end * 1000000u, true);
	o_family(o, "php_run_duration_seconds", "gauge", "How long the CLI run took: end minus start.");
	o_gauge_line(o, "php_run_duration_seconds", NULL, NULL, 0, (end > start ? end - start : 0) * 1000000u, true);
	o_family(o, "php_run_exit_code", "gauge",
		"The CLI run's exit status: 0 succeeded; exit(n) gives n, an uncaught exception or a fatal error 255.");
	o_str(o, "php_run_exit_code ");
	if (pp_hdr->run_exit < 0) {
		o_str(o, "-");
		o_u64(o, (uint64_t) -(int64_t) pp_hdr->run_exit);
	} else {
		o_u64(o, (uint64_t) pp_hdr->run_exit);
	}
	o_str(o, "\n");
}

/* php_worker_*: over the group's live processes */
static void o_workers(out_t *o)
{
	uint64_t oldest = 0, units = 0, mem = 0;
	bool any = false;
	for (uint32_t i = 0; i < PP_MAX_PIDS; i++) {
		int32_t pid = __atomic_load_n(&pp_hdr->pids[i], __ATOMIC_RELAXED);
		if (pid <= 0 || !(kill(pid, 0) == 0 || errno == EPERM)) {
			continue;
		}
		uint64_t st = __atomic_load_n(&pp_workers[i].started_ms, __ATOMIC_ACQUIRE);
		uint64_t m = __atomic_load_n(&pp_workers[i].memory, __ATOMIC_RELAXED);
		if (!st) {
			continue;
		}
		if (!any || st < oldest) {
			oldest = st;
			units = __atomic_load_n(&pp_workers[i].units, __ATOMIC_RELAXED);
		}
		mem = m > mem ? m : mem;
		any = true;
	}
	if (any) {
		uint64_t now = unix_ms();
		o_simple(o, "php_worker_age_seconds_max", "gauge",
			"Age of the oldest PHP process of this group that is still alive: drops when it is recycled. "
			"php_prometheus.worker_lifecycle.", (now > oldest ? now - oldest : 0) * 1000000u, true);
		o_simple(o, "php_worker_units_handled_max", "gauge",
			"Entrypoint calls (outermost) the oldest live process has handled. php_prometheus.worker_lifecycle.",
			units, false);
		o_simple(o, "php_worker_memory_bytes_max", "gauge",
			"The highest PHP heap usage among live processes, read at the end of each one's last entrypoint call: "
			"compare with php_memory_limit_bytes. php_prometheus.worker_lifecycle.", mem, false);
	}
	if (pp_hdr->memory_limit) {
		o_simple(o, "php_memory_limit_bytes", "gauge", "PHP's memory_limit, as the last request saw it.",
			pp_hdr->memory_limit, false);
	}
}

/* name="...",category="...",caller="..." of a caller pair; the caller closes the brace */
static void o_caller_line(out_t *o, bool calls, const char *name, size_t nlen, uint8_t cat,
	const char *caller, size_t clen)
{
	o_str(o, calls ? "php_caller_calls_total{name=\"" : "php_caller_duration_seconds_total{name=\"");
	o_label(o, name, nlen);
	o_str(o, "\",category=\"");
	o_str(o, cat_name(cat));
	o_str(o, "\",caller=\"");
	o_label(o, caller, clen);
	o_str(o, "\"");
}

static void o_caller(out_t *o, bool calls, const char *name, size_t nlen, uint8_t cat,
	const char *caller, size_t clen, const snap_t *v)
{
	static const char *st[3] = {"ok", "exception", "abort"};
	bool z = zeros();
	if (!calls) {
		if (v->timed || z) {
			o_caller_line(o, false, name, nlen, cat, caller, clen);
			o_str(o, "} ");
			o_secs(o, v->sum);
			o_str(o, "\n");
		}
		return;
	}
	for (int k = 0; k < 3; k++) {
		if (v->calls[k] || z) {
			o_caller_line(o, true, name, nlen, cat, caller, clen);
			o_str(o, ",status=\"");
			o_str(o, st[k]);
			o_str(o, "\"} ");
			o_u64(o, v->calls[k]);
			o_str(o, "\n");
		}
	}
}

/*
 * One step of php_caller_calls_total or php_caller_duration_seconds_total:
 * the pairs with series of their own, then (function_metrics = top) one
 * caller="other" series per function for its pairs outside the top set,
 * then name="other",caller="other" per category for pairs over max_functions.
 * c->idx walks the three in turn. False once the family is out.
 */
static bool scrape_caller(conn_t *c, out_t *o)
{
	uint32_t nb = pp_hdr->nbounds, end = PP_FIRST_NAMED + pp_hdr->max_functions;
	bool calls = c->fam == F_CALLER_CALLS;

	if (c->idx == 0) {
		o_family(o, calls ? "php_caller_calls_total" : "php_caller_duration_seconds_total", "counter", calls
			? "Calls of the functions of php_prometheus.caller_categories by outcome, by the observed function "
			  "that made them (caller): the nearest observed frame below the call, the app's own code with "
			  "functions = app. caller=\"\": nothing observed below. caller=\"other\": pairs outside the top "
			  "set (function_metrics = top), or over max_functions with name=\"other\"."
			: "Total wall time of the sampled calls counted in php_caller_calls_total, whole calls whatever "
			  "php_prometheus.mode is.");
		c->idx = PP_FIRST_NAMED;
	}
	while (c->idx < end) {
		uint32_t i = c->idx++;
		const pp_slot *s = &pp_slots[i];
		if (!live(__atomic_load_n(&s->state, __ATOMIC_ACQUIRE)) || (s->kind & PP_KIND_MASK) != PP_KIND_CALLER
				|| is_alias(c, i) || !shown(c, i)) {
			continue;
		}
		snap_t v;
		memset(&v, 0, sizeof(v));
		snap_add(&v, s, nb);
		for (uint32_t a = 0; a < c->naliases; a++) {
			if (c->alias_to[a] == i) {
				snap_add(&v, &pp_slots[c->alias_from[a]], nb);
			}
		}
		size_t fl = fn_part(s);
		size_t cl = fl < s->name_len ? s->name_len - fl - 1 : 0;
		o_caller(o, calls, s->name, fl, s->category, s->name + fl + 1, cl, &v);
		return true;
	}
	/* outside the top set: one group per function, the list sorted by it */
	while (c->idx < end + c->nhid) {
		uint32_t g = c->idx - end;
		const pp_slot *s = &pp_slots[c->hid[g]];
		snap_t v;
		memset(&v, 0, sizeof(v));
		do {
			snap_add(&v, &pp_slots[c->hid[g]], nb);
			g++;
		} while (g < c->nhid && hid_cmp(c->hid[g - 1], c->hid[g]) == 0);
		c->idx = end + g;
		o_caller(o, calls, s->name, fn_part(s), s->category, "other", 5, &v);
		return true;
	}
	while (c->idx < end + c->nhid + pp_hdr->ncats) {
		uint32_t k = c->idx++ - end - c->nhid;
		snap_t v;
		memset(&v, 0, sizeof(v));
		snap_add(&v, &pp_slots[PP_CALLER_OTHER + k], nb);
		if (v.calls[0] + v.calls[1] + v.calls[2]) {
			o_caller(o, calls, "other", 5, (uint8_t) k, "other", 5, &v);
			return true;
		}
	}
	return false;
}

/* type="...",target="...",operation="...",table="...",caller="..." from
 * a query slot's name; the first k fields from it, the rest "other" */
static void o_query_labels(out_t *o, const pp_slot *s, int k)
{
	static const char *plain[5] = {"type", "target", "operation", "table", "caller"};
	static const char *fp[6] = {"type", "target", "operation", "table", "query_id", "caller"};
	bool qfp = (pp_hdr->flags & PP_F_QFP) != 0;
	const char **names = qfp ? fp : plain;
	int nf = qfp ? 6 : 5;
	if (k > nf) {
		k = nf;
	}
	const char *p = s->name, *end = s->name + s->name_len;
	for (int f = 0; f < nf; f++) {
		const char *sep = p < end ? memchr(p, PP_LABEL_SEP, (size_t) (end - p)) : NULL;
		const char *fe = sep ? sep : end;
		o_str(o, f ? "\",": "");
		o_str(o, names[f]);
		o_str(o, "=\"");
		if (f < k) {
			o_label(o, p, p < end ? (size_t) (fe - p) : 0);
		} else {
			o_str(o, "other");
		}
		p = sep ? sep + 1 : end;
	}
	o_str(o, "\"");
}

static void o_query(out_t *o, bool calls, const pp_slot *s, int k, const snap_t *v)
{
	static const char *st[3] = {"ok", "exception", "abort"};
	bool z = zeros();
	if (!calls) {
		if (v->timed || z) {
			o_str(o, "php_db_query_duration_seconds_total{");
			o_query_labels(o, s, k);
			o_str(o, "} ");
			o_secs(o, v->sum);
			o_str(o, "\n");
		}
		return;
	}
	for (int j = 0; j < 3; j++) {
		if (v->calls[j] || z) {
			o_str(o, "php_db_queries_total{");
			o_query_labels(o, s, k);
			o_str(o, ",status=\"");
			o_str(o, st[j]);
			o_str(o, "\"} ");
			o_u64(o, v->calls[j]);
			o_str(o, "\n");
		}
	}
}

/*
 * One step of php_db_queries_total or php_db_query_duration_seconds_total:
 * the shapes with series of their own, then (function_metrics = top) one
 * caller="other" series per shape for those outside the top set, then the
 * all-"other" slot over max_queries. False once the family is out.
 */
static bool scrape_query(conn_t *c, out_t *o)
{
	uint32_t nb = pp_hdr->nbounds, lo = query_lo(), end = lo + pp_hdr->max_queries;
	bool calls = c->fam == F_DB_CALLS;

	if (c->idx == 0) {
		o_family(o, calls ? "php_db_queries_total" : "php_db_query_duration_seconds_total", "counter", calls
			? "Database queries by client type, target (from the connection, with connection_lifetime), "
			  "operation (the first keyword: select, insert, update, delete, other), table (the first after "
			  "FROM, INTO or UPDATE, lowercased; \"\" when none), caller (the nearest observed function below) "
			  "and status. Never their values. caller=\"other\": shapes outside the top set (function_metrics = "
			  "top); every label \"other\": shapes over php_prometheus.max_queries."
			: "Total wall time of the sampled queries counted in php_db_queries_total.");
		c->idx = lo;
	}
	while (c->idx < end) {
		uint32_t i = c->idx++;
		const pp_slot *s = &pp_slots[i];
		if (!live(__atomic_load_n(&s->state, __ATOMIC_ACQUIRE)) || !(s->kind & PP_KIND_QUERY)
				|| is_alias(c, i) || !shown(c, i)) {
			continue;
		}
		snap_t v;
		memset(&v, 0, sizeof(v));
		snap_add(&v, s, nb);
		for (uint32_t a = 0; a < c->naliases; a++) {
			if (c->alias_to[a] == i) {
				snap_add(&v, &pp_slots[c->alias_from[a]], nb);
			}
		}
		o_query(o, calls, s, 6, &v);
		return true;
	}
	while (c->idx < end + c->nqhid) {
		uint32_t g = c->idx - end;
		const pp_slot *s = &pp_slots[c->qhid[g]];
		snap_t v;
		memset(&v, 0, sizeof(v));
		do {
			snap_add(&v, &pp_slots[c->qhid[g]], nb);
			g++;
		} while (g < c->nqhid && hid_cmp(c->qhid[g - 1], c->qhid[g]) == 0);
		c->idx = end + g;
		o_query(o, calls, s, (pp_hdr->flags & PP_F_QFP) ? 5 : 4, &v); /* all but the caller */
		return true;
	}
	if (c->idx == end + c->nqhid) {
		c->idx++;
		snap_t v;
		memset(&v, 0, sizeof(v));
		snap_add(&v, &pp_slots[PP_QUERY_OTHER], nb);
		if (v.calls[0] + v.calls[1] + v.calls[2]) {
			o_query(o, calls, &pp_slots[PP_QUERY_OTHER], 0, &v);
			return true;
		}
	}
	return false;
}

/* php_db_query_info: one series per stored statement; false once out */
static bool scrape_stmt_info(conn_t *c, out_t *o)
{
	static const char hex[] = "0123456789abcdef";
	if (c->idx == 0) {
		o_family(o, "php_db_query_info", "gauge",
			"The normalized statement of each query_id, always 1: values, numbers and placeholders as ?, "
			"lists as (?), comments dropped, cut at 1008 bytes (\"...\" at the end). "
			"php_prometheus.query_fingerprint.");
	}
	pp_stmt_text *t = (pp_stmt_text *) ((char *) pp_hdr + pp_hdr->stmts_offset);
	while (c->idx < pp_hdr->max_queries) {
		const pp_stmt_text *e = &t[c->idx++];
		if (__atomic_load_n(&e->state, __ATOMIC_ACQUIRE) != PP_SLOT_READY) {
			continue;
		}
		bool dup = false; /* two processes claimed the same statement at once: write it once */
		for (uint32_t j = 0; j + 1 < c->idx && !dup; j++) {
			dup = __atomic_load_n(&t[j].state, __ATOMIC_ACQUIRE) == PP_SLOT_READY && t[j].qid == e->qid;
		}
		if (dup) {
			continue;
		}
		char id[12];
		for (int k = 0; k < 12; k++) {
			id[k] = hex[(e->qid >> (44 - 4 * k)) & 15];
		}
		o_str(o, "php_db_query_info{query_id=\"");
		o_mem(o, id, 12);
		o_str(o, "\",statement=\"");
		o_label(o, e->text, e->len);
		if (e->truncated) {
			o_str(o, "...");
		}
		o_str(o, "\"} 1\n");
		return true;
	}
	return false;
}

/* Write one bounded step of the scrape. Returns false once everything is out. */
static bool scrape_step(conn_t *c, out_t *o)
{
	uint32_t nb = pp_hdr->nbounds, ns = pp_hdr->nslots;
	bool z = zeros();

	while (c->fam < F_END) {
		if (c->fam <= F_OUT) {
			if (fams[c->fam].need && !(pp_hdr->flags & fams[c->fam].need)) {
				c->fam++;
				continue;
			}
			if (c->idx == 0) {
				o_family(o, fams[c->fam].name, fams[c->fam].type, fams[c->fam].help);
				c->idx = PP_FIRST_NAMED;
			}
			while (c->idx < ns) {
				uint32_t i = c->idx++;
				const pp_slot *s = &pp_slots[i];
				if (!live(__atomic_load_n(&s->state, __ATOMIC_ACQUIRE)) || (s->kind & PP_KIND_NOT_FN)
						|| is_alias(c, i) || !shown(c, i)) {
					continue;
				}
				snap_t v;
				memset(&v, 0, sizeof(v));
				snap_add(&v, s, nb);
				bool act = active(c, i);
				for (uint32_t a = 0; a < c->naliases; a++) {
					if (c->alias_to[a] == i) {
						snap_add(&v, &pp_slots[c->alias_from[a]], nb);
						act = act || active(c, c->alias_from[a]);
					}
				}
				o_slot_family(o, c->fam, s->name, s->name_len, s->category, &v, act);
				return true;
			}
			/* name="other", one series per category: its hidden slot, and
			 * with function_metrics = top the functions outside the top sets.
			 * No last-value gauge: a hidden slot can't tell which call was last.
			 * Without function_metrics every call lands there: the category
			 * totals say the same, so none */
			while (c->fam != F_LAST && (pp_hdr->flags & PP_F_FN) && c->idx < ns + pp_hdr->ncats) {
				uint32_t k = c->idx++ - ns;
				snap_t v = c->cat_other[k];
				snap_add(&v, &pp_slots[k], nb);
				if (v.calls[0] + v.calls[1] + v.calls[2] || z) {
					o_slot_family(o, c->fam, "other", 5, (uint8_t) k, &v, false);
					return true;
				}
			}
			c->fam++;
			c->idx = 0;
			return true;
		}
		if (c->fam <= F_EP_FN_CALLS) {
			uint32_t need = ep_fams[c->fam - F_EP_CALLS].need;
			if (!(pp_hdr->flags & PP_F_EP) || (need && !(pp_hdr->flags & need))) {
				c->fam++;
				c->idx = 0;
				continue;
			}
			if (c->idx == 0) {
				const int k = c->fam - F_EP_CALLS;
				o_family(o, ep_fams[k].name, ep_fams[k].type, ep_fams[k].help);
				c->idx = PP_FIRST_NAMED;
			}
			while (c->idx < ns) {
				uint32_t i = c->idx++;
				const pp_slot *s = &pp_slots[i];
				if (!live(__atomic_load_n(&s->state, __ATOMIC_ACQUIRE)) || !(s->kind & PP_KIND_ENTRY)
						|| is_alias(c, i)) {
					continue;
				}
				snap_t v;
				memset(&v, 0, sizeof(v));
				snap_add(&v, s, nb);
				bool act = active(c, i);
				for (uint32_t a = 0; a < c->naliases; a++) {
					if (c->alias_to[a] == i) {
						snap_add(&v, &pp_slots[c->alias_from[a]], nb);
						act = act || active(c, c->alias_from[a]);
					}
				}
				o_ep_family(o, c->fam, s->name, s->name_len, &v, act);
				return true;
			}
			/* entrypoint="other": over max_functions; no last-value gauge */
			if (c->idx == ns && c->fam != F_EP_LAST) {
				c->idx++;
				snap_t v;
				memset(&v, 0, sizeof(v));
				snap_add(&v, &pp_slots[PP_EP_OTHER], nb);
				if (v.calls[0] + v.calls[1] + v.calls[2] || z) {
					o_ep_family(o, c->fam, "other", 5, &v, false);
				}
				return true;
			}
			c->fam++;
			c->idx = 0;
			return true;
		}
		if (c->fam == F_EP_ERR) {
			if (!(pp_hdr->flags & PP_F_EP_ERR)) {
				c->fam++;
				c->idx = 0;
				continue;
			}
			if (c->idx == 0) {
				o_family(o, "php_entrypoint_errors_total", "counter",
					"Errors raised, by the entrypoint whose call raised them (\"\" outside any entrypoint) and level; "
					"counted as php_errors_total is. php_prometheus.entrypoint_errors.");
				c->idx = PP_FIRST_NAMED;
			}
			uint32_t end = PP_FIRST_NAMED + pp_hdr->max_functions;
			while (c->idx < end) {
				const pp_slot *s = &pp_slots[c->idx++];
				if (!live(__atomic_load_n(&s->state, __ATOMIC_ACQUIRE)) || !(s->kind & PP_KIND_EP_ERR)) {
					continue;
				}
				if (s->name_len && s->name[0] == PP_EXC_MARK) {
					continue; /* an exception class: php_entrypoint_exceptions_total */
				}
				uint64_t n = __atomic_load_n(&s->calls[0], __ATOMIC_RELAXED);
				const char *sep = memchr(s->name, PP_LABEL_SEP, s->name_len);
				if ((!n && !z) || !sep) {
					continue;
				}
				o_str(o, "php_entrypoint_errors_total{entrypoint=\"");
				o_label(o, sep + 1, s->name_len - (size_t) (sep + 1 - s->name));
				o_str(o, "\",level=\"");
				o_label(o, s->name, (size_t) (sep - s->name));
				o_str(o, "\"} ");
				o_u64(o, n);
				o_str(o, "\n");
				return true;
			}
			c->fam++;
			c->idx = 0;
			continue;
		}
		if (c->fam == F_EP_EXC) {
			if (!(pp_hdr->flags & PP_F_EP_EXC)) {
				c->fam++;
				c->idx = 0;
				continue;
			}
			if (c->idx == 0) {
				o_family(o, "php_entrypoint_exceptions_total", "counter",
					"Entrypoint calls that ended with status=\"exception\", by the class of the exception that "
					"escaped them; exceptions caught inside the call don't count. php_prometheus.entrypoint_exceptions.");
				c->idx = PP_FIRST_NAMED;
			}
			uint32_t end = PP_FIRST_NAMED + pp_hdr->max_functions;
			while (c->idx < end) {
				const pp_slot *s = &pp_slots[c->idx++];
				if (!live(__atomic_load_n(&s->state, __ATOMIC_ACQUIRE)) || !(s->kind & PP_KIND_EP_ERR)
						|| !s->name_len || s->name[0] != PP_EXC_MARK) {
					continue;
				}
				uint64_t n = __atomic_load_n(&s->calls[0], __ATOMIC_RELAXED);
				const char *sep = memchr(s->name, PP_LABEL_SEP, s->name_len);
				if ((!n && !z) || !sep) {
					continue;
				}
				o_str(o, "php_entrypoint_exceptions_total{entrypoint=\"");
				o_label(o, sep + 1, s->name_len - (size_t) (sep + 1 - s->name));
				o_str(o, "\",class=\"");
				o_label(o, s->name + 1, (size_t) (sep - s->name - 1));
				o_str(o, "\"} ");
				o_u64(o, n);
				o_str(o, "\n");
				return true;
			}
			c->fam++;
			c->idx = 0;
			continue;
		}
		if (c->fam == F_CALLER_CALLS || c->fam == F_CALLER_TIME) {
			if (!(pp_hdr->flags & PP_F_CALLER)) {
				c->fam++;
				c->idx = 0;
				continue;
			}
			if (scrape_caller(c, o)) {
				return true;
			}
			c->fam++;
			c->idx = 0;
			continue;
		}
		if (c->fam == F_DB_CALLS || c->fam == F_DB_TIME) {
			if (!(pp_hdr->flags & PP_F_QUERY)) {
				c->fam++;
				c->idx = 0;
				continue;
			}
			if (scrape_query(c, o)) {
				return true;
			}
			c->fam++;
			c->idx = 0;
			continue;
		}
		if (c->fam == F_DB_INFO) {
			if (!(pp_hdr->flags & PP_F_QFP)) {
				c->fam++;
				c->idx = 0;
				continue;
			}
			if (scrape_stmt_info(c, o)) {
				return true;
			}
			c->fam++;
			c->idx = 0;
			continue;
		}
		if (c->fam >= F_EP_RUNNING && c->fam <= F_EP_LAST_END) {
			if (!(pp_hdr->flags & PP_F_LIVE)) {
				c->fam++;
				c->idx = 0;
				continue;
			}
			if (scrape_live(c, o)) {
				return true;
			}
			c->fam++;
			c->idx = 0;
			continue;
		}
		if (c->fam == F_RUN || c->fam == F_WORKER) {
			if (c->fam == F_RUN && (pp_hdr->flags & PP_F_RUN)) {
				o_run(o);
			} else if (c->fam == F_WORKER && (pp_hdr->flags & PP_F_LIFE)) {
				o_workers(o);
			}
			c->fam++;
			c->idx = 0;
			return true;
		}
		if (c->fam <= F_HTTP_PHASE) {
			uint32_t need = cn_fams[c->fam - F_CN_OPENED].need;
			if (!(pp_hdr->flags & PP_F_CONN) || (need && !(pp_hdr->flags & need))) {
				c->fam++;
				c->idx = 0;
				continue;
			}
			bool http = c->fam >= F_HTTP_REQ;
			if (c->idx == 0) {
				const int k = c->fam - F_CN_OPENED;
				o_family(o, cn_fams[k].name, cn_fams[k].type, cn_fams[k].help);
				c->idx = PP_TG_OTHER;
			}
			while (c->idx < ns) {
				uint32_t i = c->idx++;
				const pp_slot *s = &pp_slots[i];
				if (i == PP_FIRST_NAMED) {
					/* past the hidden slots: on to the target region */
					c->idx = i = PP_FIRST_NAMED + pp_hdr->max_functions + pp_hdr->max_entrypoints;
					if (i >= ns) {
						break;
					}
					c->idx++;
					s = &pp_slots[i];
				}
				if (!live(__atomic_load_n(&s->state, __ATOMIC_ACQUIRE))
						|| !(s->kind & (http ? PP_KIND_HTTP : PP_KIND_CONN)) || (s->kind & PP_KIND_EPPAIR)
						|| is_alias(c, i)) {
					continue;
				}
				if (c->fam == F_CN_OPEN || c->fam == F_CN_AGE) {
					uint64_t n = 0, oldest = 0;
					open_of(i, &n, &oldest);
					for (uint32_t a = 0; a < c->naliases; a++) {
						if (c->alias_to[a] == i) {
							open_of(c->alias_from[a], &n, &oldest);
						}
					}
					if (n || (z && c->fam == F_CN_OPEN)) {
						o_str(o, cn_fams[c->fam - F_CN_OPENED].name);
						o_str(o, "{");
						o_cn_labels(o, s->name, s->name_len, true);
						o_str(o, "} ");
						if (c->fam == F_CN_OPEN) {
							o_u64(o, n);
						} else {
							uint64_t now = mono_ns();
							o_secs(o, now > oldest ? now - oldest : 0);
						}
						o_str(o, "\n");
					}
					return true;
				}
				snap_t v;
				memset(&v, 0, sizeof(v));
				snap_add(&v, s, nb);
				bool act = active(c, i);
				for (uint32_t a = 0; a < c->naliases; a++) {
					if (c->alias_to[a] == i) {
						snap_add(&v, &pp_slots[c->alias_from[a]], nb);
						act = act || active(c, c->alias_from[a]);
					}
				}
				o_cn_family(o, c->fam, s, &v, act, i < PP_FIRST_NAMED);
				return true;
			}
			c->fam++;
			c->idx = 0;
			return true;
		}
		if (c->fam >= F_EPCN_OPENED && c->fam <= F_EPHTTP_REQ) {
			static const struct { const char *name, *type, *help; } fams[] = {
				{"php_entrypoint_connections_opened_total", "counter",
				 "Connects by the entrypoint whose call made them (\"\" outside any), type, target, persistent "
				 "and status, counted as php_connections_opened_total is. php_prometheus.entrypoint_connections."},
				{"php_entrypoint_connection_connect_seconds_total", "counter",
				 "Total wall time of connect calls by entrypoint, type, target and persistent. "
				 "php_prometheus.entrypoint_connections."},
				{"php_entrypoint_http_client_requests_total", "counter",
				 "curl transfers by the entrypoint whose call made them, target and connection (new or reused). "
				 "php_prometheus.entrypoint_connections."},
			};
			const int k = c->fam - F_EPCN_OPENED;
			bool http = c->fam == F_EPHTTP_REQ;
			if (!(pp_hdr->flags & PP_F_EP_CONN)) {
				c->fam++;
				c->idx = 0;
				continue;
			}
			if (c->idx == 0) {
				o_family(o, fams[k].name, fams[k].type, fams[k].help);
				c->idx = PP_FIRST_NAMED + pp_hdr->max_functions + pp_hdr->max_entrypoints;
			}
			while (c->idx < ns) {
				const pp_slot *s = &pp_slots[c->idx++];
				if (!live(__atomic_load_n(&s->state, __ATOMIC_ACQUIRE)) || !(s->kind & PP_KIND_EPPAIR)
						|| !(s->kind & (http ? PP_KIND_HTTP : PP_KIND_CONN))) {
					continue;
				}
				/* the entrypoint is the last field */
				const char *e = s->name + s->name_len;
				while (e > s->name && e[-1] != PP_LABEL_SEP) {
					e--;
				}
				if (e == s->name) {
					continue;
				}
				size_t base = (size_t) (e - 1 - s->name), elen = s->name_len - base - 1;
				uint64_t v[2] = {__atomic_load_n(&s->calls[0], __ATOMIC_RELAXED),
					__atomic_load_n(&s->calls[1], __ATOMIC_RELAXED)};
				bool any = false;
				if (c->fam == F_EPCN_TIME) {
					uint64_t t = __atomic_load_n(&s->sum_ns, __ATOMIC_RELAXED);
					if (!__atomic_load_n(&s->timed, __ATOMIC_RELAXED) && !z) {
						continue;
					}
					o_str(o, fams[k].name);
					o_str(o, "{entrypoint=\"");
					o_label(o, e, elen);
					o_str(o, "\",");
					o_cn_labels(o, s->name, base, true);
					o_str(o, "} ");
					o_secs(o, t);
					o_str(o, "\n");
					return true;
				}
				for (int j = 0; j < 2; j++) {
					if (!v[j] && !z) {
						continue;
					}
					any = true;
					o_str(o, fams[k].name);
					o_str(o, "{entrypoint=\"");
					o_label(o, e, elen);
					if (http) {
						o_str(o, "\",target=\"");
						o_label(o, s->name, base);
						o_str(o, j ? "\",connection=\"reused\"} " : "\",connection=\"new\"} ");
					} else {
						o_str(o, "\",");
						o_cn_labels(o, s->name, base, true);
						o_str(o, j ? ",status=\"error\"} " : ",status=\"ok\"} ");
					}
					o_u64(o, v[j]);
					o_str(o, "\n");
				}
				if (any) {
					return true;
				}
			}
			c->fam++;
			c->idx = 0;
			continue;
		}
		if (c->fam == F_CAT_CALLS || c->fam == F_CAT_TIME) {
			bool calls = c->fam == F_CAT_CALLS;
			const char *m = calls ? "php_category_calls_total" : "php_category_duration_seconds_total";
			o_family(o, m, "counter", calls
				? "Calls by category of the called function, all outcomes; same leaf rule as php_function_calls_total."
				: "Total wall time of sampled calls by category, measured as in php_function_duration_seconds_total.");
			for (uint32_t i = 0; i < pp_hdr->ncats; i++) {
				const agg_t *a = &c->cats[i];
				if ((calls ? a->calls : a->timed) || z) {
					o_cat_line(o, m, pp_hdr->cat_names[i], calls ? a->calls : a->sum, !calls);
				}
			}
			c->fam++;
			return true;
		}
		if (c->fam == F_CAT_HIST) {
			if (!(pp_hdr->flags & PP_F_CAT_HIST)) {
				c->fam++;
				continue;
			}
			if (c->idx == 0) {
				o_family(o, "php_category_duration_seconds_histogram", "histogram",
					"Durations of sampled calls by category, measured as in php_function_duration_seconds_total.");
			}
			while (c->idx < pp_hdr->ncats) {
				const agg_t *a = &c->cats[c->idx];
				const char *n = pp_hdr->cat_names[c->idx++];
				if (a->timed || z) {
					o_hist(o, "php_category_duration_seconds_histogram", "category", n, strlen(n), -1, a->b, a->sum);
					return true;
				}
			}
			c->fam++;
			c->idx = 0;
			continue;
		}
		if (c->fam == F_RUNTIME) {
			o_family(o, "php_errors_total", "counter",
				"Errors raised, by level, counted before error_reporting, @ and error handlers apply.");
			for (int i = 0; level_names[i]; i++) {
				uint64_t n = __atomic_load_n(&pp_hdr->errors[i], __ATOMIC_RELAXED);
				if (n || z) {
					o_str(o, "php_errors_total{level=\"");
					o_str(o, level_names[i]);
					o_str(o, "\"} ");
					o_u64(o, n);
					o_str(o, "\n");
				}
			}
			o_simple(o, "php_gc_runs_total", "counter", "Runs of the garbage collector's cycle collection.",
				__atomic_load_n(&pp_hdr->gc_runs, __ATOMIC_RELAXED), false);
			o_simple(o, "php_gc_collected_total", "counter", "Values freed by the cycle collector.",
				__atomic_load_n(&pp_hdr->gc_collected, __ATOMIC_RELAXED), false);
			o_simple(o, "php_autoload_calls_total", "counter", "Class autoload attempts.",
				__atomic_load_n(&pp_hdr->autoload_calls, __ATOMIC_RELAXED), false);
			o_simple(o, "php_autoload_seconds_total", "counter", "Wall time spent in class autoloading.",
				__atomic_load_n(&pp_hdr->autoload_ns, __ATOMIC_RELAXED), true);
			c->fam++;
			return true;
		}
		if (c->fam == F_META) {
			o_simple(o, "php_prometheus_functions_tracked", "gauge",
				"Functions with their own name series.", c->tracked, false);
			o_simple(o, "php_prometheus_max_functions", "gauge",
				"php_prometheus.max_functions: functions that can have their own name series.",
				pp_hdr->max_functions, false);
			if (pp_hdr->flags & PP_F_EP) {
				o_simple(o, "php_prometheus_entrypoints_tracked", "gauge",
					"Entrypoints with their own entrypoint series.", c->ep_tracked, false);
				o_simple(o, "php_prometheus_max_entrypoints", "gauge",
					"php_prometheus.max_entrypoints: entrypoints that can have their own series.",
					pp_hdr->max_entrypoints, false);
			}
			if (pp_hdr->flags & PP_F_CONN) {
				o_simple(o, "php_prometheus_targets_tracked", "gauge",
					"Target slots in use: one per type, target and persistence, and one more per curl target for its requests.", c->tg_tracked, false);
				o_simple(o, "php_prometheus_max_targets", "gauge",
					"php_prometheus.max_targets: connection targets that can have their own series.",
					pp_hdr->max_targets, false);
				o_simple(o, "php_prometheus_targets_overflow_total", "counter",
					"Connects and curl transfers counted under target=\"other\" because every target slot was taken.",
					__atomic_load_n(&pp_hdr->targets_overflow, __ATOMIC_RELAXED), false);
				if (pp_hdr->flags & PP_F_CONN_LIFE) {
					o_simple(o, "php_prometheus_connections_untracked_total", "counter",
						"Successful connects left out of php_connections_open: the open table (4096 per process "
						"group, 256 per thread) was full.",
						__atomic_load_n(&pp_hdr->conns_untracked, __ATOMIC_RELAXED), false);
				}
			}
			if (pp_hdr->flags & PP_F_LIVE) {
				o_simple(o, "php_prometheus_entrypoints_untracked_total", "counter",
					"Entrypoint calls left out of php_entrypoints_in_progress: the in-progress table (1024 per "
					"process group) was full.", __atomic_load_n(&pp_hdr->running_untracked, __ATOMIC_RELAXED), false);
			}
			if (pp_hdr->flags & PP_F_FN) {
				o_simple(o, "php_prometheus_overflow_calls_total", "counter",
					"Calls counted under name=\"other\": functions over max_functions or outside include.",
					c->other.calls[0] + c->other.calls[1] + c->other.calls[2], false);
			}
			o_simple(o, "php_prometheus_recycled_slots_total", "counter",
				"Named slots freed after php_prometheus.slot_idle_expiry seconds without a call, "
				"while the table was over 90% full; their counts stay in the category totals.",
				__atomic_load_n(&pp_hdr->recycled_slots, __ATOMIC_RELAXED), false);
			o_simple(o, "php_prometheus_sampled_calls_total", "counter",
				"Calls whose duration was measured.", c->sampled, false);
			o_simple(o, "php_prometheus_untimed_calls_total", "counter",
				"Calls counted without timing because the per-thread stack was full (php_prometheus.max_stack).",
				__atomic_load_n(&pp_hdr->untimed_calls, __ATOMIC_RELAXED), false);
			o_simple(o, "php_prometheus_workers", "gauge",
				"PHP processes of this group that ran code and are still alive.", c->workers, false);
			o_simple(o, "php_prometheus_scrape_duration_seconds", "gauge",
				"Time the previous scrape took to write, from its first byte to its last.", last_scrape_ns, true);
			o_simple(o, "php_prometheus_shm_bytes", "gauge",
				"Size of the shared memory block.", pp_hdr->total_bytes, false);
			o_family(o, "php_prometheus_info", "gauge", "Build and settings of the extension; always 1.");
			o_str(o, "php_prometheus_info{version=\"" PHP_PROMETHEUS_VERSION "\",php_version=\"");
			o_str(o, pp_cfg.php_version);
			o_str(o, "\",mode=\"");
			o_str(o, mode_names[pp_hdr->mode < 3 ? pp_hdr->mode : 0]);
			o_str(o, "\",function_hook=\"");
			o_str(o, pp_cfg.hook == PP_HOOK_EXECUTE ? "execute" : "observer");
			o_str(o, "\",type=\"");
			o_str(o, pp_cfg.type);
			o_str(o, "\"} 1\n");
			c->fam++;
			return true;
		}
	}
	return false;
}

/* ---------------------------------------------------------------- http */

static void conn_close(conn_t *c)
{
	if (c->metrics && c->finished) {
		last_scrape_ns = mono_ns() - c->t0;
	}
	close(c->fd);
	c->state = C_FREE;
	c->fd = -1;
}

static void respond(conn_t *c, const char *status, const char *extra, const char *body)
{
	out_t o = {c->out, 0, OUT_CAP};
	o_str(&o, "HTTP/1.1 ");
	o_str(&o, status);
	o_str(&o, "\r\nContent-Type: text/plain; charset=utf-8\r\nConnection: close\r\n");
	o_str(&o, extra);
	o_str(&o, "\r\n");
	o_str(&o, body);
	c->outlen = o.n;
	c->outpos = 0;
	c->finished = true;
	c->state = C_WRITE;
	c->deadline = mono_ms() + WRITE_MS;
}

static bool ieq(const char *a, const char *b, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		char x = a[i], y = b[i];
		if (x >= 'A' && x <= 'Z') {
			x = (char) (x + 32);
		}
		if (y >= 'A' && y <= 'Z') {
			y = (char) (y + 32);
		}
		if (x != y) {
			return false;
		}
	}
	return true;
}

/* constant time in the token's length */
static bool token_ok(const char *head, size_t len)
{
	if (pp_cfg.token_len == 0) {
		return true;
	}
	for (size_t i = 0; i + 2 < len; i++) {
		if (head[i] != '\n') {
			continue;
		}
		const char *h = head + i + 1;
		size_t rest = len - i - 1;
		if (rest < 22 || !ieq(h, "authorization: bearer ", 22)) {
			continue;
		}
		const char *v = h + 22;
		size_t vlen = 0;
		while (22 + vlen < rest && v[vlen] != '\r' && v[vlen] != '\n') {
			vlen++;
		}
		unsigned diff = (unsigned) (vlen ^ pp_cfg.token_len);
		for (size_t k = 0; k < pp_cfg.token_len; k++) {
			diff |= (unsigned) (unsigned char) (pp_cfg.token[k] ^ (k < vlen ? v[k] : 0));
		}
		return diff == 0;
	}
	return false;
}

static void handle_request(conn_t *c)
{
	const char *h = c->in;
	size_t len = c->inlen;

	if (len < 4 || memcmp(h, "GET ", 4) != 0) {
		const char *sp = memchr(h, ' ', len);
		if (!sp) {
			respond(c, "400 Bad Request", "", "bad request\n");
		} else {
			respond(c, "405 Method Not Allowed", "Allow: GET\r\n", "only GET\n");
		}
		return;
	}
	const char *path = h + 4;
	const char *end = memchr(path, ' ', len - 4);
	if (!end) {
		respond(c, "400 Bad Request", "", "bad request\n");
		return;
	}
	size_t plen = (size_t) (end - path);
	const char *q = memchr(path, '?', plen);
	if (q) {
		plen = (size_t) (q - path);
	}

	if (plen == 8 && memcmp(path, "/healthz", 8) == 0) {
		respond(c, "200 OK", "", "ok\n");
		return;
	}
	if (!(plen == 8 && memcmp(path, "/metrics", 8) == 0)) {
		respond(c, "404 Not Found", "", "only /metrics and /healthz\n");
		return;
	}
	if (!token_ok(h, len)) {
		respond(c, "401 Unauthorized", "WWW-Authenticate: Bearer\r\n", "unauthorized\n");
		return;
	}
	if (pp_hdr->magic != PP_SHM_MAGIC || pp_hdr->version != PP_SHM_VERSION) {
		respond(c, "500 Internal Server Error", "", "shared memory layout mismatch\n");
		return;
	}

	scrape_prepare(c);
	out_t o = {c->out, 0, OUT_CAP};
	o_str(&o, "HTTP/1.1 200 OK\r\nContent-Type: text/plain; version=0.0.4; charset=utf-8\r\n"
		"Connection: close\r\n\r\n");
	c->outlen = o.n;
	c->outpos = 0;
	c->metrics = true;
	c->finished = false;
	c->fam = F_CALLS;
	c->idx = 0;
	c->state = C_WRITE;
	c->deadline = mono_ms() + WRITE_MS;
}

static void refill(conn_t *c)
{
	if (c->outpos) {
		memmove(c->out, c->out + c->outpos, c->outlen - c->outpos);
		c->outlen -= c->outpos;
		c->outpos = 0;
	}
	while (!c->finished && OUT_CAP - c->outlen >= UNIT_MAX) {
		out_t o = {c->out + c->outlen, 0, OUT_CAP - c->outlen};
		if (!scrape_step(c, &o)) {
			c->finished = true;
		}
		c->outlen += o.n;
	}
}

static void on_readable(conn_t *c)
{
	for (;;) {
		ssize_t r = recv(c->fd, c->in + c->inlen, IN_CAP - c->inlen, 0);
		if (r > 0) {
			c->inlen += (size_t) r;
			if (c->inlen >= 4 && memmem(c->in, c->inlen, "\r\n\r\n", 4)) {
				handle_request(c);
				return;
			}
			if (c->inlen == IN_CAP) {
				respond(c, "431 Request Header Fields Too Large", "", "request too large\n");
				return;
			}
			continue;
		}
		if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
			return;
		}
		conn_close(c);
		return;
	}
}

static void on_writable(conn_t *c)
{
	for (;;) {
		if (c->outpos == c->outlen) {
			if (c->finished) {
				shutdown(c->fd, SHUT_WR);
				conn_close(c);
				return;
			}
			refill(c);
			if (c->outpos == c->outlen && c->finished) {
				continue;
			}
		}
		ssize_t w = send(c->fd, c->out + c->outpos, c->outlen - c->outpos, MSG_NOSIGNAL);
		if (w > 0) {
			c->outpos += (size_t) w;
			c->deadline = mono_ms() + WRITE_MS;
			if (c->metrics && !c->finished && c->outlen - c->outpos < UNIT_MAX) {
				refill(c);
			}
			continue;
		}
		if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
			return;
		}
		conn_close(c);
		return;
	}
}

/* ---------------------------------------------------------------- process */

static void say(const char *s)
{
	ssize_t r = write(2, s, strlen(s));
	(void) r;
}

static void say_u64(uint64_t v)
{
	char b[24];
	out_t o = {b, 0, sizeof(b) - 1};
	o_u64(&o, v);
	b[o.n] = 0;
	say(b);
}

static int try_listen(void)
{
	for (uint32_t port = pp_cfg.port_lo; port <= pp_cfg.port_hi; port++) {
		int fd = socket(pp_cfg.family, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
		if (fd < 0) {
			return -errno;
		}
		int one = 1;
		setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
		int rc;
		if (pp_cfg.family == AF_INET6) {
			struct sockaddr_in6 a;
			memset(&a, 0, sizeof(a));
			a.sin6_family = AF_INET6;
			a.sin6_port = htons((uint16_t) port);
			memcpy(&a.sin6_addr, pp_cfg.addr, 16);
			rc = bind(fd, (struct sockaddr *) &a, sizeof(a));
		} else {
			struct sockaddr_in a;
			memset(&a, 0, sizeof(a));
			a.sin_family = AF_INET;
			a.sin_port = htons((uint16_t) port);
			memcpy(&a.sin_addr, pp_cfg.addr, 4);
			rc = bind(fd, (struct sockaddr *) &a, sizeof(a));
		}
		if (rc == 0 && listen(fd, 64) == 0) {
			return fd;
		}
		int err = errno;
		close(fd);
		if (err != EADDRINUSE || port == pp_cfg.port_hi) {
			return -err;
		}
	}
	return -EADDRINUSE;
}

static void close_inherited(int keep)
{
	int devnull = open("/dev/null", O_RDWR);
	if (devnull >= 0) {
		dup2(devnull, 0);
		dup2(devnull, 1);
		if (devnull > 2) {
			close(devnull);
		}
	}
	if (keep != 3) {
		dup2(keep, 3);
		close(keep);
	}
#if defined(SYS_close_range)
	if (syscall(SYS_close_range, 4u, ~0u, 0u) == 0) {
		return;
	}
#endif
	struct rlimit rl;
	long max = getrlimit(RLIMIT_NOFILE, &rl) == 0 && rl.rlim_cur != RLIM_INFINITY ? (long) rl.rlim_cur : 65536;
	for (long fd = 4; fd < max; fd++) {
		close((int) fd);
	}
}

static void drop_privileges(void)
{
	if (!pp_cfg.drop_privileges) {
		return;
	}
	/* raw syscalls act on this (only) thread, without glibc's setxid broadcast */
	if (syscall(SYS_setgroups, 0, NULL) != 0
			|| syscall(SYS_setgid, pp_cfg.gid) != 0
			|| syscall(SYS_setuid, pp_cfg.uid) != 0
			|| getuid() == 0 || geteuid() == 0) {
		say("php_prometheus: listener could not drop root privileges; exiting\n");
		_exit(1);
	}
}

static void listener_main(int live_rd)
{
	/* inherited handlers may point into a runtime this process doesn't have */
	struct sigaction dfl;
	memset(&dfl, 0, sizeof(dfl));
	dfl.sa_handler = SIG_DFL;
	for (int s = 1; s < NSIG; s++) {
		sigaction(s, &dfl, NULL);
	}
	dfl.sa_handler = SIG_IGN;
	sigaction(SIGPIPE, &dfl, NULL);
	sigset_t none;
	sigemptyset(&none);
	sigprocmask(SIG_SETMASK, &none, NULL);

	close_inherited(live_rd);
	live_rd = 3;
#ifdef __linux__
	prctl(PR_SET_NAME, "php-prometheus", 0, 0, 0);
#endif
	drop_privileges();
#ifdef __linux__
	prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0);
#endif

	for (int i = 0; i < MAX_CONNS; i++) {
		conns[i].state = C_FREE;
		conns[i].fd = -1;
	}
	/* activity table for gauge expiry and slot recycling: listener memory only, 24 bytes per slot */
	void *p = mmap(NULL, (size_t) pp_hdr->nslots * sizeof(seen_t), PROT_READ | PROT_WRITE,
		MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	seen = p == MAP_FAILED ? NULL : p; /* without it, gauges just never expire */
	/* function_metrics = top with caller_categories: per connection, the caller
	 * pairs outside the top set (pages are only touched as they're used) */
	if (pp_hdr->fn_series && (pp_hdr->flags & (PP_F_CALLER | PP_F_QUERY))) {
		size_t one = (size_t) pp_hdr->max_functions * sizeof(uint32_t);
		size_t qone = (size_t) pp_hdr->max_queries * sizeof(uint32_t);
		void *h = mmap(NULL, (one + qone) * MAX_CONNS, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		for (int i = 0; h != MAP_FAILED && i < MAX_CONNS; i++) {
			conns[i].hid = (uint32_t *) ((char *) h + (one + qone) * (size_t) i);
			conns[i].qhid = qone ? (uint32_t *) ((char *) conns[i].hid + one) : NULL;
		}
	}

	int lfd = -1;
	bool warned = false, announced = false;
	uint64_t next_try = 0, fail_since = 0, retry_ms = RETRY_MS;
	const uint64_t born = mono_ms();

	for (;;) {
		uint64_t now = mono_ms();

		/* One line with the effective settings, once the group has lived for
		 * ANNOUNCE_MS: commands that only inspect PHP (php-fpm -m, -i, -t)
		 * end before that, and this process exits with them, silently. */
		if (!announced && now - born >= ANNOUNCE_MS) {
			say(pp_cfg.startup_line);
			announced = true;
		}

		if (lfd < 0 && now >= next_try) {
			int r = try_listen();
			if (r >= 0) {
				lfd = r;
				if (warned) {
					say("php_prometheus: now listening on port ");
					say_u64(pp_cfg.port_lo);
					say("\n");
				}
				warned = false;
				fail_since = 0;
				retry_ms = RETRY_MS;
			} else {
				/* A reload's old listener holds the port until the old group is
				 * gone, usually within seconds: retry quietly. Only a port held
				 * for WARN_MS is worth one line; after that, back off. */
				if (!fail_since) {
					fail_since = now;
				}
				if (!warned && now - fail_since >= WARN_MS) {
					say("php_prometheus: cannot listen on port ");
					say_u64(pp_cfg.port_lo);
					if (pp_cfg.port_hi != pp_cfg.port_lo) {
						say("-");
						say_u64(pp_cfg.port_hi);
					}
					say(" (errno ");
					say_u64((uint64_t) -r);
					say(r == -EADDRINUSE
						? ": address in use, another process holds the port); still retrying, up to every 30 s\n"
						: "); still retrying, up to every 30 s\n");
					warned = true;
				}
				if (now - fail_since >= WARN_MS) {
					retry_ms = retry_ms * 2 > RETRY_MAX_MS ? RETRY_MAX_MS : retry_ms * 2;
				}
				next_try = now + retry_ms;
			}
		}

		struct pollfd pfd[2 + MAX_CONNS];
		int map[2 + MAX_CONNS];
		int n = 0, free_conns = 0;
		int timeout = -1;

		pfd[n].fd = live_rd;
		pfd[n].events = POLLIN;
		map[n++] = -1;
		for (int i = 0; i < MAX_CONNS; i++) {
			conn_t *c = &conns[i];
			if (c->state == C_FREE) {
				free_conns++;
				continue;
			}
			pfd[n].fd = c->fd;
			pfd[n].events = c->state == C_READ ? POLLIN : POLLOUT;
			map[n++] = i;
			int left = c->deadline > now ? (int) (c->deadline - now) : 0;
			if (timeout < 0 || left < timeout) {
				timeout = left;
			}
		}
		int lidx = -1;
		if (lfd >= 0) {
			lidx = n;
			pfd[n].fd = lfd;
			pfd[n].events = POLLIN;
			map[n++] = -2;
		} else {
			int left = next_try > now ? (int) (next_try - now) : 0;
			if (timeout < 0 || left < timeout) {
				timeout = left;
			}
		}
		if (!announced) {
			int left = born + ANNOUNCE_MS > now ? (int) (born + ANNOUNCE_MS - now) : 0;
			if (timeout < 0 || left < timeout) {
				timeout = left;
			}
		}

		int rc = poll(pfd, (nfds_t) n, timeout);
		if (rc < 0 && errno != EINTR) {
			_exit(1);
		}
		now = mono_ms();

		if (pfd[0].revents) {
			char b;
			ssize_t r = read(live_rd, &b, 1);
			if (r == 0 || (r < 0 && errno != EINTR && errno != EAGAIN)) {
				_exit(0); /* the last PHP process of the group is gone */
			}
		}

		for (int k = 1; k < n; k++) {
			if (map[k] < 0 || !pfd[k].revents) {
				continue;
			}
			conn_t *c = &conns[map[k]];
			if (c->state == C_READ) {
				on_readable(c);
			} else if (c->state == C_WRITE) {
				on_writable(c);
			}
		}

		if (lidx >= 0 && (pfd[lidx].revents & POLLIN)) {
			for (;;) {
				int fd = accept4(lfd, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
				if (fd < 0) {
					break;
				}
				conn_t *c = NULL;
				for (int i = 0; i < MAX_CONNS && free_conns; i++) {
					if (conns[i].state == C_FREE) {
						c = &conns[i];
						break;
					}
				}
				if (!c) {
					close(fd); /* over the connection cap */
					continue;
				}
				free_conns--;
				c->fd = fd;
				c->state = C_READ;
				c->inlen = 0;
				c->metrics = false;
				c->finished = false;
				c->deadline = now + READ_MS;
			}
		}

		for (int i = 0; i < MAX_CONNS; i++) {
			if (conns[i].state != C_FREE && conns[i].deadline <= now) {
				conns[i].finished = false; /* timed out: not a finished scrape */
				conn_close(&conns[i]);
			}
		}
	}
}

/*
 * Called from MINIT. Double fork, so the listener is never a child of the
 * SAPI's own process manager (fpm, Apache, Swoole reap their children and
 * would see an unknown one).
 */
int pp_listener_start(void)
{
	int fds[2];
	if (pipe(fds) != 0) {
		return FAILURE;
	}
	/* write end: kept by PHP processes, dropped on exec */
	fcntl(fds[1], F_SETFD, FD_CLOEXEC);

	pid_t p = fork();
	if (p < 0) {
		close(fds[0]);
		close(fds[1]);
		return FAILURE;
	}
	if (p == 0) {
		close(fds[1]);
		pid_t q = fork();
		if (q == 0) {
			listener_main(fds[0]);
		}
		_exit(0);
	}
	close(fds[0]);
	while (waitpid(p, NULL, 0) < 0 && errno == EINTR) {
	}
	live_fd = fds[1];

	/* the token now lives in the listener only */
	memset(pp_cfg.token, 0, sizeof(pp_cfg.token));
	return SUCCESS;
}

void pp_listener_stop(void)
{
	if (live_fd >= 0) {
		close(live_fd);
		live_fd = -1;
	}
}
