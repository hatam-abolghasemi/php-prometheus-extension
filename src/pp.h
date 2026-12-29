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
#include <time.h>

#include "php.h"

/* ---- limits (fixed so the shared layout never changes between versions) ---- */

#define PP_MAX_BOUNDS    15   /* finite histogram bounds; one more bucket is +Inf */
#define PP_MAX_BUCKETS   16
#define PP_MAX_CATS      32   /* categories, including "other" at index 0 */
#define PP_CAT_LEN       16
#define PP_RT_LEN        24 /* the framework and process manager names php_prometheus_info reports */
#define PP_RT_VER_LEN    32
#define PP_NAME_MAX      191  /* display name bytes, without the trailing NUL */
#define PP_MAX_PIDS      1024
#define PP_MAX_CRASHES   16    /* different crashes logged per process group; the last also counts the rest */
#define PP_MAX_OPEN      4096  /* connection_lifetime: open connections tracked per process group */
#define PP_LOCAL_OPEN    256   /* ... and per thread */
#define PP_MAX_RUNNING   1024  /* entrypoint_liveness: entrypoint calls in progress per process group */
#define PP_MAX_GLOBS     64
#define PP_GLOB_LEN      128
#define PP_MAX_RULES     160
#define PP_TOKEN_MAX     256

#define PP_SHM_MAGIC     UINT64_C(0x50485050524f4d31) /* "PHPPROM1" */
#define PP_SHM_VERSION   15

/* connection types (php_connections_opened_total{type}); 0 is not a type */
/* client types (php_client_*{type}, php_prometheus.clients); 0 is not a type.
 * The last three are libraries and extensions seen only by their operations. */
enum { PP_CT_PDO = 1, PP_CT_MYSQLI, PP_CT_PGSQL, PP_CT_REDIS, PP_CT_AMQP, PP_CT_SOCKET, PP_CT_SWOOLE,
	PP_CT_HTTP, PP_CT_PREDIS, PP_CT_AMQPLIB, PP_CT_RDKAFKA, PP_CT_END };

/* slot index ranges: per category a hidden "other" slot, then per category a
 * hidden "retired" slot holding what recycled slots counted, then the same two
 * for entrypoints (entrypoint="other", and what recycled entrypoint slots
 * counted), then target="other" per connection type and persistence, and for
 * HTTP requests, then per category name="other",caller="other" (caller pairs
 * over max_functions), then named slots: functions, entrypoints, targets */
#define PP_RETIRED_BASE  PP_MAX_CATS
#define PP_EP_OTHER      (2 * PP_MAX_CATS)
#define PP_EP_RETIRED    (2 * PP_MAX_CATS + 1)
#define PP_TG_OTHER      (2 * PP_MAX_CATS + 2)           /* + type * 2 + persistent */
#define PP_HTTP_OTHER    (PP_TG_OTHER + 2 * PP_CT_END)
#define PP_CALLER_OTHER  (PP_HTTP_OTHER + 1)              /* + category */
#define PP_QUERY_OTHER   (PP_CALLER_OTHER + PP_MAX_CATS) /* client operations over max_queries */
#define PP_QERR_OTHER    (PP_QUERY_OTHER + 1)             /* ... and their errors */
#define PP_FIRST_NAMED   (PP_QERR_OTHER + 1)

enum { PP_MODE_LEAF = 0, PP_MODE_SELF = 1, PP_MODE_INCLUSIVE = 2 };
/* how calls are seen: the Observer API (8.x), or wrapping zend_execute_ex and
 * zend_execute_internal (7.x, and 8.1.0 to 8.1.2, see php_prometheus.c) */
enum { PP_HOOK_OBSERVER = 0, PP_HOOK_EXECUTE = 1 };
enum { PP_OK = 0, PP_EXCEPTION = 1, PP_ABORT = 2 };
/* RETIRING: idle, being recycled by the listener; still written in scrapes.
 * TOMBSTONE: recycled; free to claim, but probe chains continue past it. */
enum { PP_SLOT_EMPTY = 0, PP_SLOT_CLAIMING = 1, PP_SLOT_READY = 2, PP_SLOT_RETIRING = 3, PP_SLOT_TOMBSTONE = 4 };

/* slot kind bits (kind is 16 bits wide: 256 and up are free) */
#define PP_KIND_AFTER_SKIP 1  /* claimed after skipping a slot still being claimed: may duplicate a name */
#define PP_KIND_ENTRY      2  /* an entrypoint's own counters (php_entrypoint_*), inclusive */
#define PP_KIND_LABELED    4  /* a function inside one entrypoint: name is "function\x1fentrypoint" */
#define PP_KIND_CONN       8  /* connects to one target: name is "type\x1ftarget\x1f0|1" (persistent) */
#define PP_KIND_HTTP       16 /* curl transfers to one target: name is "scheme://host:port" */
#define PP_KIND_EP_ERR     32 /* errors of one level in one entrypoint: name is "level\x1fentrypoint" */
#define PP_KIND_TARGET     (PP_KIND_CONN | PP_KIND_HTTP)
#define PP_KIND_EPPAIR     64 /* a target slot for one entrypoint: its name ends in "\x1fentrypoint" */
#define PP_KIND_CALLER     128 /* a function called by one observed function: name is "function\x1fcaller" */
#define PP_KIND_QUERY      256 /* a client operation: name is "type\x1ftarget\x1foperation\x1fresource\x1fcaller",
                                  with "query_id\x1f" before the caller with query_fingerprint */
#define PP_KIND_CLERR      512 /* errors of one kind of a client operation: its name, then "\x1ferror" */
#define PP_KIND_NOT_FN     (PP_KIND_ENTRY | PP_KIND_TARGET | PP_KIND_EP_ERR | PP_KIND_CALLER | PP_KIND_QUERY \
                            | PP_KIND_CLERR) /* slots that are not php_function_* series */
#define PP_KIND_MASK       (PP_KIND_ENTRY | PP_KIND_LABELED | PP_KIND_TARGET | PP_KIND_EP_ERR | PP_KIND_EPPAIR \
                            | PP_KIND_CALLER | PP_KIND_QUERY | PP_KIND_CLERR) /* what makes two slots of one name different */
#define PP_LABEL_SEP       '\x1f'
#define PP_EXC_MARK        '\x1e' /* first byte of an EP_ERR slot that counts an exception class, not a level */

/* ---- shared memory ---- */

/*
 * A slot's counters: everything a call adds to. Also the unit a worker holds
 * per slot between flushes (flush_interval), so it is kept apart from the
 * slot's identity: 240 bytes.
 */
#define PP_COUNT_FIELDS \
	uint64_t calls[3];          /* by PP_OK / PP_EXCEPTION / PP_ABORT */ \
	uint64_t sum_ns; \
	uint64_t last_ns;           /* a gauge: the last duration */ \
	uint64_t cpu_ns; \
	uint64_t mem_peak; \
	uint64_t mem_retained; \
	uint64_t in_bytes; \
	uint64_t out_bytes; \
	uint64_t timed;             /* calls whose duration was measured */ \
	uint64_t cpu_calls;         /* calls whose CPU time was read (cpu_min_duration) */ \
	uint64_t inner_calls;       /* entrypoints: observed calls made during them, nested ones included */ \
	uint64_t last_end_ms;       /* a gauge, entrypoint_liveness: unix ms of the last call's end */ \
	uint64_t buckets[PP_MAX_BUCKETS]; /* last: not cumulative, the last used one +Inf; only with a histogram on */

typedef struct {
	PP_COUNT_FIELDS
} pp_counts;

/*
 * One slot: a function, an entrypoint, a target, a pair or a query shape.
 * 512 bytes, 8 cache lines: the counters a call touches first (lines 0-3),
 * then its identity, then its name. The bytes left over keep the name at the
 * end and the slot a whole number of lines; a slot costs memory only once
 * something claims it (the block's pages are untouched until then).
 */
typedef struct {
	union {
		pp_counts n;
		struct { PP_COUNT_FIELDS };
	};

	uint64_t hash;
	uint32_t state;
	uint32_t claimer;
	uint16_t name_len;
	uint16_t kind;
	uint8_t  category;
	uint8_t  pad[3];
	uint32_t gen;               /* bumped when the slot is recycled: process caches holding another gen re-resolve */
	uint8_t  spare[52];

	char name[PP_NAME_MAX + 1];
} pp_slot;

/* a worker's counts for one slot between flushes (flush_interval); without
 * a histogram on, a delta stops before n.buckets (pp_delta_size): 112 bytes */
typedef struct {
	uint32_t  slot;
	uint32_t  gen;              /* the slot's gen when counting began: a recycled slot's counts are dropped */
	pp_counts n;
} pp_delta;

/* One crash (log_errors), told from others by its signal, function and
 * entrypoint: written by the first process that dies of it, counted by all. */
typedef struct {
	uint64_t key;    /* 0: free */
	uint32_t count;  /* 0 while the first process is still writing it */
	uint32_t logged; /* how many of them the log has told */
	int32_t  sig;
	int32_t  pid;
	char     function[PP_NAME_MAX + 1];
	char     entrypoint[PP_NAME_MAX + 1];
} pp_crash;

typedef struct {
	uint64_t magic;
	uint32_t version;
	uint32_t slot_size;
	uint32_t max_functions;  /* named function slots; the hidden slots come first */
	uint32_t max_entrypoints; /* named entrypoint slots, after the function slots */
	uint32_t max_targets;    /* named target slots, after the entrypoint slots */
	uint32_t max_queries;    /* query slots, after the target slots; 0 when queries are off */
	uint32_t nslots;
	uint32_t nbounds;
	uint32_t mode;
	uint32_t flags;          /* PP_F_* collectors and outputs */
	uint32_t ncats;
	uint32_t gauge_expiry_s; /* 0: gauges never expire */
	uint32_t slot_idle_expiry_s; /* 0: slots are never recycled */
	uint32_t max_open;       /* connection_lifetime: entries of the open table, 0 when off */
	uint32_t open_offset;    /* its byte offset from the header */
	uint32_t fn_series;      /* function_metrics = top: N (function_series); 0: every function slot is written */
	uint32_t fn_cats;        /* function_categories: bit per category whose functions get function series */
	uint32_t max_running;    /* entrypoint_liveness: entries of the in-progress table, 0 when off */
	uint32_t running_offset; /* its byte offset from the header */
	uint32_t workers_offset; /* worker_lifecycle: byte offset of pp_worker[PP_MAX_PIDS], 0 when off */
	uint32_t stmts_offset;   /* query_fingerprint: byte offset of pp_stmt_text[max_queries], 0 when off */
	uint32_t owner_seq;      /* hands out a token per thread (in-progress entries) */
	/* run_metrics: the CLI run of this process group, written by its process */
	uint64_t run_start_ms;
	uint64_t run_end_ms;
	int32_t  run_pid;
	int32_t  run_exit;
	uint32_t run_state;      /* 0 none, 1 running, 2 ended (released after the fields) */
	uint64_t memory_limit;   /* worker_lifecycle: memory_limit in bytes, 0 when unlimited */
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
	uint64_t targets_overflow; /* connects and transfers counted under target="other": over max_targets */
	uint64_t conns_untracked; /* connection_lifetime: open connections the full table could not hold */
	uint64_t running_untracked; /* entrypoint_liveness: calls the full in-progress table could not hold */
	/* written by the listener only: when the latest fully written scrape began (CLOCK_MONOTONIC),
	 * which linger_until_scraped waits on */
	uint64_t last_scrape_ns;
	/* php_prometheus_info: what runs the code, known at startup, and the framework, found at the first
	 * request end that has its classes loaded (fw_state: 0 not found, 1 being written, 2 written) */
	uint32_t fw_state;
	char     process_manager[PP_RT_LEN + 1];
	char     framework[PP_RT_LEN + 1];
	char     framework_version[PP_RT_VER_LEN + 1];

	int32_t  pids[PP_MAX_PIDS] __attribute__((aligned(64)));
	uint32_t unmeasured;     /* requests of processes without memory for their own tables */
	pp_crash crashes[PP_MAX_CRASHES];
} pp_header;

#define PP_F_CPU    1u
#define PP_F_MEMORY 2u
#define PP_F_SIZES  4u
#define PP_F_HIST     8u   /* php_function_duration_seconds_histogram */
#define PP_F_CAT_HIST 16u  /* php_category_duration_seconds_histogram */
#define PP_F_LAST     32u  /* php_function_duration_seconds (last value) */
#define PP_F_ZERO     64u  /* write series whose value is 0 too */
#define PP_F_EP       128u /* php_entrypoint_* */
#define PP_F_EP_HIST  256u /* php_entrypoint_duration_seconds_histogram */
#define PP_F_EP_CPU   512u /* php_entrypoint_cpu_seconds_total */
#define PP_F_CONN     1024u /* php_connection*_ and php_http_* */
#define PP_F_CONN_HIST 2048u /* php_connection_connect_seconds_histogram */
#define PP_F_CONN_LIFE 4096u /* php_connections_open, php_connection_age_seconds_max */
#define PP_F_EP_ERR    8192u /* php_entrypoint_errors_total */
#define PP_F_EP_CONN   16384u /* php_entrypoint_connection*_, php_entrypoint_http_client_requests_total */
#define PP_F_FN        32768u /* function_metrics: php_function_* beyond the entrypoint-labelled ones */
#define PP_F_EP_EXC    65536u /* php_entrypoint_exceptions_total */
#define PP_F_CALLER    131072u /* php_caller_* (caller_categories) */
#define PP_F_RUN       262144u /* php_run_* (run_metrics, CLI) */
#define PP_F_LIVE      524288u /* php_entrypoint*_in_progress*, php_entrypoint_last_end_time_seconds */
#define PP_F_LIFE      1048576u /* php_worker_*, php_memory_limit_bytes */
#define PP_F_QUERY     2097152u /* php_client_* (queries) */
#define PP_F_QFP       4194304u /* query_id labels and php_client_query_info (query_fingerprint) */

/* One open connection (connection_lifetime): taken with a CAS on pid, freed by
 * its process, or by the listener once that process is gone. */
typedef struct {
	int32_t  pid;        /* 0: free */
	uint32_t slot;       /* its target slot */
	uint64_t opened_ns;  /* CLOCK_MONOTONIC, the same clock in every process */
} pp_open;

extern pp_open *pp_opens;

/* One entrypoint call in progress (entrypoint_liveness): taken with a CAS on
 * pid at the call's begin, freed at its end, by its thread at request end, or
 * by the listener once its process is gone. */
typedef struct {
	int32_t  pid;        /* 0: free; -1: being filled in */
	uint32_t owner;      /* the thread's token (PPG(owner)) */
	uint32_t slot;       /* the entrypoint's slot */
	uint32_t pad;
	uint64_t started_ns; /* CLOCK_MONOTONIC */
} pp_running;

/* One process of the group (worker_lifecycle), at the index of its pid in
 * pp_hdr->pids. */
typedef struct {
	uint64_t started_ms; /* unix ms of its first call */
	uint64_t units;      /* outermost entrypoint calls it ended */
	uint64_t memory;     /* zend_memory_usage at the last one's end */
} pp_worker;

/* One normalized statement (query_fingerprint), claimed by its query_id with
 * a CAS on state; never freed while the process group lives. */
#define PP_STMT_TEXT 1008
typedef struct {
	uint64_t qid;        /* the normalized statement's hash, 48 bits */
	uint32_t state;      /* PP_SLOT_EMPTY, CLAIMING, READY */
	uint16_t len;
	uint16_t truncated;  /* the statement was longer than PP_STMT_TEXT */
	char     text[PP_STMT_TEXT];
} pp_stmt_text;

extern pp_stmt_text *pp_stmt_texts;
extern pp_running *pp_runs;
extern pp_worker  *pp_workers;
extern int32_t     pp_my_worker; /* this process's index in pids[], or -1 */

extern pp_header *pp_hdr;
extern pp_slot   *pp_slots;
extern size_t     pp_shm_size;

int      pp_shm_create(void);
uint32_t pp_shm_claim(const char *name, size_t len, uint8_t category, uint16_t kind);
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
	char     type[8];        /* php_prometheus.type: "", api, worker or cron */
	char     php_version[24];/* of the running engine, not of the headers the .so was built with */
	char     startup_line[1536]; /* written to stderr once by the listener (pp_http.c) */
	bool     log_errors;     /* one line on stderr for a crashed process and for errors of the extension's own */
	bool     app_only;       /* functions=app: user code outside exclude_paths + categorized built-ins */
	bool     app_constructors; /* functions=app: observe constructors defined in the app's code too */
	uint32_t app_cats;       /* functions=app: bit per category whose built-ins are observed */
	uint32_t sample_rate;
	uint32_t max_functions;
	uint32_t max_entrypoints;
	uint32_t max_stack;
	bool     collect_cpu, collect_memory, collect_sizes;
	uint64_t cpu_min_ns;     /* collect_cpu: read the CPU clock only for functions averaging this long */
	uint64_t flush_ns;       /* flush_interval: 0 adds to the shared slots on every call */
	bool     connection_lifetime; /* open connections and their age */
	bool     entry_errors;   /* entrypoint_errors: php_entrypoint_errors_total */
	bool     entry_exceptions; /* entrypoint_exceptions: php_entrypoint_exceptions_total */
	bool     entry_connections; /* entrypoint_connections: connects and curl transfers by entrypoint */
	bool     duration_histogram, category_histogram, last_duration, zero_series;
	bool     function_metrics; /* a slot per function; off: categories, and entrypoint-labelled functions only */
	uint32_t function_series; /* function_metrics = top: series for the N slowest and N most retaining; 0: all */
	uint32_t caller_cats;    /* caller_categories: bit per category whose calls are counted by caller */
	bool     is_cli;         /* the CLI SAPI: the only one with a run and a linger */
	bool     run_metrics;    /* php_run_*: the start, end and exit code of the CLI run */
	uint32_t linger_s;       /* CLI: seconds to keep the listener up after the run */
	bool     linger_until_scraped; /* ... or until a scrape that began after the run has been fully written */
	char     process_manager[PP_RT_LEN + 1]; /* from the SAPI: php-fpm, apache, cli, ... */
	bool     entry_liveness; /* entrypoint calls in progress and the last one's end */
	bool     worker_lifecycle; /* each process's age, units of work and memory */
	bool     queries;        /* php_client_*: client operations by type, target, operation, resource and caller */
	uint32_t clients;        /* queries: a bit per PP_CT_* client whose operations are counted */
	uint32_t max_queries;
	bool     query_fingerprint; /* query_id and the normalized statement */
	bool     buckets;        /* either histogram on: calls fill the buckets */
	uint32_t gauge_expiry_s;
	uint32_t slot_idle_expiry_s;
	uint32_t nbounds;
	uint64_t bounds_ns[PP_MAX_BOUNDS];
	pp_globs include, exclude, exclude_paths;
	uint32_t nrules;
	uint32_t nuser_rules;    /* rules[0..nuser_rules) come from php_prometheus.categories */
	/* entrypoints: a function whose caller matches entry_callers (after
	 * internal frames and entry_passthrough frames) */
	bool     entrypoints;    /* entry_callers or entry_named is set */
	pp_globs entry_callers, entry_passthrough, entry_named;
	bool     entry_histogram, entry_cpu;
	uint32_t entry_label_cats; /* bit per category whose functions get an entrypoint label */
	uint32_t fn_cats;        /* bit per category whose functions get php_function_* series; all bits: every category */
	/* connections: connect calls and curl transfers, by target */
	bool     connections;
	bool     connection_histogram;
	uint32_t max_targets;
	pp_globs connection_targets;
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
	/* entrypoints (only with entry_callers set) */
	uint64_t ep_ns;            /* PP_FR_ENTRY: start, always measured */
	uint64_t ep_cpu0;
	int32_t  entry;            /* the open entrypoint frame this call runs in, or -1 */
	uint32_t eslot;            /* that entrypoint's slot, or PP_NO_SLOT */
	uint64_t ep_calls;         /* PP_FR_ENTRY: observed calls made during it so far */
	int32_t  up;               /* PP_FR_ENTRY: the entrypoint frame it runs in, or -1 */
	uint32_t run_idx;          /* PP_FR_ENTRY with entrypoint_liveness: its in-progress entry, or PP_NO_SLOT */
} pp_frame;

#define PP_FR_TIMED       1u
#define PP_FR_HAD_CHILD   2u
#define PP_FR_DEAD        4u
#define PP_FR_ENTRY       8u  /* an entrypoint: its inclusive time goes to its entrypoint slot */
#define PP_FR_CPU         32u /* its CPU clock was read at begin (collect_cpu, cpu_min_duration) */
#define PP_FR_TRANSPARENT 16u /* an entrypoint not observed as a function (excluded): no function
                                 series, not a parent: its callees' parent is the next one up */
#define PP_NO_SLOT        UINT32_MAX

/* Process-local name cache entry: function identity -> slot. */
typedef struct {
	uint64_t key;
	uint32_t slot;
	uint8_t  cat;
	uint8_t  flags;
	uint16_t gen;   /* low 16 bits of the slot's gen when it was resolved */
	uint32_t eslot; /* its entrypoint slot, PP_SLOT_PENDING until it is one */
	uint16_t egen;
	uint8_t  conn;  /* PP_CN_*: a connect function or a curl transfer end, with connections on */
	uint8_t  query; /* PP_QK_*: a client operation, with queries on (the entry's spare byte) */
} pp_centry;

/* The slot of an error or exception in an entrypoint, by the hash of its name:
 * without it every notice would search the shared table, all of it once full. */
#define PP_ERR_CACHE    32
#define PP_ERR_RETRY_NS UINT64_C(1000000000) /* no slot was free: look again after this long */
typedef struct {
	uint64_t hash;     /* 0: free */
	uint64_t retry_ns; /* set when no slot was free */
	uint32_t slot;
	uint32_t gen;
} pp_errc;

#define PP_CE_EXCLUDED    1u
#define PP_CE_DISPATCHER  2u  /* matches entrypoint_callers */
#define PP_CE_PASSTHROUGH 4u  /* matches entrypoint_passthrough: skipped looking for the caller */
#define PP_CE_NAMED       8u  /* matches entrypoints: an entrypoint whoever calls it */
#define PP_SLOT_PENDING UINT32_MAX /* named slot not claimed yet: claimed at the first recorded call */

ZEND_BEGIN_MODULE_GLOBALS(php_prometheus)
	pp_frame  *frames;
	uint32_t   depth;
	uint32_t   cap;
	pp_centry *cache;
	uint32_t   cache_mask;
	uint32_t   cache_used;  /* entries taken: the cache doubles at a safe point once half full */
	pp_centry  scratch;     /* used when the cache is full */
	uint32_t   rng;
	uint32_t   calls_since_pid_check;
	uintptr_t  stack_lo;    /* execute backend: the lowest address of this thread's C stack */
	size_t     stack_reserve; /* ... and how close to it a call may start; 0: not checked */
	bool       bailing;
	bool       quiet;       /* the extension itself is calling PHP functions: observe nothing */
	uint32_t   cdepth;      /* open connect calls, matched by frame like pp_frame */
	struct { const zend_execute_data *ex; uint64_t start_ns; } conns[8];
	/* flush_interval: this thread's counts not yet added to the shared slots,
	 * packed in the order slots were first counted in; didx maps a slot to
	 * its delta (index + 1, 0: none). Both reserved, not written, up front:
	 * only what is used costs memory. */
	char      *deltas;      /* pp_delta entries, pp_delta_size bytes apart */
	uint32_t  *didx;
	uint32_t   ndirty;
	uint64_t   flush_at;    /* monotonic ns of the next flush on the hot path */
	int        delta_pid;   /* the process the deltas belong to: a fork's child drops its parent's */
	/* connection_lifetime: the connection objects and resources this thread opened */
	struct pp_lconn *lconns;
	uint32_t   nlconns;
	uint64_t   sweep_at;    /* monotonic ns of the next liveness check on the hot path */
	/* entrypoint_liveness */
	uint32_t   owner;       /* this thread's token in the in-progress table */
	uint32_t   nrunning;    /* entries it holds */
	/* queries: operations in progress, client objects, prepared statements'
	 * shapes, the slot cache and pending deliveries, each made at first use */
	struct pp_op *ops;
	uint32_t   nops;
	uint32_t   fw_tries;    /* request ends on which this thread looked for the framework */
	struct pp_cobj *cobjs;
	struct pp_stmt *stmts;
	struct pp_qcache *qcache;
	struct pp_pending *pending;
	char      *fpbuf;       /* query_fingerprint: the statement being normalized */
	uint64_t  *fpseen;      /* ... SQL string hash -> query_id, for SQL this thread has seen */
	void      *altstack;    /* log_errors: the crash handler's stack */
	pp_errc    errs[PP_ERR_CACHE]; /* entrypoint_errors, entrypoint_exceptions */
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
uint32_t   pp_claim_for(const zend_function *f, uint8_t cat, uint16_t kind);
pp_slot   *pp_label_slot(const zend_function *f, const pp_centry *fe, uint32_t eslot);
pp_slot   *pp_caller_slot(const zend_function *f, const pp_centry *fe, const zend_function *caller);
int        pp_entry_config(const char *callers, const char *passthrough, const char *named, const char *label_cats);
int        pp_cat_list(const char *list, const char *setting, uint32_t *bits); /* "db,cache" -> a bit per category */
int        pp_cat_mask(const char *list, uint32_t *bits); /* the same, without the warning: the caller words its own */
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

/* ---- client operations (pp_client.c) ---- */

uint8_t pp_client_kind(const char *name, size_t len, bool user); /* PP_QK_* for a function's display name, or 0 */
void    pp_client_begin(zend_execute_data *ex, uint8_t kind);
void    pp_client_end(zend_execute_data *ex, zval *retval);
void    pp_client_abort_all(void);                   /* execute backend: a bailout skips the ends */
void    pp_client_free(void);                        /* thread end */
void    pp_client_reset(void);                       /* request end: drop operations left open */
int     pp_client_config(const char *clients, const char *disabled);
uint32_t pp_conn_target_of(const zend_object *obj);  /* the connection slot of a live object this thread connected, or PP_NO_SLOT */
uint32_t pp_conn_target_zv(zval *h);                 /* ... of an object or a resource */
void    pp_count(pp_slot *s, uint8_t status, uint64_t ns, bool timed); /* a call, held per flush_interval */
/* an operation: a call, its time and gauge, and what it moved */
void    pp_count_op(pp_slot *s, uint8_t status, uint64_t ns, bool timed, uint64_t msgs, uint64_t bytes,
                    uint64_t misses, uint64_t redeliv);
const zend_function *pp_caller_of(const zend_execute_data *ex); /* the nearest observed frame below, or NULL */
uint8_t pp_outcome(void);                            /* PP_OK, PP_EXCEPTION or PP_ABORT for the call ending now */
size_t  pp_display_name(const zend_function *f, char *out); /* the series name; out holds PP_NAME_MAX + 1 */

/* ---- connections (pp_conn.c) ---- */

uint8_t pp_conn_kind(const char *name, size_t len); /* PP_CN_* for a function's display name, or 0 */
void    pp_conn_begin(const zend_execute_data *ex);
void    pp_open_sweep(void);              /* free the entries of connections whose object or resource is gone */
void    pp_open_forget(bool release);     /* drop this thread's list; release: free its entries too */
void    pp_conn_free(void);               /* thread end */
void    pp_conn_end(zend_execute_data *ex, const zend_function *f, zval *retval, uint8_t kind);
int     pp_conn_config(const char *targets);
const char *pp_conn_type_name(uint8_t type);

/* ---- hooks (pp_hooks.c) ---- */

void pp_hooks_register(void);
void pp_note_fork(void);    /* the first hook in a process registers it; a fork's child drops its parent's state */
void pp_hooks_unregister(void);
void pp_abort_all(void);
void pp_detect_process_manager(void); /* MINIT: from the SAPI, into pp_cfg */
void pp_detect_framework(void);       /* request end: the framework whose classes are loaded, into the header */
void pp_flush(void);       /* add this thread's held counts to the shared slots */
void pp_flush_forget(void); /* drop them: a fork's child holds its parent's */  /* end every open call as abort: before a fatal error or exit() unwinds (7.4) */
int  pp_thread_alloc(void);
void pp_thread_free(void);
void pp_running_forget(void); /* request end: free the in-progress entries this thread still holds */
void *pp_lazy_alloc(size_t size); /* zeroed memory whose pages cost nothing until written */
void  pp_lazy_free(void *p, size_t size);
void  pp_cache_grow(void);   /* double the name cache once half full; only where no entry pointer is held */

/* ---- runtime hooks (pp_runtime.c) ---- */

void pp_runtime_register(void);
void   pp_count_entry_exception(uint32_t eslot); /* the class of EG(exception), escaping that entrypoint */
size_t pp_entry_label(char *out, size_t room); /* the open entrypoint's name ("other", or "" outside any); its length */
void pp_runtime_unregister(void);

/* ---- listener (pp_http.c) ---- */

int  pp_listener_start(void);
int  pp_listener_fd(void); /* a byte written to it wakes the listener; -1 without one */
void pp_listener_stop(void);

/* ---- errors worth a line (pp_log.c) ---- */

void pp_crash_register(int fd);
void pp_crash_unregister(void);
void pp_crash_thread(void);
void pp_crash_thread_free(void);
void pp_log_unmeasured(void);
int  pp_log_report(uint64_t now, bool final); /* in the listener */

/* ---- small shared helpers ---- */

static zend_always_inline uint64_t pp_add(uint64_t *p, uint64_t v)
{
	return __atomic_fetch_add(p, v, __ATOMIC_RELAXED);
}

/* the clocks: through the vDSO on Linux, no syscall; safe in the listener too */
static zend_always_inline uint64_t pp_mono_ns(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t) ts.tv_sec * 1000000000u + (uint64_t) ts.tv_nsec;
}

static zend_always_inline uint64_t pp_unix_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_REALTIME, &ts);
	return (uint64_t) ts.tv_sec * 1000u + (uint64_t) ts.tv_nsec / 1000000u;
}

/* the splitmix64 finalizer: spreads a key's bits for the hash tables */
static zend_always_inline uint64_t pp_mix(uint64_t x)
{
	x ^= x >> 30;
	x *= UINT64_C(0xbf58476d1ce4e5b9);
	x ^= x >> 27;
	x *= UINT64_C(0x94d049bb133111eb);
	x ^= x >> 31;
	return x;
}

/* argument n (from 1) of an internal call, dereferenced; NULL when not passed */
static zend_always_inline zval *pp_arg(zend_execute_data *ex, uint32_t n)
{
	if (n > ZEND_CALL_NUM_ARGS(ex)) {
		return NULL;
	}
	zval *z = ZEND_CALL_ARG(ex, n);
	ZVAL_DEREF(z);
	return Z_TYPE_P(z) == IS_UNDEF ? NULL : z;
}

#endif
