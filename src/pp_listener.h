/*
 * Shared between the two halves of the listener: pp_http.c (the process and
 * its HTTP connections) and pp_scrape.c (the exposition it streams). Both
 * run in the forked listener only, so the same rules hold: no malloc, no
 * stdio, raw syscalls.
 */
#ifndef PP_LISTENER_H
#define PP_LISTENER_H

#include "pp.h"

#include <string.h>

#define MAX_CONNS   16
#define IN_CAP      4096
#define OUT_CAP     (24 * 1024)
#define UNIT_MAX    (10 * 1024)  /* largest block one step writes: one function's histogram */
#define READ_MS     5000
#define WRITE_MS    10000
#define EVICT_READ_MS  100   /* with every connection taken, a new one takes the place of one idle this long... */
#define EVICT_WRITE_MS 30000 /* ...or of a response not read to its end in this long */
#define MAX_ALIASES 64
#define ANNOUNCE_MS 10000   /* the startup line waits this long (see listener_main) */
#define RETRY_MS    1000    /* bind retries while the port is taken... */
#define WARN_MS     30000   /* ...quietly for this long, then one warning */
#define RETRY_MAX_MS 30000  /* and backing off up to this */

/* ---------------------------------------------------------------- output */

typedef struct {
	char  *b;
	size_t n;
	size_t cap;
} out_t;

static inline void o_mem(out_t *o, const char *s, size_t len)
{
	if (len > o->cap - o->n) {
		len = o->cap - o->n; /* cannot happen: a step only runs with UNIT_MAX free */
	}
	memcpy(o->b + o->n, s, len);
	o->n += len;
}

static inline void o_str(out_t *o, const char *s)
{
	o_mem(o, s, strlen(s));
}

static inline void o_u64(out_t *o, uint64_t v)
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

/* ---------------------------------------------------------------- snapshot */

typedef struct {
	uint64_t calls[3], sum, last, timed, cpu, cpu_calls, peak, retained, in, out, inner;
	uint64_t b[PP_MAX_BUCKETS];
} snap_t;

typedef struct {
	uint64_t calls, timed, sum;
	uint64_t b[PP_MAX_BUCKETS];
} agg_t;

/*
 * Activity, for gauge expiry: per slot, the call count the last scrape saw and
 * when it last changed. Kept in the listener only and updated at each scrape,
 * so the hot path pays nothing for it. A function is active while its count
 * changed within php_prometheus.gauge_expiry seconds.
 */
typedef struct {
	uint64_t calls;
	uint64_t changed_ms;
	uint64_t retire_ms; /* when the listener marked the slot RETIRING, or first saw it CLAIMING */
	uint32_t top;       /* function_metrics = top: TOP_* sets the slot belongs to, until it is recycled */
} seen_t;

#define TOP_TIME   1u /* the function series with the most own time */
#define TOP_MEMORY 2u /* ... with the most retained memory */
#define TOP_CALLER 4u /* the caller pairs with the most time */
#define TOP_QUERY  8u /* the query shapes with the most time */


/* ---------------------------------------------------------------- connections */

enum { C_FREE, C_READ, C_WRITE };

enum {
	F_CALLS, F_TIME, F_LAST, F_HIST, F_CPU, F_CPU_CALLS, F_PEAK, F_RETAINED, F_IN, F_OUT,
	F_EP_CALLS, F_EP_TIME, F_EP_LAST, F_EP_HIST, F_EP_PEAK, F_EP_RETAINED, F_EP_CPU, F_EP_FN_CALLS, F_EP_ERR, F_EP_EXC,
	F_CALLER_CALLS, F_CALLER_TIME, F_CL_OPS, F_CL_TIME, F_CL_LAST, F_CL_MSGS, F_CL_BYTES, F_CL_MISSES,
	F_CL_REDELIV, F_CL_ERRORS, F_CL_INFO, F_EP_RUNNING, F_EP_OLDEST, F_EP_LAST_END, F_RUN, F_WORKER,
	F_CN_OPENED, F_CN_TIME, F_CN_LAST, F_CN_HIST, F_CN_OPEN, F_CN_AGE, F_HTTP_REQ, F_HTTP_PHASE,
	F_EPCN_OPENED, F_EPCN_TIME, F_EPHTTP_REQ,
	F_CAT_CALLS, F_CAT_TIME, F_CAT_HIST, F_RUNTIME, F_META, F_END
};

typedef struct {
	int      fd;
	int      state;
	uint64_t deadline;
	uint64_t opened;    /* when it was accepted */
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


static inline uint64_t mono_ms(void)
{
	return pp_mono_ns() / 1000000u;
}

extern seen_t  *pp_seen;          /* per-slot activity, mmap'd at listener start */
extern uint64_t pp_last_scrape_ns;

void pp_scrape_prepare(conn_t *c);
bool pp_scrape_step(conn_t *c, out_t *o);

#endif
