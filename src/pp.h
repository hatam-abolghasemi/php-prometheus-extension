/*
 * php-prometheus-extension: internal declarations shared by every source file.
 *
 * Layout of the shared block, the per-thread state and the parsed
 * configuration live here so each .c file sees one definition.
 * See docs/design.md for why things are shaped this way.
 */
#ifndef PP_H
#define PP_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <sys/types.h>
#include <sys/socket.h>

#include "php.h"

/* ---- limits (fixed so the shared layout never changes between versions) ---- */

#define PP_MAX_BOUNDS    15   /* finite histogram bounds; one more bucket is +Inf */
#define PP_MAX_BUCKETS   16
#define PP_MAX_CATS      32   /* categories, including "other" at index 0 */
#define PP_CAT_LEN       16
#define PP_NAME_MAX      191  /* display name bytes, without the trailing NUL */
#define PP_MAX_PIDS      1024
#define PP_MAX_GLOBS     64
#define PP_GLOB_LEN      128
#define PP_MAX_RULES     160
#define PP_TOKEN_MAX     256

#define PP_SHM_MAGIC     UINT64_C(0x50485050524f4d31) /* "PHPPROM1" */
#define PP_SHM_VERSION   3

/* slot index ranges: per category a hidden "other" slot, then per category a
 * hidden "retired" slot holding what recycled slots counted, then named slots */
#define PP_RETIRED_BASE  PP_MAX_CATS
#define PP_FIRST_NAMED   (2 * PP_MAX_CATS)

enum { PP_MODE_LEAF = 0, PP_MODE_SELF = 1, PP_MODE_INCLUSIVE = 2 };
/* how calls are seen: the Observer API (8.x), or wrapping zend_execute_ex and
 * zend_execute_internal (7.x, and 8.1.0 to 8.1.2, see php_prometheus.c) */
enum { PP_HOOK_OBSERVER = 0, PP_HOOK_EXECUTE = 1 };
enum { PP_OK = 0, PP_EXCEPTION = 1, PP_ABORT = 2 };
/* RETIRING: idle, being recycled by the listener; still written in scrapes.
 * TOMBSTONE: recycled; free to claim, but probe chains continue past it. */
enum { PP_SLOT_EMPTY = 0, PP_SLOT_CLAIMING = 1, PP_SLOT_READY = 2, PP_SLOT_RETIRING = 3, PP_SLOT_TOMBSTONE = 4 };

/* slot kind bits */
#define PP_KIND_AFTER_SKIP 1  /* claimed after skipping a slot still being claimed: may duplicate a name */

/* ---- shared memory ---- */

/*
 * One function's counters: 512 bytes, 8 cache lines. Line 0 holds what every
 * call touches, lines 1-2 the buckets, line 3 the optional collectors and v2
 * room, line 4 identity, lines 5-7 the name. Reserved fields keep v2 metrics
 * (inflight, max, self, slow calls, exemplars) inside the same layout.
 */
typedef struct {
	uint64_t calls[3];          /* by PP_OK / PP_EXCEPTION / PP_ABORT */
	uint64_t sum_ns;
	uint64_t last_ns;
	uint64_t cpu_ns;
	uint64_t mem_peak;
	uint64_t mem_retained;

	uint64_t buckets[PP_MAX_BUCKETS]; /* not cumulative; the last used one is +Inf; only with a histogram on */

	uint64_t in_bytes;
	uint64_t out_bytes;
	uint64_t timed;             /* calls whose duration was measured */
	uint64_t reserved_v2[5];

	uint64_t hash;
	uint32_t state;
	uint32_t claimer;
	uint16_t name_len;
	uint8_t  category;
	uint8_t  kind;
	uint32_t gen;               /* bumped when the slot is recycled: process caches holding another gen re-resolve */
	uint64_t reserved_exemplar[5];

	char name[PP_NAME_MAX + 1];
} pp_slot;

typedef struct {
	uint64_t magic;
	uint32_t version;
	uint32_t slot_size;
	uint32_t max_functions;  /* named slots; PP_MAX_CATS hidden slots come first */
	uint32_t nslots;
	uint32_t nbounds;
	uint32_t mode;
	uint32_t flags;          /* PP_F_* collectors and outputs */
	uint32_t ncats;
	uint32_t gauge_expiry_s; /* 0: gauges never expire */
	uint32_t slot_idle_expiry_s; /* 0: slots are never recycled */
	uint64_t total_bytes;
	uint64_t bounds_ns[PP_MAX_BOUNDS];
	char     cat_names[PP_MAX_CATS][PP_CAT_LEN + 1];

	/* runtime counters, rarely written: one shared line is fine */
	uint64_t errors[16] __attribute__((aligned(64)));
	uint64_t gc_runs;
	uint64_t gc_collected;
	uint64_t autoload_calls;
	uint64_t autoload_ns;
	uint64_t untimed_calls;
	uint64_t recycled_slots; /* written by the listener only */

	int32_t  pids[PP_MAX_PIDS] __attribute__((aligned(64)));
} pp_header;

#define PP_F_CPU    1u
#define PP_F_MEMORY 2u
#define PP_F_SIZES  4u
#define PP_F_HIST     8u   /* php_function_duration_seconds_histogram */
#define PP_F_CAT_HIST 16u  /* php_category_duration_seconds_histogram */
#define PP_F_LAST     32u  /* php_function_duration_seconds (last value) */
#define PP_F_ZERO     64u  /* write series whose value is 0 too */

extern pp_header *pp_hdr;
extern pp_slot   *pp_slots;
extern size_t     pp_shm_size;

int      pp_shm_create(void);
void     pp_shm_destroy(void);
uint32_t pp_shm_claim(const char *name, size_t len, uint8_t category);
void     pp_shm_register_pid(void);
void     pp_shm_note_process(void);
int      pp_fork_flag_init(void);

/* Zeroed by the kernel in every forked child (MADV_WIPEONFORK), so the first
 * call in a new process sees 0 and registers it. Without WIPEONFORK (old
 * kernels, macOS) it stays 1: each request start checks the pid instead
 * (pp_shm_note_process), and a check every 65536 calls catches processes
 * that fork without starting requests. */
extern volatile uint32_t *pp_fork_flag;
extern bool               pp_fork_flag_wipes;
uint64_t pp_fnv1a(const char *s, size_t len);

/* ---- configuration (parsed once at MINIT, read-only afterwards) ---- */

typedef struct {
	uint32_t n;
	char p[PP_MAX_GLOBS][PP_GLOB_LEN];
} pp_globs;

typedef struct {
	uint8_t cat;
	char    p[PP_GLOB_LEN];
} pp_rule;

typedef struct {
	bool     enable;
	uint32_t mode;
	uint32_t hook;           /* PP_HOOK_*: chosen at MINIT from function_hook and the running PHP */
	char     php_version[24];/* of the running engine, not of the headers the .so was built with */
	char     startup_line[768]; /* written to stderr once by the listener (pp_http.c) */
	bool     app_only;       /* functions=app: user code outside exclude_paths + categorized built-ins */
	bool     app_constructors; /* functions=app: observe constructors defined in the app's code too */
	uint32_t app_cats;       /* functions=app: bit per category whose built-ins are observed */
	uint32_t sample_rate;
	uint32_t max_functions;
	uint32_t max_stack;
	bool     collect_cpu, collect_memory, collect_sizes;
	bool     duration_histogram, category_histogram, last_duration, zero_series;
	bool     buckets;        /* either histogram on: calls fill the buckets */
	uint32_t gauge_expiry_s;
	uint32_t slot_idle_expiry_s;
	uint32_t nbounds;
	uint64_t bounds_ns[PP_MAX_BOUNDS];
	pp_globs include, exclude, exclude_paths;
	uint32_t nrules;
	uint32_t nuser_rules;    /* rules[0..nuser_rules) come from php_prometheus.categories */
	pp_rule  rules[PP_MAX_RULES];
	uint32_t ncats;
	char     cat_names[PP_MAX_CATS][PP_CAT_LEN + 1];

	/* listener */
	bool     listen;
	int      family;
	uint8_t  addr[16];
	uint16_t port_lo, port_hi;
	char     token[PP_TOKEN_MAX];
	size_t   token_len;
	bool     drop_privileges;
	uid_t    uid;
	gid_t    gid;
} pp_config;

extern pp_config pp_cfg;

/* ---- per-thread state ---- */

/* One open, observed call. Matched by its frame pointer, so interleaved
 * coroutines (Fibers, Swoole, ...) never mix their calls up. */
typedef struct {
	const zend_execute_data *ex;
	const zend_function *func; /* ex->func at begin: on 7.4 ex is freed by the time the call returns */
	uint64_t start_ns;
	uint64_t child_ns;
	uint64_t cpu0;
	uint64_t child_cpu;
	size_t   mem0;
	size_t   mem_max;
	uint64_t in_bytes;
	int32_t  parent;
	uint32_t flags;
} pp_frame;

#define PP_FR_TIMED     1u
#define PP_FR_HAD_CHILD 2u
#define PP_FR_DEAD      4u

/* Process-local name cache entry: function identity -> slot. */
typedef struct {
	uint64_t key;
	uint32_t slot;
	uint8_t  cat;
	uint8_t  flags;
	uint16_t gen;   /* low 16 bits of the slot's gen when it was resolved */
} pp_centry;

#define PP_CE_EXCLUDED 1u
#define PP_SLOT_PENDING UINT32_MAX /* named slot not claimed yet: claimed at the first recorded call */

ZEND_BEGIN_MODULE_GLOBALS(php_prometheus)
	pp_frame  *frames;
	uint32_t   depth;
	uint32_t   cap;
	pp_centry *cache;
	uint32_t   cache_mask;
	pp_centry  scratch;     /* used when the cache is full */
	uint32_t   rng;
	uint32_t   calls_since_pid_check;
	bool       bailing;
ZEND_END_MODULE_GLOBALS(php_prometheus)

ZEND_EXTERN_MODULE_GLOBALS(php_prometheus)
#define PPG(v) ZEND_MODULE_GLOBALS_ACCESSOR(php_prometheus, v)

#if defined(ZTS) && defined(COMPILE_DL_PHP_PROMETHEUS)
ZEND_TSRMLS_CACHE_EXTERN()
#endif

/* ---- names, filters, categories (pp_names.c) ---- */

int        pp_names_config(const char *include, const char *exclude, const char *exclude_paths,
                           const char *categories, const char *app_categories);
pp_centry *pp_resolve_slow(const zend_function *f, uint64_t key);
uint32_t   pp_claim_for(const zend_function *f, uint8_t cat);
uint64_t   pp_function_key(const zend_function *f);
bool       pp_glob(const char *pat, const char *s, size_t len);

static zend_always_inline pp_centry *pp_resolve(const zend_function *f)
{
	uint64_t key = pp_function_key(f);
	uint32_t mask = PPG(cache_mask);
	pp_centry *c = PPG(cache);
	for (uint32_t i = 0; i < 16; i++) {
		pp_centry *e = &c[(key + i) & mask];
		if (e->key == key) {
			return e;
		}
		if (e->key == 0) {
			break;
		}
	}
	return pp_resolve_slow(f, key);
}

/* ---- hooks (pp_hooks.c) ---- */

void pp_hooks_register(void);
void pp_hooks_unregister(void);
void pp_abort_all(void);  /* end every open call as abort: before a fatal error or exit() unwinds (7.4) */
int  pp_thread_alloc(void);
void pp_thread_free(void);

/* ---- runtime hooks (pp_runtime.c) ---- */

void pp_runtime_register(void);
void pp_runtime_unregister(void);

/* ---- listener (pp_http.c) ---- */

int  pp_listener_start(void);
void pp_listener_stop(void);

/* ---- small shared helpers ---- */

static zend_always_inline uint64_t pp_add(uint64_t *p, uint64_t v)
{
	return __atomic_fetch_add(p, v, __ATOMIC_RELAXED);
}

#endif
