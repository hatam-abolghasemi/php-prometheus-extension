/*
 * The exposition: what one GET /metrics streams, family by family, from the
 * shared block. Runs in the listener (see pp_http.c) under its rules.
 */
#include "pp_listener.h"

#include <errno.h>
#include <signal.h>

#include "php_prometheus.h"

#define CLAIM_MS         5000
#define CLAIM_UNKNOWN_MS 60000

seen_t  *pp_seen;
uint64_t pp_last_scrape_ns;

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

/* the length of the valid UTF-8 sequence at s, or 0 (overlong forms,
 * surrogates and code points past U+10FFFF are invalid) */
static size_t utf8_len(const unsigned char *s, size_t left)
{
	unsigned char c = s[0];
	size_t n;
	uint32_t cp;
	if (c < 0x80) {
		return 1;
	} else if (c >= 0xc2 && c <= 0xdf) {
		n = 2; cp = c & 0x1f;
	} else if (c >= 0xe0 && c <= 0xef) {
		n = 3; cp = c & 0x0f;
	} else if (c >= 0xf0 && c <= 0xf4) {
		n = 4; cp = c & 0x07;
	} else {
		return 0;
	}
	if (left < n) {
		return 0;
	}
	for (size_t i = 1; i < n; i++) {
		if ((s[i] & 0xc0) != 0x80) {
			return 0;
		}
		cp = (cp << 6) | (s[i] & 0x3f);
	}
	if ((n == 3 && (cp < 0x800 || (cp >= 0xd800 && cp <= 0xdfff))) || (n == 4 && (cp < 0x10000 || cp > 0x10ffff))) {
		return 0;
	}
	return n;
}

/* label value escaping per the text format: \ " and newline. Prometheus
 * rejects a whole scrape over one label value that isn't UTF-8 (a Latin-1
 * file or function name), so each byte that isn't part of a valid sequence
 * is written as U+FFFD. */
static void o_label(out_t *o, const char *s, size_t len)
{
	for (size_t i = 0; i < len;) {
		char c = s[i];
		size_t n = (unsigned char) c < 0x80 ? 1 : utf8_len((const unsigned char *) s + i, len - i);
		if (c == '\\') {
			o_mem(o, "\\\\", 2);
		} else if (c == '"') {
			o_mem(o, "\\\"", 2);
		} else if (c == '\n') {
			o_mem(o, "\\n", 2);
		} else if (!n) {
			o_mem(o, "\xef\xbf\xbd", 3);
			n = 1;
		} else {
			o_mem(o, s + i, n);
		}
		i += n;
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
	pp_slot drop; /* a caller pair or a query counts calls its function's slot has already counted, a target none */
	if (s->kind & (PP_KIND_CALLER | PP_KIND_QUERY | PP_KIND_CLERR | PP_KIND_TARGET)) {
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
	__atomic_store_n(&s->claimer, 0, __ATOMIC_RELAXED); /* before the next claim says whose it is */
	memset(&pp_seen[i], 0, sizeof(pp_seen[i]));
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
/* an open connection's target slot: its process reads the target's name from it */
static bool in_use(uint32_t slot)
{
	for (uint32_t i = 0; pp_opens && i < pp_hdr->max_open; i++) {
		if (__atomic_load_n(&pp_opens[i].pid, __ATOMIC_ACQUIRE) && pp_opens[i].slot == slot) {
			return true;
		}
	}
	return false;
}

/*
 * A slot whose claimer was killed before it published it: free it. The claim
 * takes well under a millisecond, so only one still there CLAIM_MS later is
 * looked at, and only a dead process's; one killed before it left its pid
 * (claimer 0) is freed after a minute.
 */
static void free_stuck_claims(uint64_t now_ms)
{
	for (uint32_t i = PP_FIRST_NAMED; i < pp_hdr->nslots; i++) {
		pp_slot *s = &pp_slots[i];
		if (EXPECTED(__atomic_load_n(&s->state, __ATOMIC_ACQUIRE) != PP_SLOT_CLAIMING)) {
			continue;
		}
		if (!pp_seen[i].retire_ms) {
			pp_seen[i].retire_ms = now_ms;
			continue;
		}
		uint64_t age = now_ms - pp_seen[i].retire_ms;
		int32_t by = (int32_t) __atomic_load_n(&s->claimer, __ATOMIC_ACQUIRE);
		if (by ? age < CLAIM_MS || kill(by, 0) == 0 || errno != ESRCH : age < CLAIM_UNKNOWN_MS) {
			continue;
		}
		memset(&pp_seen[i], 0, sizeof(pp_seen[i]));
		s->hash = 0;
		s->name_len = 0;
		__atomic_store_n(&s->claimer, 0, __ATOMIC_RELAXED);
		__atomic_store_n(&s->state, PP_SLOT_TOMBSTONE, __ATOMIC_RELEASE);
	}
}

/* one region of named slots: [lo, lo + n) */
static void recycle_region(uint64_t now_ms, uint64_t expiry_ms, uint32_t lo, uint32_t n)
{
	uint64_t grace_ms = expiry_ms < 5000 ? expiry_ms : 5000;
	uint32_t used = 0;

	for (uint32_t i = lo; i < lo + n; i++) {
		uint32_t st = __atomic_load_n(&pp_slots[i].state, __ATOMIC_ACQUIRE);
		if (st == PP_SLOT_RETIRING && now_ms - pp_seen[i].retire_ms >= grace_ms) {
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
		if (pp_seen[i].changed_ms && now_ms - pp_seen[i].changed_ms >= expiry_ms
				&& !(s->kind & PP_KIND_EP_ERR) /* folding would add errors to a category's calls */
				&& !((s->kind & PP_KIND_CONN) && in_use(i))
				&& __atomic_compare_exchange_n(&s->state, &expected, PP_SLOT_RETIRING, false,
					__ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
			__atomic_add_fetch(&s->gen, 1, __ATOMIC_RELAXED);
			pp_seen[i].retire_ms = now_ms;
			need--;
		}
	}
}

/* functions, entrypoints, targets and queries each in their own region, each over 90% full */
static void recycle(uint64_t now_ms)
{
	uint64_t expiry_ms = (uint64_t) pp_hdr->slot_idle_expiry_s * 1000u;
	if (!pp_seen) {
		return;
	}
	free_stuck_claims(now_ms);
	if (!expiry_ms) {
		return;
	}
	recycle_region(now_ms, expiry_ms, PP_FIRST_NAMED, pp_hdr->max_functions);
	if (pp_hdr->max_entrypoints) {
		recycle_region(now_ms, expiry_ms, PP_FIRST_NAMED + pp_hdr->max_functions, pp_hdr->max_entrypoints);
	}
	if (pp_hdr->max_targets) {
		recycle_region(now_ms, expiry_ms, PP_FIRST_NAMED + pp_hdr->max_functions + pp_hdr->max_entrypoints,
			pp_hdr->max_targets);
	}
	if (pp_hdr->max_queries) {
		recycle_region(now_ms, expiry_ms, PP_FIRST_NAMED + pp_hdr->max_functions + pp_hdr->max_entrypoints
			+ pp_hdr->max_targets, pp_hdr->max_queries);
	}
}

/* per slot, the call count at this scrape and when it last changed */
static void track_activity(uint64_t now_ms)
{
	if (!pp_seen) {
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
		if (calls != pp_seen[i].calls) {
			pp_seen[i].calls = calls;
			pp_seen[i].changed_ms = now_ms;
		}
	}
}

static bool active(const conn_t *c, uint32_t idx)
{
	uint64_t expiry = pp_hdr->gauge_expiry_s;
	return expiry == 0 || !pp_seen || c->now_ms - pp_seen[idx].changed_ms <= expiry * 1000u;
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
		if ((pp_seen[i].top & set) && top_candidate(i, set)) {
			have++;
		}
	}
	while (have < n) {
		uint32_t best = 0;
		uint64_t bv = 0;
		for (uint32_t i = lo; i < hi; i++) {
			if ((pp_seen[i].top & set) || !top_candidate(i, set) || is_alias(c, i)) {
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
		pp_seen[best].top |= set;
		have++;
	}
}

/* whether a slot of the function region gets series of its own */
static bool shown(const conn_t *c, uint32_t i)
{
	if (!pp_hdr->fn_series || !pp_seen) {
		return true;
	}
	const pp_slot *s = &pp_slots[i];
	uint16_t k = s->kind & PP_KIND_MASK;
	if (k != 0 && k != PP_KIND_CALLER && k != PP_KIND_QUERY) {
		return true; /* entrypoint-labelled functions and the rest: always */
	}
	uint32_t t = alias_target(c, i);
	return (pp_seen[t].top & (k == PP_KIND_CALLER ? TOP_CALLER : k == PP_KIND_QUERY ? TOP_QUERY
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
	if (!n || !pp_seen) {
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

void pp_scrape_prepare(conn_t *c)
{
	uint32_t nb = pp_hdr->nbounds, ns = pp_hdr->nslots;

	memset(c->cats, 0, sizeof(c->cats));
	memset(&c->other, 0, sizeof(c->other));
	memset(c->cat_other, 0, sizeof(c->cat_other));
	c->tracked = c->ep_tracked = c->tg_tracked = c->sampled = c->workers = 0;
	c->naliases = 0;
	c->t0 = pp_mono_ns();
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
		if (s->kind & (PP_KIND_CALLER | PP_KIND_QUERY | PP_KIND_CLERR)) {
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
			uint64_t now = pp_mono_ns();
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
		uint64_t now = pp_unix_ms();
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

/* type="...",target="...",operation="...",resource="...",caller="..." (and
 * error="..." for an error slot) from a client slot's name; the first k
 * fields from it, the rest "other" */
static void o_client_labels(out_t *o, const pp_slot *s, int k)
{
	static const char *plain[6] = {"type", "target", "operation", "resource", "caller", "error"};
	static const char *fp[7] = {"type", "target", "operation", "resource", "query_id", "caller", "error"};
	bool qfp = (pp_hdr->flags & PP_F_QFP) != 0;
	const char **names = qfp ? fp : plain;
	int nf = (qfp ? 7 : 6) - ((s->kind & PP_KIND_CLERR) ? 0 : 1);
	if (k > nf) {
		k = nf;
	}
	const char *p = s->name, *end = s->name + s->name_len;
	/* the overflow slots have no query_id field */
	bool short_other = qfp && (s == &pp_slots[PP_QUERY_OTHER] || s == &pp_slots[PP_QERR_OTHER]);
	for (int f = 0; f < nf; f++) {
		const char *sep = p < end ? memchr(p, PP_LABEL_SEP, (size_t) (end - p)) : NULL;
		const char *fe = sep ? sep : end;
		o_str(o, f ? "\",": "");
		o_str(o, names[f]);
		o_str(o, "=\"");
		if (f < k && !short_other) {
			o_label(o, p, p < end ? (size_t) (fe - p) : 0);
		} else {
			o_str(o, "other");
		}
		p = sep ? sep + 1 : end;
	}
	o_str(o, "\"");
}

/* a client type that has this kind of count: messages for queues, misses for caches */
static bool type_has(const pp_slot *s, int fam)
{
	const char *t = s->name;
	size_t n = 0;
	while (n < s->name_len && t[n] != PP_LABEL_SEP) {
		n++;
	}
#define IS(x) (n == sizeof(x) - 1 && !memcmp(t, x, n))
	switch (fam) {
		case F_CL_MSGS: case F_CL_BYTES: return IS("amqp") || IS("amqplib") || IS("rdkafka");
		case F_CL_REDELIV: return IS("amqp") || IS("amqplib");
		case F_CL_MISSES: return IS("redis") || IS("predis");
	}
#undef IS
	return true;
}

static void o_client(out_t *o, int fam, const pp_slot *s, int k, const snap_t *v)
{
	static const char *st[3] = {"ok", "error", "abort"};
	bool z = zeros();
	uint64_t n = 0;
	const char *name = NULL;
	switch (fam) {
		case F_CL_OPS:
			for (int j = 0; j < 3; j++) {
				if (v->calls[j] || z) {
					o_str(o, "php_client_operations_total{");
					o_client_labels(o, s, k);
					o_str(o, ",status=\"");
					o_str(o, st[j]);
					o_str(o, "\"} ");
					o_u64(o, v->calls[j]);
					o_str(o, "\n");
				}
			}
			return;
		case F_CL_TIME:
			if (v->timed || z) {
				o_str(o, "php_client_operation_duration_seconds_total{");
				o_client_labels(o, s, k);
				o_str(o, "} ");
				o_secs(o, v->sum);
				o_str(o, "\n");
			}
			return;
		case F_CL_LAST:
			if (v->last) {
				o_str(o, "php_client_operation_duration_seconds{");
				o_client_labels(o, s, k);
				o_str(o, "} ");
				o_secs(o, v->last);
				o_str(o, "\n");
			}
			return;
		case F_CL_ERRORS:
			n = v->calls[PP_EXCEPTION];
			name = "php_client_errors_total{";
			break;
		case F_CL_MSGS:
			n = v->peak;
			name = "php_client_messages_total{";
			break;
		case F_CL_BYTES:
			n = v->retained;
			name = "php_client_message_bytes_total{";
			break;
		case F_CL_MISSES:
			n = v->in;
			name = "php_client_misses_total{";
			break;
		case F_CL_REDELIV:
			n = v->out;
			name = "php_client_redeliveries_total{";
			break;
	}
	if (n || (z && type_has(s, fam))) {
		o_str(o, name);
		o_client_labels(o, s, k);
		o_str(o, "} ");
		o_u64(o, n);
		o_str(o, "\n");
	}
}

static const struct { const char *name, *type, *help; } cl_fams[] = {
	[F_CL_OPS - F_CL_OPS] = {"php_client_operations_total", "counter",
		"Client operations: SQL queries and transactions, Redis commands, RabbitMQ and Kafka operations, by "
		"client type, target (host:port the connection was opened to; for pdo, mysqli, pgsql, redis and amqp "
		"from connection_lifetime), operation (select, insert, update, delete, other, begin, commit, rollback, "
		"transaction; a Redis command; publish, get, ack, nack, reject, consume, handle, declare, ...; "
		"produce, flush, consume, commit, handle), resource (the first table; the Redis database; the queue, "
		"exchange or topic), caller (the nearest observed function below) and status (error: the call threw "
		"or reported a failure). Never their values. caller=\"other\": operations outside the top set "
		"(function_metrics = top); every label \"other\": over php_prometheus.max_queries."},
	[F_CL_TIME - F_CL_OPS] = {"php_client_operation_duration_seconds_total", "counter",
		"Total wall time of the operations counted in php_client_operations_total; transaction: from begin "
		"to commit or rollback; handle: from receiving a message to its ack, or its callback's time."},
	[F_CL_LAST - F_CL_OPS] = {"php_client_operation_duration_seconds", "gauge",
		"Wall time of the last operation of each series with its own caller; gone once the series has had no "
		"operation for php_prometheus.gauge_expiry seconds."},
	[F_CL_MSGS - F_CL_OPS] = {"php_client_messages_total", "counter",
		"Messages published or produced, and messages received (get, consume, handle), by the operation that "
		"moved them. RabbitMQ and Kafka only."},
	[F_CL_BYTES - F_CL_OPS] = {"php_client_message_bytes_total", "counter",
		"Bytes of the bodies of the messages counted in php_client_messages_total."},
	[F_CL_MISSES - F_CL_OPS] = {"php_client_misses_total", "counter",
		"Redis read commands (get, hget, getex, getdel, hgetall) that found nothing; the hits are the rest "
		"of their php_client_operations_total{status=\"ok\"}."},
	[F_CL_REDELIV - F_CL_OPS] = {"php_client_redeliveries_total", "counter",
		"RabbitMQ messages received that had been delivered before (nacked, rejected or never acked)."},
	[F_CL_ERRORS - F_CL_OPS] = {"php_client_errors_total", "counter",
		"Failed client operations by what went wrong (error): connection, timeout, deadlock, lock_timeout, "
		"constraint, syntax_or_access, data, resources, readonly, oom, wrongtype, cluster, not_found, "
		"access_refused, precondition, queue_full or other. Every failure, also outside the top set."},
};

/*
 * One step of a php_client_* family: the slots with series of their own, then
 * (function_metrics = top) one caller="other" series per shape for those
 * outside the top set, then the all-"other" slot over max_queries. The gauge
 * only has the first part. False once the family is out.
 */
static bool scrape_client(conn_t *c, out_t *o)
{
	uint32_t nb = pp_hdr->nbounds, lo = query_lo(), end = lo + pp_hdr->max_queries;
	int fam = c->fam;
	bool errs = fam == F_CL_ERRORS;
	uint16_t want = errs ? PP_KIND_CLERR : PP_KIND_QUERY;

	if (c->idx == 0) {
		if (fam == F_CL_LAST && !(pp_hdr->flags & PP_F_LAST)) {
			return false;
		}
		o_family(o, cl_fams[fam - F_CL_OPS].name, cl_fams[fam - F_CL_OPS].type, cl_fams[fam - F_CL_OPS].help);
		c->idx = lo;
	}
	while (c->idx < end) {
		uint32_t i = c->idx++;
		const pp_slot *s = &pp_slots[i];
		if (!live(__atomic_load_n(&s->state, __ATOMIC_ACQUIRE)) || (s->kind & PP_KIND_MASK) != want
				|| is_alias(c, i) || !shown(c, i) || (fam == F_CL_LAST && !active(c, i))) {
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
		o_client(o, fam, s, 7, &v);
		return true;
	}
	if (fam == F_CL_LAST) {
		return false; /* a last value of a group of series is no one's */
	}
	while (!errs && c->idx < end + c->nqhid) {
		uint32_t g = c->idx - end;
		const pp_slot *s = &pp_slots[c->qhid[g]];
		snap_t v;
		memset(&v, 0, sizeof(v));
		do {
			snap_add(&v, &pp_slots[c->qhid[g]], nb);
			g++;
		} while (g < c->nqhid && hid_cmp(c->qhid[g - 1], c->qhid[g]) == 0);
		c->idx = end + g;
		o_client(o, fam, s, (pp_hdr->flags & PP_F_QFP) ? 5 : 4, &v); /* all but the caller */
		return true;
	}
	if (c->idx == end + (errs ? 0 : c->nqhid)) {
		c->idx = end + c->nqhid + 1;
		const pp_slot *s = &pp_slots[errs ? PP_QERR_OTHER : PP_QUERY_OTHER];
		snap_t v;
		memset(&v, 0, sizeof(v));
		snap_add(&v, s, nb);
		if (v.calls[0] + v.calls[1] + v.calls[2]) {
			o_client(o, fam, s, 0, &v);
			return true;
		}
	}
	return false;
}

/* php_client_query_info: one series per stored statement; false once out */
static bool scrape_stmt_info(conn_t *c, out_t *o)
{
	static const char hex[] = "0123456789abcdef";
	if (c->idx == 0) {
		o_family(o, "php_client_query_info", "gauge",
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
		o_str(o, "php_client_query_info{query_id=\"");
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
bool pp_scrape_step(conn_t *c, out_t *o)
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
			 * totals say the same, so none. A category outside
			 * function_categories has no series of its own: its hidden slot
			 * holds the built-ins, which the category totals already count;
			 * only what its included functions left outside the top sets
			 * (cat_other) is written */
			while (c->fam != F_LAST && (pp_hdr->flags & PP_F_FN) && c->idx < ns + pp_hdr->ncats) {
				uint32_t k = c->idx++ - ns;
				snap_t v = c->cat_other[k];
				if (pp_hdr->fn_cats & (UINT32_C(1) << k)) {
					snap_add(&v, &pp_slots[k], nb);
				}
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
		if (c->fam >= F_CL_OPS && c->fam <= F_CL_ERRORS) {
			if (!(pp_hdr->flags & PP_F_QUERY)) {
				c->fam++;
				c->idx = 0;
				continue;
			}
			if (scrape_client(c, o)) {
				return true;
			}
			c->fam++;
			c->idx = 0;
			continue;
		}
		if (c->fam == F_CL_INFO) {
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
							uint64_t now = pp_mono_ns();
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
			if (pp_cfg.log_errors) {
				uint64_t n = 0;
				for (uint32_t i = 0; i < PP_MAX_CRASHES; i++) {
					n += __atomic_load_n(&pp_hdr->crashes[i].count, __ATOMIC_RELAXED);
				}
				o_simple(o, "php_process_crashes_total", "counter",
					"PHP processes that died on SIGSEGV, SIGBUS, SIGFPE, SIGILL or SIGABRT.", n, false);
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
				"while their table was over 90% full; functions' counts stay in the category totals.",
				__atomic_load_n(&pp_hdr->recycled_slots, __ATOMIC_RELAXED), false);
			o_simple(o, "php_prometheus_sampled_calls_total", "counter",
				"Calls whose duration was measured.", c->sampled, false);
			o_simple(o, "php_prometheus_untimed_calls_total", "counter",
				"Calls counted without timing because the per-thread stack was full (php_prometheus.max_stack).",
				__atomic_load_n(&pp_hdr->untimed_calls, __ATOMIC_RELAXED), false);
			o_simple(o, "php_prometheus_workers", "gauge",
				"PHP processes of this group that ran code and are still alive.", c->workers, false);
			o_simple(o, "php_prometheus_scrape_duration_seconds", "gauge",
				"Time the previous scrape took to write, from its first byte to its last.", pp_last_scrape_ns, true);
			o_simple(o, "php_prometheus_shm_bytes", "gauge",
				"Size of the shared memory block.", pp_hdr->total_bytes, false);
			o_family(o, "php_prometheus_info", "gauge", "Build and settings of the extension, the framework and process manager it found (empty when none); always 1.");
			o_str(o, "php_prometheus_info{version=\"" PHP_PROMETHEUS_VERSION "\",php_version=\"");
			o_str(o, pp_cfg.php_version);
			o_str(o, "\",mode=\"");
			o_str(o, mode_names[pp_hdr->mode < 3 ? pp_hdr->mode : 0]);
			o_str(o, "\",function_hook=\"");
			o_str(o, pp_cfg.hook == PP_HOOK_EXECUTE ? "execute" : "observer");
			/* the framework is written once, when a request end first finds its classes loaded */
			const bool fw = __atomic_load_n(&pp_hdr->fw_state, __ATOMIC_ACQUIRE) == 2;
			o_str(o, "\",framework=\"");
			o_str(o, fw ? pp_hdr->framework : "");
			o_str(o, "\",framework_version=\"");
			o_str(o, fw ? pp_hdr->framework_version : "");
			o_str(o, "\",process_manager=\"");
			o_str(o, pp_hdr->process_manager);
			o_str(o, "\",type=\"");
			o_str(o, pp_cfg.type);
			o_str(o, "\"} 1\n");
			c->fam++;
			return true;
		}
	}
	return false;
}

