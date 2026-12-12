/*
 * Connections: connect calls and curl transfers, by target.
 *
 * A connect function (PDO::__construct, Redis::connect, stream_socket_client,
 * ...) is timed from its begin to its end, whether or not it is observed as a
 * function. At its end the target is read from its arguments: host and port
 * only (or a unix socket path), never user, password, database, path or
 * query. DSNs carry passwords. A curl transfer is read at its end from
 * curl_getinfo(): new or reused connection, and the time of each phase.
 *
 * Everything here runs on connect calls and transfer ends only, never on the
 * hot path of ordinary calls. See docs/design.md, section 3.9.
 */
#include "pp.h"

#include <ctype.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "Zend/zend_exceptions.h"
#include "Zend/zend_constants.h"

#define TARGET_MAX 128

/* what to read at the end of a call */
enum {
	PP_CN_NONE = 0,
	PP_CN_PDO,            /* PDO::__construct, PDO::connect: (dsn, user, password, options) */
	PP_CN_MYSQLI,         /* mysqli::__construct, mysqli::connect, mysqli_connect: (host, user, pw, db, port, socket) */
	PP_CN_MYSQLI_REAL,    /* mysqli::real_connect: the same arguments */
	PP_CN_MYSQLI_REAL_FN, /* mysqli_real_connect: the link first */
	PP_CN_PG, PP_CN_PGP,  /* pg_connect, pg_pconnect: (connection string) */
	PP_CN_REDIS, PP_CN_REDISP, /* Redis::connect/open, pconnect/popen: (host, port) */
	PP_CN_REDIS_CLUSTER,  /* RedisCluster::__construct: (name, seeds, ..., persistent) */
	PP_CN_AMQP, PP_CN_AMQPP, /* AMQPConnection::connect/reconnect, pconnect/preconnect: properties */
	PP_CN_SSC,            /* stream_socket_client: (remote, errno, errstr, timeout, flags) */
	PP_CN_FSOCK, PP_CN_PFSOCK, /* fsockopen, pfsockopen: (hostname, port) */
	PP_CN_SOCKET,         /* socket_connect: (socket, address, port) */
	PP_CN_SW_CLIENT,      /* Swoole\Coroutine\Client::connect, Swoole\Coroutine\Redis::connect: (host, port) */
	PP_CN_SW_MYSQL,       /* Swoole\Coroutine\MySQL::connect: (array server) */
	PP_CN_CURL_EXEC,      /* curl_exec: (handle) */
	PP_CN_CURL_INFO,      /* curl_multi_info_read: a finished handle in its result */
	PP_CN_CLOSE_THIS,     /* connection_lifetime: mysqli::close, Redis::close, ...: closes $this */
	PP_CN_CLOSE_ARG1,     /* mysqli_close, pg_close, socket_close: closes the first argument */
};

static const struct { const char *name; uint8_t kind; } connect_fns[] = {
	{"PDO::__construct", PP_CN_PDO},
	{"PDO::connect", PP_CN_PDO},
	{"mysqli::__construct", PP_CN_MYSQLI},
	{"mysqli::connect", PP_CN_MYSQLI},
	{"mysqli_connect", PP_CN_MYSQLI},
	{"mysqli::real_connect", PP_CN_MYSQLI_REAL},
	{"mysqli_real_connect", PP_CN_MYSQLI_REAL_FN},
	{"pg_connect", PP_CN_PG},
	{"pg_pconnect", PP_CN_PGP},
	{"Redis::connect", PP_CN_REDIS},
	{"Redis::open", PP_CN_REDIS},
	{"Redis::pconnect", PP_CN_REDISP},
	{"Redis::popen", PP_CN_REDISP},
	{"RedisCluster::__construct", PP_CN_REDIS_CLUSTER},
	{"AMQPConnection::connect", PP_CN_AMQP},
	{"AMQPConnection::reconnect", PP_CN_AMQP},
	{"AMQPConnection::pconnect", PP_CN_AMQPP},
	{"AMQPConnection::preconnect", PP_CN_AMQPP},
	{"stream_socket_client", PP_CN_SSC},
	{"fsockopen", PP_CN_FSOCK},
	{"pfsockopen", PP_CN_PFSOCK},
	{"socket_connect", PP_CN_SOCKET},
	{"Swoole\\Coroutine\\Client::connect", PP_CN_SW_CLIENT},
	{"Swoole\\Coroutine\\Redis::connect", PP_CN_SW_CLIENT},
	{"Swoole\\Coroutine\\MySQL::connect", PP_CN_SW_MYSQL},
	{"curl_exec", PP_CN_CURL_EXEC},
	{"curl_multi_info_read", PP_CN_CURL_INFO},
	/* closes that leave the object alive (only with connection_lifetime) */
	{"mysqli::close", PP_CN_CLOSE_THIS},
	{"mysqli_close", PP_CN_CLOSE_ARG1},
	{"Redis::close", PP_CN_CLOSE_THIS},
	{"RedisCluster::close", PP_CN_CLOSE_THIS},
	{"AMQPConnection::disconnect", PP_CN_CLOSE_THIS},
	{"AMQPConnection::pdisconnect", PP_CN_CLOSE_THIS},
	{"Swoole\\Coroutine\\Client::close", PP_CN_CLOSE_THIS},
	{"Swoole\\Coroutine\\Redis::close", PP_CN_CLOSE_THIS},
	{"Swoole\\Coroutine\\MySQL::close", PP_CN_CLOSE_THIS},
	{"pg_close", PP_CN_CLOSE_ARG1},
	{"socket_close", PP_CN_CLOSE_ARG1},
};

static const char *type_names[PP_CT_END] = {
	"", "pdo", "mysqli", "pgsql", "redis", "amqp", "socket", "swoole", "http", "predis", "amqplib", "rdkafka",
};

const char *pp_conn_type_name(uint8_t type)
{
	return type < PP_CT_END ? type_names[type] : "";
}

uint8_t pp_conn_kind(const char *name, size_t len)
{
	for (size_t i = 0; i < sizeof(connect_fns) / sizeof(connect_fns[0]); i++) {
		if (strlen(connect_fns[i].name) == len && !strncasecmp(connect_fns[i].name, name, len)) {
			if (connect_fns[i].kind >= PP_CN_CLOSE_THIS && !pp_cfg.connection_lifetime) {
				return PP_CN_NONE;
			}
			return connect_fns[i].kind;
		}
	}
	return PP_CN_NONE;
}

int pp_conn_config(const char *targets)
{
	pp_globs *g = &pp_cfg.connection_targets;
	g->n = 0;
	for (const char *p = targets; *p;) {
		const char *end = strchr(p, ',');
		size_t len = end ? (size_t) (end - p) : strlen(p);
		while (len && isspace((unsigned char) *p)) {
			p++;
			len--;
		}
		while (len && isspace((unsigned char) p[len - 1])) {
			len--;
		}
		if (len >= PP_GLOB_LEN || g->n == PP_MAX_GLOBS) {
			g->n = 0;
			return FAILURE;
		}
		if (len) {
			for (size_t i = 0; i < len; i++) {
				g->p[g->n][i] = (char) tolower((unsigned char) p[i]);
			}
			g->p[g->n++][len] = '\0';
		}
		if (!end) {
			break;
		}
		p = end + 1;
	}
	return SUCCESS;
}

/*
 * A decimal port number, stopping at the first non-digit; 0 when there is
 * none or it is over 65535. Not strtol(): built against glibc 2.38 or newer,
 * it links to __isoc23_strtol@GLIBC_2.38, and the module must load with glibc
 * 2.17 (build.sh checks).
 */
static zend_long port_num(const char *s)
{
	zend_long v = 0;
	while (*s == ' ' || *s == '\t') {
		s++;
	}
	for (; *s >= '0' && *s <= '9'; s++) {
		v = v * 10 + (*s - '0');
		if (v > 65535) {
			return 0;
		}
	}
	return v;
}

/* ---------------------------------------------------------------- open calls */

void pp_conn_begin(const zend_execute_data *ex)
{
	uint32_t d = PPG(cdepth);
	if (PPG(quiet)) {
		return;
	}
	pp_note_fork();
	if (d == sizeof(PPG(conns)) / sizeof(PPG(conns)[0])) {
		return; /* counted at the end without a time */
	}
	PPG(conns)[d].ex = ex;
	PPG(conns)[d].start_ns = pp_mono_ns();
	PPG(cdepth) = d + 1;
}

/* the call's duration, or UINT64_MAX when its begin wasn't seen; pops it */
static uint64_t conn_pop(const zend_execute_data *ex)
{
	uint32_t d = PPG(cdepth);
	for (uint32_t k = d; k > 0; k--) {
		if (PPG(conns)[k - 1].ex == ex) {
			uint64_t ns = pp_mono_ns() - PPG(conns)[k - 1].start_ns;
			/* coroutines can end calls out of order: close the gap */
			memmove(&PPG(conns)[k - 1], &PPG(conns)[k], (d - k) * sizeof(PPG(conns)[0]));
			PPG(cdepth) = d - 1;
			return ns;
		}
	}
	return UINT64_MAX;
}

/* ---------------------------------------------------------------- recording */

static bool target_allowed(const char *t, size_t len)
{
	const pp_globs *g = &pp_cfg.connection_targets;
	if (!g->n) {
		return true;
	}
	for (uint32_t i = 0; i < g->n; i++) {
		if (pp_glob(g->p[i], t, len)) {
			return true;
		}
	}
	return false;
}

/* the target's slot, or its hidden target="other" slot */
static pp_slot *target_slot(const char *name, size_t len, const char *target, size_t tlen,
	uint8_t kind, uint32_t other)
{
	if (!target_allowed(target, tlen)) {
		return &pp_slots[other];
	}
	uint32_t idx = pp_shm_claim(name, len, (uint8_t) other, kind);
	if (idx == other) {
		pp_add(&pp_hdr->targets_overflow, 1);
	}
	return &pp_slots[idx];
}

static void observe_connect(pp_slot *s, uint64_t ns)
{
	pp_add(&s->timed, 1);
	pp_add(&s->sum_ns, ns);
	if (pp_cfg.last_duration) {
		__atomic_store_n(&s->last_ns, ns, __ATOMIC_RELAXED);
	}
	if (pp_cfg.connection_histogram) {
		uint32_t b = 0;
		while (b < pp_cfg.nbounds && ns > pp_cfg.bounds_ns[b]) {
			b++;
		}
		pp_add(&s->buckets[b], 1);
	}
}

/*
 * entrypoint_connections: a target slot's twin for the open entrypoint, named
 * "<target slot name>\x1f<entrypoint>" ("" outside any), in the target region:
 * pairs never crowd out functions. NULL when the region is full (the target's
 * own series still count; targets_overflow says so). A name too long keeps its
 * start and a hash of the whole, as labeled function slots do.
 */
static pp_slot *pair_slot(const char *base, size_t blen, uint8_t kind)
{
	char name[PP_NAME_MAX * 2 + 2];
	memcpy(name, base, blen);
	name[blen] = PP_LABEL_SEP;
	size_t len = blen + 1 + pp_entry_label(name + blen + 1, PP_NAME_MAX);
	if (len > PP_NAME_MAX) {
		static const char hex[] = "0123456789abcdef";
		uint64_t h = pp_fnv1a(name, len);
		len = PP_NAME_MAX - 17;
		name[len++] = '~';
		for (int i = 0; i < 16; i++) {
			name[len++] = hex[(h >> (60 - 4 * i)) & 15];
		}
	}
	uint32_t idx = pp_shm_claim(name, len, 0, (uint8_t) (kind | PP_KIND_EPPAIR));
	if (idx < PP_FIRST_NAMED) {
		pp_add(&pp_hdr->targets_overflow, 1);
		return NULL;
	}
	return &pp_slots[idx];
}

/* "type\x1ftarget\x1f0|1": a connection slot's name; its length */
static size_t conn_name(char *name, uint8_t type, const char *target, size_t *tlen, bool persistent)
{
	size_t tl = strlen(type_names[type]);
	if (*tlen > TARGET_MAX) {
		*tlen = TARGET_MAX;
	}
	memcpy(name, type_names[type], tl);
	name[tl] = PP_LABEL_SEP;
	memcpy(name + tl + 1, target, *tlen);
	name[tl + 1 + *tlen] = PP_LABEL_SEP;
	name[tl + 2 + *tlen] = persistent ? '1' : '0';
	return tl + 3 + *tlen;
}

/* a target's connection slot, without counting anything */
static uint32_t conn_slot(uint8_t type, const char *target, size_t tlen, bool persistent)
{
	char name[PP_NAME_MAX + 1];
	size_t len = conn_name(name, type, target, &tlen, persistent);
	return (uint32_t) (target_slot(name, len, target, tlen, PP_KIND_CONN, PP_TG_OTHER + type * 2u + persistent) - pp_slots);
}

/* n connects of one type to one target; ns = UINT64_MAX: not timed. Returns its slot */
static uint32_t record_connect(uint8_t type, const char *target, size_t tlen, bool persistent, bool ok,
	uint64_t n, uint64_t ns)
{
	char name[PP_NAME_MAX + 1];
	size_t len = conn_name(name, type, target, &tlen, persistent);

	pp_slot *s = target_slot(name, len, target, tlen, PP_KIND_CONN, PP_TG_OTHER + type * 2u + persistent);
	pp_add(&s->calls[ok ? 0 : 1], n);
	if (ns != UINT64_MAX) {
		observe_connect(s, ns);
	}
	if (pp_cfg.entry_connections && target_allowed(target, tlen)) {
		pp_slot *p = pair_slot(name, len, PP_KIND_CONN);
		if (p) {
			pp_add(&p->calls[ok ? 0 : 1], n);
			if (ns != UINT64_MAX) {
				pp_add(&p->timed, 1);
				pp_add(&p->sum_ns, ns);
			}
		}
	}
	return (uint32_t) (s - pp_slots);
}

/* ---------------------------------------------------------------- open connections */

/*
 * connection_lifetime: each successful connect takes an entry of the shared
 * open table, and this thread remembers the object (PDO, mysqli, Redis, ...)
 * or resource (a stream, pg_connect on PHP 7) that holds the connection.
 * Nothing hooks the object's destruction: wrapping other extensions' free
 * handlers is not safe. Instead the list is checked against the object store
 * at each request end and once a second on the hot path of long-running
 * workers: an object that is gone (or a resource that was closed) frees its
 * entry. After a request (post-deactivate) every object of it is gone. Explicit
 * closes that leave the object alive (mysqli::close, Redis::close, ...) free it
 * at once. The listener frees the entries of processes that died.
 */
typedef struct pp_lconn {
	zend_object      *obj;      /* or NULL for a resource */
	zend_class_entry *ce;
	uint32_t          handle;   /* the object's handle, or the resource's id */
	zend_resource    *res;
	int               res_type;
	uint32_t          entry;    /* in pp_opens */
	int32_t           pid;      /* the process that took it */
	/* curl: the handle (easy or multi) holds a connection cache, not one connection */
	bool              curl;
	uint32_t          slot;     /* the target's connection slot */
	int64_t           conn_id;  /* CURLINFO_CONN_ID (PHP 8.5+, libcurl 8.2+), or -1 */
	uint64_t          used_ns;  /* the connection's last transfer */
} pp_lconn;

static uint32_t open_hint; /* where the next free-entry search starts */

#define CURL_IDLE_NS  (118ull * 1000000000ull) /* libcurl's default CURLOPT_MAXAGE_CONN */
#define CURL_CACHE    5                        /* libcurl's default CURLOPT_MAXCONNECTS */

static uint32_t open_take(uint32_t slot)
{
	int32_t pid = (int32_t) getpid();
	uint32_t n = pp_hdr->max_open;
	uint32_t start = __atomic_fetch_add(&open_hint, 1, __ATOMIC_RELAXED);
	for (uint32_t k = 0; k < n; k++) {
		uint32_t i = (start + k) % n;
		int32_t zero = 0;
		if (__atomic_load_n(&pp_opens[i].pid, __ATOMIC_RELAXED) == 0
				&& __atomic_compare_exchange_n(&pp_opens[i].pid, &zero, -1, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
			/* -1 while it is filled in: the listener skips it */
			pp_opens[i].slot = slot;
			pp_opens[i].opened_ns = pp_mono_ns();
			__atomic_store_n(&pp_opens[i].pid, pid, __ATOMIC_RELEASE);
			return i;
		}
	}
	return UINT32_MAX;
}

static void open_free(uint32_t i, int32_t pid)
{
	/* only while still the taker's: the listener may have freed it, and
	 * another process may have taken it since */
	__atomic_compare_exchange_n(&pp_opens[i].pid, &pid, 0, false, __ATOMIC_RELEASE, __ATOMIC_RELAXED);
}

static int lconn_find(zval *h)
{
	for (uint32_t k = 0; k < PPG(nlconns); k++) {
		pp_lconn *l = &PPG(lconns)[k];
		if (l->curl) {
			continue;
		}
		if ((Z_TYPE_P(h) == IS_OBJECT && l->obj == Z_OBJ_P(h)) || (Z_TYPE_P(h) == IS_RESOURCE && l->res == Z_RES_P(h))) {
			return (int) k;
		}
	}
	return -1;
}

static void lconn_drop(uint32_t k, bool release)
{
	if (release) {
		open_free(PPG(lconns)[k].entry, PPG(lconns)[k].pid);
	}
	PPG(lconns)[k] = PPG(lconns)[--PPG(nlconns)];
}

static void open_track(zval *h, uint32_t slot)
{
	if (!h || (Z_TYPE_P(h) != IS_OBJECT && Z_TYPE_P(h) != IS_RESOURCE)) {
		return;
	}
	if (!PPG(lconns) && !(PPG(lconns) = pp_lazy_alloc(PP_LOCAL_OPEN * sizeof(pp_lconn)))) {
		return;
	}
	int k = lconn_find(h);
	if (k >= 0) {
		lconn_drop((uint32_t) k, true); /* a reconnect on the same object */
	}
	uint32_t e = PPG(nlconns) < PP_LOCAL_OPEN ? open_take(slot) : UINT32_MAX;
	if (e == UINT32_MAX) {
		pp_add(&pp_hdr->conns_untracked, 1);
		return;
	}
	pp_lconn *l = &PPG(lconns)[PPG(nlconns)++];
	memset(l, 0, sizeof(*l));
	l->entry = e;
	l->pid = __atomic_load_n(&pp_opens[e].pid, __ATOMIC_RELAXED);
	if (Z_TYPE_P(h) == IS_OBJECT) {
		l->obj = Z_OBJ_P(h);
		l->ce = Z_OBJCE_P(h);
		l->handle = Z_OBJ_P(h)->handle;
	} else {
		l->res = Z_RES_P(h);
		l->res_type = Z_RES_P(h)->type;
		l->handle = (uint32_t) Z_RES_P(h)->handle;
	}
	if (!PPG(sweep_at)) {
		PPG(sweep_at) = pp_mono_ns() + 1000000000u;
	}
}

static void open_untrack(zval *h)
{
	if (!h || !PPG(lconns)) {
		return;
	}
	int k = lconn_find(h);
	if (k >= 0) {
		lconn_drop((uint32_t) k, true);
	}
}

/* still the same live object, or the same open resource */
static bool lconn_alive(const pp_lconn *l)
{
	if (l->obj) {
		if (l->handle >= EG(objects_store).top) {
			return false;
		}
		zend_object *o = EG(objects_store).object_buckets[l->handle];
		return o == l->obj && IS_OBJ_VALID(o) && o->ce == l->ce && !(GC_FLAGS(o) & IS_OBJ_FREE_CALLED);
	}
	zval *zv = zend_hash_index_find(&EG(regular_list), (zend_ulong) l->handle);
	return zv && Z_TYPE_P(zv) == IS_RESOURCE && Z_RES_P(zv) == l->res && l->res->type == l->res_type;
}

/* queries: the connection slot of a PDO or mysqli object this thread
 * connected (connection_lifetime), or PP_NO_SLOT */
uint32_t pp_conn_target_of(const zend_object *obj)
{
	for (uint32_t k = 0; obj && k < PPG(nlconns); k++) {
		const pp_lconn *l = &PPG(lconns)[k];
		if (l->obj == obj && !l->curl && l->handle == obj->handle) {
			return pp_opens[l->entry].slot; /* its open entry, taken at the connect */
		}
	}
	return PP_NO_SLOT;
}

/* ... of a connection object or resource (pgsql on PHP 7) */
uint32_t pp_conn_target_zv(zval *h)
{
	if (!h || !PPG(lconns)) {
		return PP_NO_SLOT;
	}
	if (Z_TYPE_P(h) == IS_OBJECT) {
		return pp_conn_target_of(Z_OBJ_P(h));
	}
	int k = Z_TYPE_P(h) == IS_RESOURCE ? lconn_find(h) : -1;
	return k >= 0 ? pp_opens[PPG(lconns)[k].entry].slot : PP_NO_SLOT;
}

void pp_open_sweep(void)
{
	uint64_t now = pp_mono_ns();
	PPG(sweep_at) = now + 1000000000u;
	if (!PPG(lconns) || !pp_opens) {
		return;
	}
	for (uint32_t k = PPG(nlconns); k > 0; k--) {
		const pp_lconn *l = &PPG(lconns)[k - 1];
		if (!lconn_alive(l) || (l->curl && now - l->used_ns > CURL_IDLE_NS)) {
			lconn_drop(k - 1, true);
		}
	}
}

/*
 * curl: libcurl keeps connections in the handle's cache (the easy handle's,
 * or the multi handle's for curl_multi_*), not in a PHP object of their own,
 * and never says when it closes one. What is counted is what the handle can
 * still reuse: a connection stays while its holder lives, until it has been
 * idle for libcurl's default CURLOPT_MAXAGE_CONN (118 s), and, without a
 * connection id, at most libcurl's default cache size (5) per holder and target.
 * With CURLINFO_CONN_ID each connection is one entry, reuse included; without
 * it, a new connection is one entry and a reuse refreshes them all. An easy
 * handle that opens a new connection to a target drops the ones it held there:
 * libcurl would have reused one that still worked.
 */
static void curl_open(zval *holder, bool easy, uint32_t slot, int64_t conn_id, zend_long connects)
{
	if (!holder || (Z_TYPE_P(holder) != IS_OBJECT && Z_TYPE_P(holder) != IS_RESOURCE)) {
		return;
	}
	if (!PPG(lconns) && !(PPG(lconns) = pp_lazy_alloc(PP_LOCAL_OPEN * sizeof(pp_lconn)))) {
		return;
	}
	zend_object *obj = Z_TYPE_P(holder) == IS_OBJECT ? Z_OBJ_P(holder) : NULL;
	zend_resource *res = obj ? NULL : Z_RES_P(holder);
	uint64_t now = pp_mono_ns();
	uint32_t mine = 0;
	for (uint32_t k = 0; k < PPG(nlconns); k++) {
		pp_lconn *l = &PPG(lconns)[k];
		if (!l->curl || l->slot != slot || (obj ? l->obj != obj : l->res != res)) {
			continue;
		}
		if (conn_id >= 0) {
			if (l->conn_id == conn_id) {
				l->used_ns = now; /* reused */
				return;
			}
			continue;
		}
		l->used_ns = now; /* without ids: any reuse may be any of them */
		mine++;
	}
	if (easy && connects > 0) {
		/* an easy handle runs one transfer at a time: had a cached connection
		 * to this target still worked, libcurl would have reused it. The ones
		 * it holds are gone (the server closed them, or they expired) */
		for (uint32_t k = PPG(nlconns); k > 0; k--) {
			const pp_lconn *l = &PPG(lconns)[k - 1];
			if (l->curl && l->slot == slot && (obj ? l->obj == obj : l->res == res)) {
				lconn_drop(k - 1, true);
			}
		}
		mine = 0;
	}
	long n = conn_id >= 0 ? 1 : (long) connects;
	for (; n > 0; n--) {
		if (conn_id < 0 && mine >= CURL_CACHE) {
			/* the cache is full: libcurl closes the oldest */
			uint32_t oldest = UINT32_MAX;
			for (uint32_t k = 0; k < PPG(nlconns); k++) {
				const pp_lconn *l = &PPG(lconns)[k];
				if (l->curl && l->slot == slot && (obj ? l->obj == obj : l->res == res)
						&& (oldest == UINT32_MAX
							|| pp_opens[l->entry].opened_ns < pp_opens[PPG(lconns)[oldest].entry].opened_ns)) {
					oldest = k;
				}
			}
			if (oldest != UINT32_MAX) {
				lconn_drop(oldest, true);
				mine--;
			}
		}
		uint32_t e = PPG(nlconns) < PP_LOCAL_OPEN ? open_take(slot) : UINT32_MAX;
		if (e == UINT32_MAX) {
			pp_add(&pp_hdr->conns_untracked, 1);
			return;
		}
		pp_lconn *l = &PPG(lconns)[PPG(nlconns)++];
		memset(l, 0, sizeof(*l));
		l->entry = e;
		l->pid = __atomic_load_n(&pp_opens[e].pid, __ATOMIC_RELAXED);
		l->curl = true;
		l->slot = slot;
		l->conn_id = conn_id;
		l->used_ns = now;
		if (obj) {
			l->obj = obj;
			l->ce = obj->ce;
			l->handle = obj->handle;
		} else {
			l->res = res;
			l->res_type = res->type;
			l->handle = (uint32_t) res->handle;
		}
		mine++;
	}
	if (!PPG(sweep_at)) {
		PPG(sweep_at) = now + 1000000000u;
	}
}

/* thread end: release and drop this thread's list */
void pp_conn_free(void)
{
	if (PPG(lconns)) {
		pp_open_forget(true);
		pp_lazy_free(PPG(lconns), PP_LOCAL_OPEN * sizeof(pp_lconn));
		PPG(lconns) = NULL;
	}
}

void pp_open_forget(bool release)
{
	while (PPG(lconns) && PPG(nlconns) > 0 && pp_opens) {
		lconn_drop(PPG(nlconns) - 1, release);
	}
	PPG(nlconns) = 0;
}

/* ---------------------------------------------------------------- targets */

typedef struct {
	char   b[TARGET_MAX + 1];
	size_t n;
} tgt_t;

static void t_put(tgt_t *t, const char *s, size_t len, bool lower)
{
	for (size_t i = 0; i < len && t->n < TARGET_MAX; i++) {
		unsigned char c = (unsigned char) s[i];
		/* control bytes never reach a label */
		t->b[t->n++] = c < 0x20 || c == 0x7f ? '?' : (char) (lower ? tolower(c) : c);
	}
	t->b[t->n] = '\0';
}

static void t_str(tgt_t *t, const char *s)
{
	t_put(t, s, strlen(s), false);
}

/* host:port, [v6]:port, localhost (a unix socket for MySQL and PostgreSQL
 * clients), or unix:<path> when the host is a path */
static void t_host(tgt_t *t, const char *host, size_t hlen, zend_long port, bool local_is_socket)
{
	while (hlen && isspace((unsigned char) *host)) {
		host++;
		hlen--;
	}
	while (hlen && isspace((unsigned char) host[hlen - 1])) {
		hlen--;
	}
	if (!hlen) {
		host = "localhost";
		hlen = 9;
	}
	if (host[0] == '/') {
		t_str(t, "unix:");
		t_put(t, host, hlen, false);
		return;
	}
	if (local_is_socket && hlen == 9 && !strncasecmp(host, "localhost", 9)) {
		t_str(t, "localhost");
		return;
	}
	bool v6 = memchr(host, ':', hlen) && host[0] != '[';
	if (v6) {
		t_str(t, "[");
	}
	t_put(t, host, hlen, true);
	if (v6) {
		t_str(t, "]");
	}
	if (port > 0) {
		char p[24];
		snprintf(p, sizeof(p), ":" ZEND_LONG_FMT, port);
		t_str(t, p);
	}
}

/* "host:port" or "[v6]:port" with an optional port: splits it */
static void split_host_port(const char *s, size_t len, const char **h, size_t *hl, zend_long *port)
{
	const char *colon = NULL;
	if (len && s[0] == '[') {
		const char *close = memchr(s, ']', len);
		if (close) {
			*h = s + 1;
			*hl = (size_t) (close - s - 1);
			if ((size_t) (close - s + 1) < len && close[1] == ':') {
				*port = port_num(close + 2);
			}
			return;
		}
	}
	for (size_t i = 0; i < len; i++) {
		if (s[i] == ':') {
			if (colon) { /* a bare IPv6 address: no port */
				colon = NULL;
				break;
			}
			colon = s + i;
		}
	}
	*h = s;
	*hl = colon ? (size_t) (colon - s) : len;
	if (colon) {
		char buf[16];
		size_t pl = len - (size_t) (colon + 1 - s);
		pl = pl < sizeof(buf) - 1 ? pl : sizeof(buf) - 1;
		memcpy(buf, colon + 1, pl);
		buf[pl] = '\0';
		*port = port_num(buf);
	}
}

static bool arg_str(zend_execute_data *ex, uint32_t n, const char **s, size_t *len)
{
	zval *z = pp_arg(ex, n);
	if (!z || Z_TYPE_P(z) != IS_STRING) {
		return false;
	}
	*s = Z_STRVAL_P(z);
	*len = Z_STRLEN_P(z);
	return true;
}

static zend_long arg_long(zend_execute_data *ex, uint32_t n, zend_long dflt)
{
	zval *z = pp_arg(ex, n);
	if (!z || Z_TYPE_P(z) == IS_NULL) {
		return dflt;
	}
	if (Z_TYPE_P(z) == IS_LONG) {
		return Z_LVAL_P(z);
	}
	if (Z_TYPE_P(z) == IS_STRING) {
		return port_num(Z_STRVAL_P(z));
	}
	return dflt;
}

/* the value of key in "k=v;k=v" (PDO) or "k=v k='v'" (libpq) */
static bool kv_find(const char *s, size_t len, const char *key, bool spaces, const char **v, size_t *vl)
{
	size_t kl = strlen(key), i = 0;
	while (i < len) {
		while (i < len && (s[i] == ';' || (spaces && isspace((unsigned char) s[i])))) {
			i++;
		}
		size_t ks = i;
		while (i < len && s[i] != '=' && s[i] != ';' && !(spaces && isspace((unsigned char) s[i]))) {
			i++;
		}
		size_t ke = i;
		while (spaces && i < len && isspace((unsigned char) s[i])) {
			i++;
		}
		if (i >= len || s[i] != '=') {
			continue;
		}
		i++;
		while (spaces && i < len && isspace((unsigned char) s[i])) {
			i++;
		}
		size_t vs = i, ve;
		if (spaces && i < len && s[i] == '\'') {
			vs = ++i;
			while (i < len && s[i] != '\'') {
				i += s[i] == '\\' ? 2 : 1;
			}
			ve = i < len ? i : len;
			i++;
		} else {
			while (i < len && s[i] != ';' && !(spaces && isspace((unsigned char) s[i]))) {
				i++;
			}
			ve = i;
		}
		if (ke - ks == kl && !strncasecmp(s + ks, key, kl)) {
			*v = s + vs;
			*vl = ve - vs;
			return true;
		}
	}
	return false;
}

/* first entry of a comma-separated list (libpq: several hosts) */
static size_t first_of(const char *s, size_t len)
{
	const char *c = memchr(s, ',', len);
	return c ? (size_t) (c - s) : len;
}

static void pg_target(tgt_t *t, const char *s, size_t len)
{
	const char *h = "", *p = NULL;
	size_t hl = 0, pl = 0;
	zend_long port = 5432;

	if ((len > 11 && !strncasecmp(s, "postgresql://", 13)) || (len > 10 && !strncasecmp(s, "postgres://", 11))) {
		const char *a = memchr(s, '/', len) + 2, *end = s + len;
		const char *stop = a;
		while (stop < end && *stop != '/' && *stop != '?' && *stop != '#') {
			stop++;
		}
		const char *at = NULL;
		for (const char *q = a; q < stop; q++) {
			if (*q == '@') {
				at = q;
			}
		}
		if (at) {
			a = at + 1;
		}
		size_t al = first_of(a, (size_t) (stop - a));
		split_host_port(a, al, &h, &hl, &port);
		if (port <= 0) {
			port = 5432;
		}
		if (!hl) {
			t_str(t, "localhost");
			return;
		}
		t_host(t, h, hl, port, false);
		return;
	}
	if (!kv_find(s, len, "host", true, &h, &hl) || !hl) {
		kv_find(s, len, "hostaddr", true, &h, &hl);
	}
	hl = first_of(h, hl);
	if (kv_find(s, len, "port", true, &p, &pl) && pl) {
		char buf[16];
		pl = first_of(p, pl);
		pl = pl < sizeof(buf) - 1 ? pl : sizeof(buf) - 1;
		memcpy(buf, p, pl);
		buf[pl] = '\0';
		port = port_num(buf);
	}
	if (!hl) {
		t_str(t, "localhost"); /* libpq's default: the unix socket */
		return;
	}
	t_host(t, h, hl, h[0] == '/' ? 0 : port, false);
}

/* "driver:k=v;k=v": host and port only; sqlite is a file, no connection */
static bool pdo_target(tgt_t *t, const char *dsn, size_t len)
{
	const char *colon = memchr(dsn, ':', len);
	if (!colon) {
		return false;
	}
	size_t dl = (size_t) (colon - dsn);
	const char *s = colon + 1;
	size_t sl = len - dl - 1;
	const char *v;
	size_t vl;

	if ((dl == 6 || dl == 7) && !strncasecmp(dsn, "sqlite", 6)) {
		return false;
	}
	if (dl == 5 && !strncasecmp(dsn, "mysql", 5)) {
		if (kv_find(s, sl, "unix_socket", false, &v, &vl) && vl) {
			t_str(t, "unix:");
			t_put(t, v, vl, false);
			return true;
		}
		const char *h = "";
		size_t hl = 0;
		kv_find(s, sl, "host", false, &h, &hl);
		zend_long port = 3306;
		if (kv_find(s, sl, "port", false, &v, &vl) && vl) {
			char buf[16];
			vl = vl < sizeof(buf) - 1 ? vl : sizeof(buf) - 1;
			memcpy(buf, v, vl);
			buf[vl] = '\0';
			port = port_num(buf);
		}
		t_host(t, h, hl, port, true);
		return true;
	}
	if (dl == 5 && !strncasecmp(dsn, "pgsql", 5)) {
		pg_target(t, s, sl); /* PDO turns ';' into spaces for libpq */
		return true;
	}
	if ((dl == 6 && !strncasecmp(dsn, "sqlsrv", 6)) || (dl == 5 && !strncasecmp(dsn, "dblib", 5))) {
		const char *h = "";
		size_t hl = 0;
		zend_long port = 1433;
		if (!kv_find(s, sl, "server", false, &h, &hl)) {
			kv_find(s, sl, "host", false, &h, &hl);
		}
		if (hl > 4 && !strncasecmp(h, "tcp:", 4)) {
			h += 4;
			hl -= 4;
		}
		const char *sep = memchr(h, ',', hl);
		if (!sep) {
			sep = memchr(h, ':', hl);
		}
		if (sep) {
			char buf[16];
			size_t pl = hl - (size_t) (sep + 1 - h);
			pl = pl < sizeof(buf) - 1 ? pl : sizeof(buf) - 1;
			memcpy(buf, sep + 1, pl);
			buf[pl] = '\0';
			port = port_num(buf);
			hl = (size_t) (sep - h);
		}
		const char *inst = memchr(h, '\\', hl); /* host\instance: the host */
		if (inst) {
			hl = (size_t) (inst - h);
		}
		t_host(t, h, hl, port, false);
		return true;
	}
	/* other drivers (odbc, oci, firebird, ...): the driver only */
	t_put(t, dsn, dl, true);
	t_str(t, ":");
	return true;
}

/* tcp://host:port, tls://..., unix:///path, or host:port */
static void url_like_target(tgt_t *t, const char *s, size_t len, zend_long port)
{
	const char *sep = len > 3 ? strstr(s, "://") : NULL;
	if (sep && (size_t) (sep - s) < len) {
		size_t sl = (size_t) (sep - s);
		const char *rest = sep + 3;
		size_t rl = len - sl - 3;
		if ((sl == 4 && !strncasecmp(s, "unix", 4)) || (sl == 3 && !strncasecmp(s, "udg", 3))) {
			t_str(t, "unix:");
			t_put(t, rest, rl, false);
			return;
		}
		s = rest;
		len = rl;
	}
	if (len && s[0] == '/') {
		t_host(t, s, len, 0, false);
		return;
	}
	const char *h;
	size_t hl;
	zend_long p = 0;
	split_host_port(s, len, &h, &hl, &p);
	t_host(t, h, hl, p > 0 ? p : port, false);
}

/* ---------------------------------------------------------------- PHP calls */

/* call a function without observing it; false when it failed or threw */
static bool call(const char *fn, uint32_t argc, zval *argv, zval *ret)
{
	zval name;
	ZVAL_STRING(&name, fn);
	ZVAL_UNDEF(ret);
	PPG(quiet) = true;
	int r = call_user_function(CG(function_table), NULL, &name, ret, argc, argv);
	PPG(quiet) = false;
	zval_ptr_dtor(&name);
	if (EG(exception)) {
		zend_clear_exception();
		r = FAILURE;
	}
	if (r != SUCCESS) {
		zval_ptr_dtor(ret);
		ZVAL_UNDEF(ret);
		return false;
	}
	return true;
}

static zval *read_prop(zval *obj, const char *name, size_t len, zval *rv)
{
#if PHP_VERSION_ID >= 80000
	zval *z = zend_read_property(Z_OBJCE_P(obj), Z_OBJ_P(obj), name, len, 1, rv);
#else
	zval *z = zend_read_property(Z_OBJCE_P(obj), obj, name, len, 1, rv);
#endif
	if (z) {
		ZVAL_DEREF(z);
	}
	return z;
}

/* ---------------------------------------------------------------- curl */

static double num(HashTable *h, const char *key)
{
	zval *z = zend_hash_str_find(h, key, strlen(key));
	if (!z) {
		return 0;
	}
	return Z_TYPE_P(z) == IS_DOUBLE ? Z_DVAL_P(z) : Z_TYPE_P(z) == IS_LONG ? (double) Z_LVAL_P(z) : 0;
}

static uint64_t secs_ns(double s)
{
	return s > 0 ? (uint64_t) (s * 1e9) : 0;
}

/* scheme://host:port of a URL, without user, path or query */
static void http_target(tgt_t *t, const char *u, size_t len)
{
	const char *sep = strstr(u, "://");
	if (!sep || (size_t) (sep - u) > 16) {
		t_str(t, "unknown");
		return;
	}
	size_t sl = (size_t) (sep - u);
	const char *a = sep + 3, *end = u + len, *stop = a;
	while (stop < end && *stop != '/' && *stop != '?' && *stop != '#') {
		stop++;
	}
	for (const char *q = a; q < stop; q++) {
		if (*q == '@') {
			a = q + 1;
		}
	}
	const char *h;
	size_t hl;
	zend_long port = 0;
	split_host_port(a, (size_t) (stop - a), &h, &hl, &port);
	if (port <= 0) {
		port = (sl == 5 && !strncasecmp(u, "https", 5)) ? 443 : (sl == 4 && !strncasecmp(u, "http", 4)) ? 80 : 0;
	}
	t_put(t, u, sl, true);
	t_str(t, "://");
	t_host(t, h, hl, port, false);
}

static zend_long curl_const(const char *name)
{
	zval *c = zend_get_constant_str(name, strlen(name));
	return c && Z_TYPE_P(c) == IS_LONG ? Z_LVAL_P(c) : -1;
}

/*
 * One finished transfer: libcurl's own numbers. errcode is curl_errno(), or
 * the result of curl_multi_info_read(). A transfer that failed to connect
 * (resolve, connect, TLS handshake, or a timeout before connecting) is a
 * failed connect, not a request.
 */
static void record_transfer(zval *handle, zval *holder, zend_long errcode, bool have_err)
{
	zval rv, args[2];
	if (!have_err) {
		ZVAL_COPY_VALUE(&args[0], handle);
		if (!call("curl_errno", 1, args, &rv)) {
			return;
		}
		errcode = Z_TYPE(rv) == IS_LONG ? Z_LVAL(rv) : 0;
		zval_ptr_dtor(&rv);
	}
	ZVAL_COPY_VALUE(&args[0], handle);
	if (!call("curl_getinfo", 1, args, &rv) || Z_TYPE(rv) != IS_ARRAY) {
		zval_ptr_dtor(&rv);
		return;
	}
	HashTable *h = Z_ARRVAL(rv);
	zval *url = zend_hash_str_find(h, "url", 3);
	tgt_t t = {{0}, 0};
	if (url && Z_TYPE_P(url) == IS_STRING) {
		http_target(&t, Z_STRVAL_P(url), Z_STRLEN_P(url));
	} else {
		t_str(&t, "unknown");
	}
	double dns = num(h, "namelookup_time"), conn = num(h, "connect_time");
	double pre = num(h, "pretransfer_time"), start = num(h, "starttransfer_time");
	double app = num(h, "appconnect_time_us") / 1e6; /* PHP 7.3+ */
	zval *cid = zend_hash_str_find(h, "conn_id", 7); /* PHP 8.5+ with libcurl 8.2+ */
	int64_t conn_id = cid && Z_TYPE_P(cid) == IS_LONG && Z_LVAL_P(cid) >= 0 ? (int64_t) Z_LVAL_P(cid) : -1;
	zval_ptr_dtor(&rv);

	zend_long connects = -1;
	static zend_long num_connects = -2;
	if (num_connects == -2) {
		num_connects = curl_const("CURLINFO_NUM_CONNECTS");
	}
	if (num_connects >= 0) {
		ZVAL_COPY_VALUE(&args[0], handle);
		ZVAL_LONG(&args[1], num_connects);
		if (call("curl_getinfo", 2, args, &rv)) {
			connects = Z_TYPE(rv) == IS_LONG ? Z_LVAL(rv) : -1;
			zval_ptr_dtor(&rv);
		}
	}
	if (connects < 0) {
		connects = conn > 0;
	}

	/* 6 resolve, 7 connect, 35 TLS handshake, 60 peer certificate, 28 timeout before connecting */
	if (errcode == 6 || errcode == 7 || errcode == 35 || errcode == 60 || (errcode == 28 && conn <= 0)) {
		record_connect(PP_CT_HTTP, t.b, t.n, false, false, 1, UINT64_MAX);
		return;
	}
	if (connects > 0) {
		uint32_t slot = record_connect(PP_CT_HTTP, t.b, t.n, false, true, (uint64_t) connects, secs_ns(app > 0 ? app : conn));
		if (pp_opens) {
			curl_open(holder, holder == handle, slot, conn_id, connects);
		}
	} else if (pp_opens) {
		curl_open(holder, holder == handle, conn_slot(PP_CT_HTTP, t.b, t.n, false), conn_id, 0); /* a reuse */
	}

	pp_slot *s = target_slot(t.b, t.n, t.b, t.n, PP_KIND_HTTP, PP_HTTP_OTHER);
	pp_add(&s->calls[connects > 0 ? 0 : 1], 1);
	if (pp_cfg.entry_connections && target_allowed(t.b, t.n)) {
		pp_slot *p = pair_slot(t.b, t.n, PP_KIND_HTTP);
		if (p) {
			pp_add(&p->calls[connects > 0 ? 0 : 1], 1);
		}
	}
	/* phases: cpu_ns dns, mem_peak connect, mem_retained tls, in_bytes ttfb */
	if (connects > 0) {
		pp_add(&s->cpu_ns, secs_ns(dns));
		pp_add(&s->mem_peak, secs_ns(conn - dns));
		pp_add(&s->mem_retained, app > 0 ? secs_ns(app - conn) : 0);
	}
	if (start > 0) {
		pp_add(&s->in_bytes, secs_ns(start - pre));
	}
}

/* ---------------------------------------------------------------- the end of a call */

static bool truthy(zval *z)
{
	return z && zend_is_true(z);
}

void pp_conn_end(zend_execute_data *ex, const zend_function *f, zval *retval, uint8_t kind)
{
	uint64_t ns = conn_pop(ex);
	if (PPG(quiet)) {
		return;
	}
	if (kind == PP_CN_CLOSE_THIS || kind == PP_CN_CLOSE_ARG1) {
		if (pp_opens) {
			open_untrack(kind == PP_CN_CLOSE_THIS
				? (Z_TYPE(ex->This) == IS_OBJECT ? &ex->This : NULL) : pp_arg(ex, 1));
		}
		return;
	}

	if (kind == PP_CN_CURL_EXEC || kind == PP_CN_CURL_INFO) {
		if (PPG(bailing) || EG(exception)) {
			return;
		}
		if (kind == PP_CN_CURL_EXEC) {
			zval *h = pp_arg(ex, 1);
			if (h) {
				record_transfer(h, h, 0, false);
			}
			return;
		}
		if (retval && Z_TYPE_P(retval) == IS_ARRAY) {
			zval *h = zend_hash_str_find(Z_ARRVAL_P(retval), "handle", 6);
			zval *r = zend_hash_str_find(Z_ARRVAL_P(retval), "result", 6);
			if (h) {
				record_transfer(h, pp_arg(ex, 1), r && Z_TYPE_P(r) == IS_LONG ? Z_LVAL_P(r) : 0, true);
			}
		}
		return;
	}

	bool ok = !EG(exception) && !PPG(bailing) && !(retval && Z_TYPE_P(retval) == IS_FALSE);
	bool persistent = false;
	uint8_t type = 0;
	tgt_t t = {{0}, 0};
	const char *s;
	size_t len;

	switch (kind) {
	case PP_CN_PDO: {
		type = PP_CT_PDO;
		if (!arg_str(ex, 1, &s, &len) || !pdo_target(&t, s, len)) {
			return; /* sqlite, or no DSN: not a connection */
		}
		zval *o = pp_arg(ex, 4);
		if (o && Z_TYPE_P(o) == IS_ARRAY) {
			persistent = truthy(zend_hash_index_find(Z_ARRVAL_P(o), 12)); /* PDO::ATTR_PERSISTENT */
		}
		break;
	}
	case PP_CN_MYSQLI:
	case PP_CN_MYSQLI_REAL:
	case PP_CN_MYSQLI_REAL_FN: {
		uint32_t o = kind == PP_CN_MYSQLI_REAL_FN;
		type = PP_CT_MYSQLI;
		if (kind == PP_CN_MYSQLI && ZEND_CALL_NUM_ARGS(ex) == 0 && f->common.scope) {
			return; /* new mysqli() without arguments only initializes */
		}
		if (!arg_str(ex, 1 + o, &s, &len)) {
			s = "";
			len = 0;
		}
		if (len > 2 && s[0] == 'p' && s[1] == ':') {
			persistent = true;
			s += 2;
			len -= 2;
		}
		const char *sock;
		size_t sl;
		if ((!len || (len == 9 && !strncasecmp(s, "localhost", 9))) && arg_str(ex, 6 + o, &sock, &sl) && sl) {
			t_str(&t, "unix:");
			t_put(&t, sock, sl, false);
		} else {
			zend_long port = arg_long(ex, 5 + o, 0);
			t_host(&t, s, len, port > 0 ? port : 3306, true);
		}
		if (ok && kind == PP_CN_MYSQLI && f->common.scope) {
			/* the constructor returns nothing: without exceptions, ask */
			zval rv;
			if (call("mysqli_connect_errno", 0, NULL, &rv)) {
				ok = Z_TYPE(rv) != IS_LONG || Z_LVAL(rv) == 0;
				zval_ptr_dtor(&rv);
			}
		}
		break;
	}
	case PP_CN_PG:
	case PP_CN_PGP:
		type = PP_CT_PGSQL;
		persistent = kind == PP_CN_PGP;
		if (!arg_str(ex, 1, &s, &len)) {
			return;
		}
		pg_target(&t, s, len);
		break;
	case PP_CN_REDIS:
	case PP_CN_REDISP:
	case PP_CN_SW_CLIENT: {
		type = kind == PP_CN_SW_CLIENT ? PP_CT_SWOOLE : PP_CT_REDIS;
		persistent = kind == PP_CN_REDISP;
		if (!arg_str(ex, 1, &s, &len)) {
			return;
		}
		zend_long port = arg_long(ex, 2, kind == PP_CN_SW_CLIENT ? 0 : 6379);
		if (len && s[0] != '/' && port <= 0 && kind != PP_CN_SW_CLIENT) {
			port = 6379;
		}
		url_like_target(&t, s, len, port);
		break;
	}
	case PP_CN_REDIS_CLUSTER: {
		type = PP_CT_REDIS;
		persistent = truthy(pp_arg(ex, 5));
		zval *seeds = pp_arg(ex, 2);
		zval *first = NULL;
		if (seeds && Z_TYPE_P(seeds) == IS_ARRAY) {
			ZEND_HASH_FOREACH_VAL(Z_ARRVAL_P(seeds), first) {
				break;
			} ZEND_HASH_FOREACH_END();
		}
		if (first && Z_TYPE_P(first) == IS_STRING) {
			url_like_target(&t, Z_STRVAL_P(first), Z_STRLEN_P(first), 6379);
		} else if (arg_str(ex, 1, &s, &len)) {
			t_str(&t, "cluster:"); /* seeds from redis.clusters.seeds, by name */
			t_put(&t, s, len, false);
		} else {
			t_str(&t, "unknown");
		}
		break;
	}
	case PP_CN_AMQP:
	case PP_CN_AMQPP: {
		type = PP_CT_AMQP;
		persistent = kind == PP_CN_AMQPP;
		zval *obj = Z_TYPE(ex->This) == IS_OBJECT ? &ex->This : NULL;
		zval hrv, prv, *host = obj ? read_prop(obj, "host", 4, &hrv) : NULL;
		zval *port = obj ? read_prop(obj, "port", 4, &prv) : NULL;
		if (host && Z_TYPE_P(host) == IS_STRING) {
			t_host(&t, Z_STRVAL_P(host), Z_STRLEN_P(host),
				port && Z_TYPE_P(port) == IS_LONG ? Z_LVAL_P(port) : 5672, false);
		} else {
			t_str(&t, "unknown");
		}
		if (host == &hrv) {
			zval_ptr_dtor(&hrv);
		}
		if (port == &prv) {
			zval_ptr_dtor(&prv);
		}
		break;
	}
	case PP_CN_SSC:
		type = PP_CT_SOCKET;
		persistent = (arg_long(ex, 5, 0) & 1) != 0; /* STREAM_CLIENT_PERSISTENT */
		if (!arg_str(ex, 1, &s, &len)) {
			return;
		}
		url_like_target(&t, s, len, 0);
		break;
	case PP_CN_FSOCK:
	case PP_CN_PFSOCK:
		type = PP_CT_SOCKET;
		persistent = kind == PP_CN_PFSOCK;
		if (!arg_str(ex, 1, &s, &len)) {
			return;
		}
		url_like_target(&t, s, len, arg_long(ex, 2, -1));
		break;
	case PP_CN_SOCKET:
		type = PP_CT_SOCKET;
		if (!arg_str(ex, 2, &s, &len)) {
			return;
		}
		url_like_target(&t, s, len, arg_long(ex, 3, 0));
		break;
	case PP_CN_SW_MYSQL: {
		type = PP_CT_SWOOLE;
		zval *cfg = pp_arg(ex, 1);
		zval *h = cfg && Z_TYPE_P(cfg) == IS_ARRAY ? zend_hash_str_find(Z_ARRVAL_P(cfg), "host", 4) : NULL;
		zval *p = cfg && Z_TYPE_P(cfg) == IS_ARRAY ? zend_hash_str_find(Z_ARRVAL_P(cfg), "port", 4) : NULL;
		if (h && Z_TYPE_P(h) == IS_STRING) {
			zend_long port = p ? zval_get_long(p) : 0;
			t_host(&t, Z_STRVAL_P(h), Z_STRLEN_P(h), port > 0 ? port : 3306, false);
		} else {
			t_str(&t, "unknown");
		}
		break;
	}
	default:
		return;
	}
	if (!t.n) {
		t_str(&t, "unknown");
	}
	uint32_t slot = record_connect(type, t.b, t.n, persistent, ok, 1, ns);
	if (pp_opens && ok) {
		/* what holds the connection: the object a method connects, the
		 * value a function returns, or the link it was given */
		zval *h = NULL;
		switch (kind) {
		case PP_CN_MYSQLI_REAL_FN:
		case PP_CN_SOCKET:
			h = pp_arg(ex, 1);
			break;
		case PP_CN_PG:
		case PP_CN_PGP:
		case PP_CN_SSC:
		case PP_CN_FSOCK:
		case PP_CN_PFSOCK:
			h = retval;
			break;
		default: /* methods; mysqli_connect() and PDO::connect() (static) return it */
			h = Z_TYPE(ex->This) == IS_OBJECT ? &ex->This : retval;
		}
		open_track(h, slot);
	}
}
