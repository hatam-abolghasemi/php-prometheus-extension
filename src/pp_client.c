/*
 * Client operations (php_prometheus.queries): the engine every client uses.
 *
 * An operation is hooked whether or not its function is observed: a client
 * library in vendor/ (Predis, php-amqplib) is excluded from the function
 * series, and an extension's method (AMQPQueue::get, RdKafka's consume) is in
 * no category the app observes. Its begin reads the call's arguments into an
 * entry of this thread's small stack of operations in progress, with the
 * nearest observed function below as its caller; its end reads the result,
 * and counts the operation in the slot its shape names.
 *
 * Which client a function belongs to is decided once per function, by its
 * name, when the name cache resolves it: nothing is hooked for a client that
 * php_prometheus.clients leaves out, nor for one the app doesn't use.
 *
 * Per operation: two clock reads, one walk of at most 8 frames for the caller,
 * the kind's parsing, one lookup in the slot cache. Nothing is allocated per
 * call; this thread's tables are made at its first operation.
 */
#include "pp_client.h"

#include <string.h>

#include "zend_exceptions.h"
#include "zend_interfaces.h"

#ifndef GC_ADDREF /* PHP < 7.3 */
#define GC_ADDREF(p) (++GC_REFCOUNT(p))
#endif

#define PP_OPS      16   /* operations in progress per thread: nested ones are rare */
#define PP_QCACHE   512  /* operation slots remembered per thread (direct-mapped) */
#define PP_COBJS    64   /* client objects remembered per thread (direct-mapped) */

typedef struct pp_qcache {
	uint64_t key;
	uint32_t slot;
	uint16_t gen;
} pp_qcache;

/* ---- php_prometheus.clients ---- */

static const char *client_names[PP_CT_END] = {
	[PP_CT_PDO] = "pdo", [PP_CT_MYSQLI] = "mysqli", [PP_CT_PGSQL] = "pgsql", [PP_CT_REDIS] = "redis",
	[PP_CT_PREDIS] = "predis", [PP_CT_AMQP] = "amqp", [PP_CT_AMQPLIB] = "amqplib", [PP_CT_RDKAFKA] = "rdkafka",
};

/* "redis,predis" -> a bit per client; false on an unknown name */
static bool client_list(const char *list, uint32_t *bits)
{
	*bits = 0;
	const char *p = list;
	while (*p) {
		while (*p == ',' || *p == ' ') {
			p++;
		}
		const char *s = p;
		while (*p && *p != ',' && *p != ' ') {
			p++;
		}
		if (p == s) {
			continue;
		}
		bool found = false;
		for (int t = 1; t < PP_CT_END; t++) {
			if (client_names[t] && strlen(client_names[t]) == (size_t) (p - s) && !strncmp(client_names[t], s, (size_t) (p - s))) {
				*bits |= UINT32_C(1) << t;
				found = true;
			}
		}
		if (!found) {
			return false;
		}
	}
	return true;
}

/* 1: clients was invalid, 2: clients_disabled was (each falls back to its default) */
int pp_client_config(const char *clients, const char *disabled)
{
	uint32_t all = 0, on, off;
	for (int t = 1; t < PP_CT_END; t++) {
		if (client_names[t]) {
			all |= UINT32_C(1) << t;
		}
	}
	int r = 0;
	if (!clients || !*clients || !strcmp(clients, "auto")) {
		on = all;
	} else if (!client_list(clients, &on)) {
		on = all;
		r |= 1;
	}
	if (!client_list(disabled ? disabled : "", &off)) {
		off = 0;
		r |= 2;
	}
	pp_cfg.clients = on & ~off;
	return r;
}

uint8_t pp_client_kind(const char *name, size_t len, bool user)
{
	uint8_t type = 0, k = pp_sql_kind(name, len, user, &type);
	if (!k) {
		k = pp_redis_kind(name, len, user, &type);
	}
	if (!k) {
		k = pp_queue_kind(name, len, user, &type);
	}
	return k && (pp_cfg.clients & (UINT32_C(1) << type)) ? k : 0;
}

/* ---- small helpers for the clients ---- */

void pp_op_set(char *dst, uint8_t *len, size_t cap, const char *s, size_t n)
{
	if (n >= cap) {
		n = cap - 1;
	}
	memcpy(dst, s, n);
	dst[n] = '\0';
	*len = (uint8_t) n;
}

void pp_op_lower(char *s, size_t n)
{
	for (size_t k = 0; k < n; k++) {
		if (s[k] >= 'A' && s[k] <= 'Z') {
			s[k] = (char) (s[k] + 32);
		}
	}
}

zend_object *pp_this(zend_execute_data *ex)
{
	return Z_TYPE(ex->This) == IS_OBJECT ? Z_OBJ(ex->This) : NULL;
}

zend_object *pp_arg_obj(zend_execute_data *ex, uint32_t n)
{
	zval *z = pp_arg(ex, n);
	return z && Z_TYPE_P(z) == IS_OBJECT ? Z_OBJ_P(z) : NULL;
}

/* still the same live object: its handle's bucket holds it */
bool pp_obj_alive(const zend_object *o, uint32_t handle)
{
	if (!o || handle >= EG(objects_store).top) {
		return false;
	}
	zend_object *b = EG(objects_store).object_buckets[handle];
	return b == o && IS_OBJ_VALID(b) && !(GC_FLAGS(b) & IS_OBJ_FREE_CALLED);
}

/*
 * A declared property's value, whatever its visibility, read from the object's
 * own table: no handler, no __get, no code of the app runs. The class or its
 * parents declare it; a private one is found in the class that declares it.
 */
zval *pp_prop(zend_object *o, const char *name, size_t len)
{
	for (zend_class_entry *ce = o ? o->ce : NULL; ce; ce = ce->parent) {
		zend_property_info *pi = zend_hash_str_find_ptr(&ce->properties_info, name, len);
		if (!pi || (pi->flags & ZEND_ACC_STATIC) || pi->ce != ce) {
			continue;
		}
		zval *z = OBJ_PROP(o, pi->offset);
		ZVAL_DEREF(z);
		return Z_TYPE_P(z) == IS_UNDEF ? NULL : z;
	}
	/* a dynamic property (some classes of old extensions keep them there) */
	if (o && o->properties) {
		zval *z = zend_hash_str_find(o->properties, name, len);
		if (z) {
			if (Z_TYPE_P(z) == IS_INDIRECT) {
				z = Z_INDIRECT_P(z);
			}
			ZVAL_DEREF(z);
			return Z_TYPE_P(z) == IS_UNDEF ? NULL : z;
		}
	}
	return NULL;
}

zval *pp_prop2(zend_object *o, const char *a, const char *b)
{
	zval *z = pp_prop(o, a, strlen(a));
	return z || !b ? z : pp_prop(o, b, strlen(b));
}

/* An internal method of an extension's object (errorInfo, dump, getName):
 * called with nothing observed, its exception dropped. Only on rare paths. */
bool pp_call_method(zend_object *o, const char *lcname, uint32_t argc, zval *argv, zval *ret)
{
	ZVAL_UNDEF(ret);
	zend_function *fn = o ? zend_hash_str_find_ptr(&o->ce->function_table, lcname, strlen(lcname)) : NULL;
	if (!fn || fn->type != ZEND_INTERNAL_FUNCTION || (fn->common.fn_flags & ZEND_ACC_STATIC)) {
		return false;
	}
	zend_object *saved = EG(exception);
	if (saved) {
		return false; /* nothing may run while an exception is in flight */
	}
	PPG(quiet) = true;
#if PHP_VERSION_ID >= 80000
	zend_call_known_instance_method(fn, o, ret, argc, argv);
#else
	zval obj;
	ZVAL_OBJ(&obj, o);
	(void) argv;
	if (argc == 0) {
		zend_call_method(&obj, o->ce, &fn, lcname, strlen(lcname), ret, 0, NULL, NULL);
	}
#endif
	PPG(quiet) = false;
	if (EG(exception)) {
		zend_clear_exception();
		zval_ptr_dtor(ret);
		ZVAL_UNDEF(ret);
		return false;
	}
	return Z_TYPE_P(ret) != IS_UNDEF;
}

/* an internal function (pg_last_error): called with nothing observed, its
 * exception dropped; only on rare paths */
bool pp_call_function(const char *name, uint32_t argc, zval *argv, zval *ret)
{
	ZVAL_UNDEF(ret);
	if (EG(exception)) {
		return false;
	}
	zval fn;
	ZVAL_STRING(&fn, name);
	PPG(quiet) = true;
	int r = call_user_function(CG(function_table), NULL, &fn, ret, argc, argv);
	PPG(quiet) = false;
	zval_ptr_dtor(&fn);
	if (EG(exception)) {
		zend_clear_exception();
		r = FAILURE;
	}
	if (r != SUCCESS || Z_TYPE_P(ret) == IS_UNDEF) {
		zval_ptr_dtor(ret);
		ZVAL_UNDEF(ret);
		return false;
	}
	return true;
}

/* the class or a parent is named lcname (lowercase, with its namespace) */
bool pp_class_is(const zend_class_entry *ce, const char *lcname, size_t len)
{
	for (; ce; ce = ce->parent) {
		if (ZSTR_LEN(ce->name) == len && !strncasecmp(ZSTR_VAL(ce->name), lcname, len)) {
			return true;
		}
	}
	return false;
}

static bool has(const char *hay, size_t n, const char *needle)
{
	size_t l = strlen(needle);
	for (size_t i = 0; i + l <= n; i++) {
		if (!strncasecmp(hay + i, needle, l)) {
			return true;
		}
	}
	return false;
}

/*
 * A bounded name for what went wrong, from the exception's class and message:
 * the same few names for every client, so one alert covers them all.
 */
const char *pp_error_kind(zend_object *exc)
{
	if (!exc) {
		return "other";
	}
	const char *cn = ZSTR_VAL(exc->ce->name);
	size_t cl = ZSTR_LEN(exc->ce->name);
	zval *m = pp_prop(exc, "message", 7);
	const char *msg = m && Z_TYPE_P(m) == IS_STRING ? Z_STRVAL_P(m) : "";
	size_t ml = m && Z_TYPE_P(m) == IS_STRING ? Z_STRLEN_P(m) : 0;
	if (ml > 256) {
		ml = 256;
	}
	/* server replies first: they name themselves */
	if (!strncmp(msg, "READONLY", 8)) {
		return "readonly";
	}
	if (!strncmp(msg, "OOM", 3)) {
		return "oom";
	}
	if (!strncmp(msg, "WRONGTYPE", 9)) {
		return "wrongtype";
	}
	if (!strncmp(msg, "MOVED", 5) || !strncmp(msg, "ASK ", 4) || !strncmp(msg, "CLUSTERDOWN", 11)
			|| !strncmp(msg, "TRYAGAIN", 8)) {
		return "cluster";
	}
	if (has(msg, ml, "NOT_FOUND")) {
		return "not_found";
	}
	if (has(msg, ml, "ACCESS_REFUSED") || has(msg, ml, "NOAUTH") || has(msg, ml, "NOPERM")
			|| has(msg, ml, "WRONGPASS")) {
		return "access_refused";
	}
	if (has(msg, ml, "PRECONDITION_FAILED")) {
		return "precondition";
	}
	if (has(cn, cl, "Timeout") || has(msg, ml, "timed out") || has(msg, ml, "timeout")) {
		return "timeout";
	}
	if (has(cn, cl, "Connection") || has(cn, cl, "IOException") || has(msg, ml, "connection")
			|| has(msg, ml, "broken pipe") || has(msg, ml, "socket") || has(msg, ml, "went away")
			|| has(msg, ml, "read error") || has(msg, ml, "refused")) {
		return "connection";
	}
	return "other";
}

/* ---- client objects ---- */

pp_cobj *pp_cobj_find(const zend_object *o)
{
	if (!o || !PPG(cobjs)) {
		return NULL;
	}
	pp_cobj *e = &PPG(cobjs)[o->handle % PP_COBJS];
	return e->obj == o && e->handle == o->handle && e->ce == o->ce ? e : NULL;
}

pp_cobj *pp_cobj_take(const zend_object *o)
{
	if (!o) {
		return NULL;
	}
	if (!PPG(cobjs) && !(PPG(cobjs) = pp_lazy_alloc(PP_COBJS * sizeof(pp_cobj)))) {
		return NULL;
	}
	pp_cobj *e = &PPG(cobjs)[o->handle % PP_COBJS];
	if (e->obj != o || e->handle != o->handle || e->ce != o->ce) {
		memset(e, 0, sizeof(*e));
		e->obj = o;
		e->handle = o->handle;
		e->ce = o->ce;
		e->db = -1;
	}
	return e;
}

/* ---- slots ---- */

/* a field of a slot name "a\x1fb\x1f...": field k */
static const char *field(const pp_slot *s, int k, size_t *len)
{
	const char *p = s->name, *end = s->name + s->name_len;
	for (; k > 0 && p < end; k--) {
		const char *sep = memchr(p, PP_LABEL_SEP, (size_t) (end - p));
		p = sep ? sep + 1 : end;
	}
	const char *sep = memchr(p, PP_LABEL_SEP, (size_t) (end - p));
	*len = (size_t) ((sep ? sep : end) - p);
	return p;
}

static void put(char *name, size_t *n, const char *s, size_t len)
{
	if (*n + len > PP_NAME_MAX) {
		len = PP_NAME_MAX - *n;
	}
	memcpy(name + *n, s, len);
	*n += len;
}

/*
 * The slot of a shape run by caller: "type\x1ftarget\x1foperation\x1fresource\x1fcaller",
 * and for its errors of one kind, the same name then "\x1ferror". Found through
 * the thread's direct-mapped cache; the name is built only on a miss, and
 * checked against the slot's gen so a recycled slot is claimed again.
 */
static pp_slot *op_slot(const pp_shape *q, const zend_function *caller, const char *err)
{
	uint64_t th = q->tslot != PP_NO_SLOT ? __atomic_load_n(&pp_slots[q->tslot].hash, __ATOMIC_RELAXED)
		: q->tlen ? pp_fnv1a(q->target, q->tlen) : 3;
	uint64_t key = pp_mix(pp_fnv1a(q->res, q->rlen) ^ ((uint64_t) q->type << 48))
		^ pp_mix(pp_fnv1a(q->op, q->oplen) + 1) ^ pp_mix(th) ^ pp_mix(caller ? pp_function_key(caller) : 5)
		^ pp_mix(q->qid * 7 + 11) ^ (err ? pp_mix(pp_fnv1a(err, strlen(err)) + 13) : 0);
	key |= 1;
	if (!PPG(qcache) && !(PPG(qcache) = pp_lazy_alloc(PP_QCACHE * sizeof(pp_qcache)))) {
		return &pp_slots[PP_QUERY_OTHER]; /* no memory for the cache: counted, as "other" */
	}
	pp_qcache *c = &PPG(qcache)[key % PP_QCACHE];
	if (c->key == key && (c->slot < PP_FIRST_NAMED
			|| (uint16_t) __atomic_load_n(&pp_slots[c->slot].gen, __ATOMIC_RELAXED) == c->gen)) {
		return &pp_slots[c->slot];
	}

	char name[PP_NAME_MAX + 1], cname[PP_NAME_MAX + 1];
	size_t n = 0, tl = 0;
	const char *t = pp_conn_type_name(q->type);
	put(name, &n, t, strlen(t));
	put(name, &n, "\x1f", 1);
	if (q->tslot != PP_NO_SLOT) { /* the connection slot is "type\x1ftarget\x1f0|1" */
		const char *target = field(&pp_slots[q->tslot], 1, &tl);
		put(name, &n, target, tl);
	} else {
		put(name, &n, q->target, q->tlen);
	}
	put(name, &n, "\x1f", 1);
	put(name, &n, q->op, q->oplen);
	put(name, &n, "\x1f", 1);
	put(name, &n, q->res, q->rlen);
	put(name, &n, "\x1f", 1);
	if (pp_stmt_texts) { /* "query_id\x1f": 12 hex digits, "other" or "", before the caller,
	                      * so caller="other" groups keep it */
		static const char hex[] = "0123456789abcdef";
		char id[12];
		if (q->qid == PP_QID_OTHER) {
			put(name, &n, "other", 5);
		} else if (q->qid != PP_QID_NONE) {
			for (int k = 0; k < 12; k++) {
				id[k] = hex[(q->qid >> (44 - 4 * k)) & 15];
			}
			put(name, &n, id, 12);
		}
		put(name, &n, "\x1f", 1);
	}
	if (caller) {
		size_t cl = pp_display_name(caller, cname);
		/* the error after it: keep room for it */
		put(name, &n, cname, err && cl + n + 18 > PP_NAME_MAX ? (PP_NAME_MAX > n + 18 ? PP_NAME_MAX - n - 18 : 0) : cl);
	}
	if (err) {
		put(name, &n, "\x1f", 1);
		put(name, &n, err, strlen(err));
	}
	uint32_t idx = pp_shm_claim(name, n, 0, err ? PP_KIND_CLERR : PP_KIND_QUERY);
	c->key = key;
	c->slot = idx;
	c->gen = (uint16_t) __atomic_load_n(&pp_slots[idx].gen, __ATOMIC_RELAXED);
	return &pp_slots[idx];
}

static void count(const pp_shape *q, const zend_function *caller, uint8_t status, uint64_t ns, bool timed,
	const pp_op *c, const char *err)
{
	pp_count_op(op_slot(q, caller, NULL), status, ns, timed, c ? c->msgs : 0, c ? c->bytes : 0,
		c ? c->misses : 0, c ? c->redeliv : 0);
	if (status == PP_EXCEPTION) {
		pp_count(op_slot(q, caller, err ? err : "other"), PP_EXCEPTION, 0, false);
	}
}

void pp_client_emit(const pp_shape *q, const zend_function *caller, uint8_t status, uint64_t ns,
	const pp_op *counts)
{
	count(q, caller, status, ns, true, counts, counts ? counts->err : NULL);
}

/* ---- begin and end ---- */

void pp_client_begin(zend_execute_data *ex, uint8_t kind)
{
	if (UNEXPECTED(PPG(quiet)) || !pp_slots) {
		return;
	}
	pp_note_fork();
	if (!PPG(ops) && !(PPG(ops) = pecalloc(PP_OPS, sizeof(pp_op), 1))) {
		return;
	}
	if (PPG(nops) >= PP_OPS) {
		return; /* its end finds no entry: not counted */
	}
	pp_op *op = &PPG(ops)[PPG(nops)];
	memset(op, 0, offsetof(pp_op, q));
	memset(&op->q, 0, offsetof(pp_shape, op)); /* the strings are set by length */
	op->ex = ex;
	op->kind = kind;
	op->q.tslot = PP_NO_SLOT;
	op->q.op[0] = op->q.res[0] = op->q.target[0] = '\0';
	op->caller = pp_caller_of(ex);
	if (kind < PP_QK_REDIS) {
		pp_sql_begin(op, ex);
	} else if (kind < PP_QK_AMQP_PUBLISH) {
		pp_redis_begin(op, ex);
	} else {
		pp_queue_begin(op, ex);
	}
	if (op->obj) {
		op->handle = op->obj->handle;
	}
	if (op->obj2) {
		/* a message an argument holds: on the execute backend the arguments
		 * are released before the end reads it */
		op->handle2 = op->obj2->handle;
		GC_ADDREF(op->obj2);
	}
	PPG(nops)++;
	op->start_ns = pp_mono_ns(); /* last: the parsing above is not the operation's time */
}

static void end_at(uint32_t i, zval *retval, uint8_t status, uint64_t end_ns)
{
	pp_op *op = &PPG(ops)[i];
	if (op->obj && !pp_obj_alive(op->obj, op->handle)) {
		op->obj = NULL;
	}
	zend_object *held = op->obj2;
	if (op->kind < PP_QK_REDIS) {
		pp_sql_end(op, retval, &status, end_ns);
	} else if (op->kind < PP_QK_AMQP_PUBLISH) {
		pp_redis_end(op, retval, &status, end_ns);
	} else {
		pp_queue_end(op, retval, &status, end_ns);
	}
	if (held) {
		PPG(quiet) = true; /* a destructor it may run is not an operation */
		OBJ_RELEASE(held);
		PPG(quiet) = false;
	}
	if (!(op->flags & PP_OPF_SKIP)) {
		if (op->flags & PP_OPF_FAILED && status == PP_OK) {
			status = PP_EXCEPTION;
		}
		if (status == PP_EXCEPTION && !op->err) {
			op->err = EG(exception) ? pp_error_kind(EG(exception)) : "other";
		}
		bool timed = !(op->flags & PP_OPF_UNTIMED);
		count(&op->q, op->caller, status, timed ? end_ns - op->start_ns : 0, timed, op, op->err);
	}
	/* the entry goes; the ones above it (coroutines interleaving) move down */
	uint32_t n = PPG(nops);
	if (i + 1 < n) {
		memmove(&PPG(ops)[i], &PPG(ops)[i + 1], (n - i - 1) * sizeof(pp_op));
	}
	PPG(nops) = n - 1;
}

void pp_client_end(zend_execute_data *ex, zval *retval)
{
	if (UNEXPECTED(PPG(quiet)) || !PPG(nops)) {
		return;
	}
	uint64_t end_ns = pp_mono_ns();
	for (uint32_t k = PPG(nops); k > 0; k--) {
		if (PPG(ops)[k - 1].ex == ex) {
			end_at(k - 1, retval && Z_TYPE_P(retval) != IS_UNDEF ? retval : NULL, pp_outcome(), end_ns);
			return;
		}
	}
}

void pp_client_abort_all(void)
{
	uint64_t end_ns = pp_mono_ns();
	while (PPG(nops) > 0) {
		end_at(PPG(nops) - 1, NULL, PP_ABORT, end_ns);
	}
}

/* request end: operations a bailout left open (the observer ends them; the
 * execute backend may not get to) release what they hold */
void pp_client_reset(void)
{
	while (PPG(nops) > 0) {
		pp_op *op = &PPG(ops)[--PPG(nops)];
		if (op->obj2) {
			OBJ_RELEASE(op->obj2);
		}
	}
}

void pp_client_free(void)
{
	if (PPG(ops)) {
		pefree(PPG(ops), 1);
		PPG(ops) = NULL;
	}
	PPG(nops) = 0;
	if (PPG(cobjs)) {
		pp_lazy_free(PPG(cobjs), PP_COBJS * sizeof(pp_cobj));
		PPG(cobjs) = NULL;
	}
	if (PPG(qcache)) {
		pp_lazy_free(PPG(qcache), PP_QCACHE * sizeof(pp_qcache));
		PPG(qcache) = NULL;
	}
	pp_sql_free();
	pp_queue_free();
}
