/*
 * Queries (php_prometheus.queries): database calls by operation, table,
 * target and caller, without their values.
 *
 * The SQL is read only far enough to find its shape: the first keyword (the
 * operation) and the first table after FROM, INTO or UPDATE. A small scanner,
 * not a parser: it skips comments, strings and parentheses, and reads at most
 * PP_SQL_SCAN bytes. A query run directly (PDO::query, mysqli::query) is read
 * at each call; a prepared one once at prepare(), and its shape is found again
 * at execute() through a small per-thread table keyed by the statement object.
 *
 * Per call: the scan (direct queries only), one lookup in the thread's query
 * slot cache, and the slot's counters. Nothing is allocated per call; the
 * thread's two tables are made at its first query.
 */
#include "pp.h"

#include <string.h>

#define PP_SQL_SCAN   4096 /* bytes of SQL read for the shape */
#define PP_TABLE_MAX  63
#define PP_STMTS      256  /* prepared statements remembered per thread (direct-mapped) */
#define PP_QCACHE     512  /* query slots remembered per thread (direct-mapped) */

enum {
	PP_QK_NONE = 0,
	PP_QK_PDO_QUERY,      /* PDO::query, PDO::exec: (sql), $this the connection */
	PP_QK_PDO_PREPARE,    /* PDO::prepare: (sql), returns the statement */
	PP_QK_PDO_EXECUTE,    /* PDOStatement::execute: $this the statement */
	PP_QK_MY_QUERY,       /* mysqli::query, mysqli::real_query: (sql), $this the connection */
	PP_QK_MY_QUERY_FN,    /* mysqli_query, mysqli_real_query: (link, sql) */
	PP_QK_MY_PREPARE,     /* mysqli::prepare: (sql), returns the statement */
	PP_QK_MY_PREPARE_FN,  /* mysqli_prepare: (link, sql) */
	PP_QK_MY_EXECUTE,     /* mysqli_stmt::execute: $this the statement */
	PP_QK_MY_EXECUTE_FN,  /* mysqli_stmt_execute: (stmt) */
};

static const struct { const char *name; uint8_t kind; } query_fns[] = {
	{"PDO::query", PP_QK_PDO_QUERY},
	{"PDO::exec", PP_QK_PDO_QUERY},
	{"PDO::prepare", PP_QK_PDO_PREPARE},
	{"PDOStatement::execute", PP_QK_PDO_EXECUTE},
	{"mysqli::query", PP_QK_MY_QUERY},
	{"mysqli::real_query", PP_QK_MY_QUERY},
	{"mysqli_query", PP_QK_MY_QUERY_FN},
	{"mysqli_real_query", PP_QK_MY_QUERY_FN},
	{"mysqli::prepare", PP_QK_MY_PREPARE},
	{"mysqli_prepare", PP_QK_MY_PREPARE_FN},
	{"mysqli_stmt::execute", PP_QK_MY_EXECUTE},
	{"mysqli_stmt_execute", PP_QK_MY_EXECUTE_FN},
};

enum { OP_SELECT, OP_INSERT, OP_UPDATE, OP_DELETE, OP_OTHER };
static const char *op_names[] = {"select", "insert", "update", "delete", "other"};

/* a query's shape: what the slot is named after, besides its caller */
typedef struct {
	uint8_t  type;      /* PP_CT_PDO or PP_CT_MYSQLI */
	uint8_t  op;
	uint8_t  tlen;
	uint32_t tslot;     /* the connection's target slot, or PP_NO_SLOT */
	char     table[PP_TABLE_MAX + 1];
} shape_t;

typedef struct pp_stmt {
	const zend_object *obj;
	uint32_t handle;
	shape_t  shape;
} pp_stmt;

typedef struct pp_qcache {
	uint64_t key;
	uint32_t slot;
	uint16_t gen;
} pp_qcache;

uint8_t pp_query_kind(const char *name, size_t len)
{
	for (size_t i = 0; i < sizeof(query_fns) / sizeof(query_fns[0]); i++) {
		if (strlen(query_fns[i].name) == len && !strncasecmp(query_fns[i].name, name, len)) {
			return query_fns[i].kind;
		}
	}
	return PP_QK_NONE;
}

/* ---- the SQL scanner ---- */

static bool ident_char(unsigned char c)
{
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '$'
		|| c >= 0x80;
}

/* past whitespace and comments: -- and # to the line end, and block comments */
static size_t skip_space(const char *s, size_t i, size_t n)
{
	while (i < n) {
		unsigned char c = (unsigned char) s[i];
		if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f') {
			i++;
		} else if (c == '#' || (c == '-' && i + 1 < n && s[i + 1] == '-')) {
			while (i < n && s[i] != '\n') {
				i++;
			}
		} else if (c == '/' && i + 1 < n && s[i + 1] == '*') {
			i += 2;
			while (i + 1 < n && !(s[i] == '*' && s[i + 1] == '/')) {
				i++;
			}
			i += 2;
		} else {
			break;
		}
	}
	return i < n ? i : n;
}

/* the word at i, as [i, *end) */
static bool word_is(const char *s, size_t i, size_t end, const char *w)
{
	size_t l = strlen(w);
	return end - i == l && !strncasecmp(s + i, w, l);
}

static size_t word_end(const char *s, size_t i, size_t n)
{
	while (i < n && ident_char((unsigned char) s[i])) {
		i++;
	}
	return i;
}

/* a table name at i: identifiers and quoted identifiers joined by dots,
 * lowercased, quotes dropped; "" when something else starts there */
static void read_table(const char *s, size_t i, size_t n, shape_t *q)
{
	size_t o = 0;
	i = skip_space(s, i, n);
	for (;;) {
		if (i >= n) {
			break;
		}
		char close = s[i] == '`' ? '`' : s[i] == '"' ? '"' : s[i] == '[' ? ']' : 0;
		size_t a, b;
		if (close) {
			a = ++i;
			while (i < n && s[i] != close) {
				i++;
			}
			b = i;
			if (i < n) {
				i++;
			}
		} else {
			a = i;
			i = b = word_end(s, i, n);
		}
		if (b == a) {
			break;
		}
		for (size_t k = a; k < b && o < PP_TABLE_MAX; k++) {
			char c = s[k];
			q->table[o++] = (char) (c >= 'A' && c <= 'Z' ? c + 32 : c);
		}
		if (i < n && s[i] == '.' && o < PP_TABLE_MAX) {
			q->table[o++] = '.';
			i++;
			continue;
		}
		break;
	}
	if (o && q->table[o - 1] == '.') {
		o--;
	}
	q->tlen = (uint8_t) o;
}

/*
 * The operation and the first table. select and delete: the first FROM at
 * the top level (not in a subquery); insert and replace: after INTO; update:
 * the word after UPDATE and its modifiers. Strings and parentheses are
 * skipped, so a FROM inside them is never taken.
 */
static void sql_shape(const char *s, size_t n, shape_t *q)
{
	q->op = OP_OTHER;
	q->tlen = 0;
	if (n > PP_SQL_SCAN) {
		n = PP_SQL_SCAN;
	}
	size_t i = skip_space(s, 0, n);
	while (i < n && s[i] == '(') { /* (SELECT ...) UNION ... */
		i = skip_space(s, i + 1, n);
	}
	size_t e = word_end(s, i, n);
	const char *want; /* the keyword before the table */
	if (word_is(s, i, e, "select")) {
		q->op = OP_SELECT;
		want = "from";
	} else if (word_is(s, i, e, "insert") || word_is(s, i, e, "replace")) {
		q->op = OP_INSERT;
		want = "into";
	} else if (word_is(s, i, e, "delete")) {
		q->op = OP_DELETE;
		want = "from";
	} else if (word_is(s, i, e, "update")) {
		q->op = OP_UPDATE;
		i = skip_space(s, e, n);
		for (;;) { /* UPDATE LOW_PRIORITY IGNORE ONLY t */
			size_t we = word_end(s, i, n);
			if (word_is(s, i, we, "low_priority") || word_is(s, i, we, "ignore") || word_is(s, i, we, "only")) {
				i = skip_space(s, we, n);
				continue;
			}
			break;
		}
		read_table(s, i, n, q);
		return;
	} else {
		return;
	}
	int depth = 0;
	for (i = e; i < n; ) {
		unsigned char c = (unsigned char) s[i];
		if (c == '\'' || c == '"' || c == '`') {
			for (i++; i < n && (unsigned char) s[i] != c; i++) {
				if (s[i] == '\\') {
					i++;
				}
			}
			i++;
		} else if (c == '(') {
			depth++;
			i++;
		} else if (c == ')') {
			depth--;
			i++;
		} else if (c == '-' || c == '#' || c == '/') {
			size_t j = skip_space(s, i, n);
			i = j > i ? j : i + 1;
		} else if (ident_char(c)) {
			size_t we = word_end(s, i, n);
			if (depth <= 0 && word_is(s, i, we, want)) {
				read_table(s, we, n, q);
				return;
			}
			i = we;
		} else {
			i++;
		}
	}
}

/* ---- prepared statements ---- */

static pp_stmt *stmt_entry(const zend_object *o)
{
	if (!PPG(stmts)) {
		PPG(stmts) = pecalloc(PP_STMTS, sizeof(pp_stmt), 1);
	}
	return &PPG(stmts)[o->handle % PP_STMTS];
}

/* the shape remembered at prepare(), or NULL (prepared before queries were
 * seen, or its entry was taken by another statement since) */
static const shape_t *stmt_shape(const zend_object *o)
{
	if (!o || !PPG(stmts)) {
		return NULL;
	}
	const pp_stmt *e = &PPG(stmts)[o->handle % PP_STMTS];
	return e->obj == o && e->handle == o->handle ? &e->shape : NULL;
}

/* ---- slots ---- */

static uint64_t mix(uint64_t x)
{
	x ^= x >> 33;
	x *= UINT64_C(0xff51afd7ed558ccd);
	x ^= x >> 33;
	return x;
}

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
 * The slot of a shape run by caller: "type\x1ftarget\x1foperation\x1ftable\x1fcaller".
 * Found through the thread's direct-mapped cache; the name is built only on
 * a miss, and checked against the slot's gen so a recycled slot is claimed again.
 */
static pp_slot *query_slot(const shape_t *q, const zend_function *caller)
{
	uint64_t th = q->tslot == PP_NO_SLOT ? 3 : __atomic_load_n(&pp_slots[q->tslot].hash, __ATOMIC_RELAXED);
	uint64_t key = mix(pp_fnv1a(q->table, q->tlen) ^ ((uint64_t) q->op << 56) ^ ((uint64_t) q->type << 48))
		^ mix(th) ^ mix(caller ? pp_function_key(caller) : 5);
	key |= 1;
	if (!PPG(qcache)) {
		PPG(qcache) = pecalloc(PP_QCACHE, sizeof(pp_qcache), 1);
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
	}
	put(name, &n, "\x1f", 1);
	put(name, &n, op_names[q->op], strlen(op_names[q->op]));
	put(name, &n, "\x1f", 1);
	put(name, &n, q->table, q->tlen);
	put(name, &n, "\x1f", 1);
	if (caller) {
		size_t cl = pp_display_name(caller, cname);
		put(name, &n, cname, cl);
	}
	uint32_t idx = pp_shm_claim(name, n, 0, PP_KIND_QUERY);
	c->key = key;
	c->slot = idx;
	c->gen = (uint16_t) __atomic_load_n(&pp_slots[idx].gen, __ATOMIC_RELAXED);
	return &pp_slots[idx];
}

static zval *arg(zend_execute_data *ex, uint32_t n)
{
	if (n > ZEND_CALL_NUM_ARGS(ex)) {
		return NULL;
	}
	zval *z = ZEND_CALL_ARG(ex, n);
	ZVAL_DEREF(z);
	return Z_TYPE_P(z) == IS_UNDEF ? NULL : z;
}

static const zend_object *arg_obj(zend_execute_data *ex, uint32_t n)
{
	zval *z = arg(ex, n);
	return z && Z_TYPE_P(z) == IS_OBJECT ? Z_OBJ_P(z) : NULL;
}

static const zend_object *this_obj(zend_execute_data *ex)
{
	return Z_TYPE(ex->This) == IS_OBJECT ? Z_OBJ(ex->This) : NULL;
}

/* the shape of a query whose SQL is argument n, run on connection conn */
static bool shape_of(zend_execute_data *ex, uint32_t n, const zend_object *conn, uint8_t type, shape_t *q)
{
	zval *z = arg(ex, n);
	if (!z || Z_TYPE_P(z) != IS_STRING) {
		return false;
	}
	q->type = type;
	q->tslot = pp_conn_target_of(conn);
	sql_shape(Z_STRVAL_P(z), Z_STRLEN_P(z), q);
	return true;
}

/*
 * The end of a call of a query function (observed, with queries on). A
 * prepare only remembers the statement's shape; a query or an execute is
 * counted. An execute whose statement wasn't seen prepared counts with
 * operation="other": the totals stay right.
 */
void pp_query_end(zend_execute_data *ex, zval *retval, uint8_t kind, uint8_t status, uint64_t ns, bool timed,
	const zend_function *caller)
{
	shape_t q;
	const shape_t *qp = &q;
	const zend_object *st = NULL;

	switch (kind) {
		case PP_QK_PDO_PREPARE:
		case PP_QK_MY_PREPARE:
		case PP_QK_MY_PREPARE_FN: {
			bool fn = kind == PP_QK_MY_PREPARE_FN;
			if (!retval || Z_TYPE_P(retval) != IS_OBJECT
					|| !shape_of(ex, fn ? 2 : 1, fn ? arg_obj(ex, 1) : this_obj(ex),
						kind == PP_QK_PDO_PREPARE ? PP_CT_PDO : PP_CT_MYSQLI, &q)) {
				return;
			}
			pp_stmt *e = stmt_entry(Z_OBJ_P(retval));
			e->obj = Z_OBJ_P(retval);
			e->handle = Z_OBJ_P(retval)->handle;
			e->shape = q;
			return;
		}
		case PP_QK_PDO_QUERY:
		case PP_QK_MY_QUERY:
			if (!shape_of(ex, 1, this_obj(ex), kind == PP_QK_PDO_QUERY ? PP_CT_PDO : PP_CT_MYSQLI, &q)) {
				return;
			}
			break;
		case PP_QK_MY_QUERY_FN:
			if (!shape_of(ex, 2, arg_obj(ex, 1), PP_CT_MYSQLI, &q)) {
				return;
			}
			break;
		case PP_QK_PDO_EXECUTE:
		case PP_QK_MY_EXECUTE:
		case PP_QK_MY_EXECUTE_FN:
			st = kind == PP_QK_MY_EXECUTE_FN ? arg_obj(ex, 1) : this_obj(ex);
			qp = stmt_shape(st);
			if (!qp) {
				memset(&q, 0, sizeof(q));
				q.type = kind == PP_QK_PDO_EXECUTE ? PP_CT_PDO : PP_CT_MYSQLI;
				q.op = OP_OTHER;
				q.tslot = PP_NO_SLOT;
				qp = &q;
			}
			break;
		default:
			return;
	}

	pp_count(query_slot(qp, caller), status, ns, timed);
}

void pp_query_free(void)
{
	if (PPG(stmts)) {
		pefree(PPG(stmts), 1);
		PPG(stmts) = NULL;
	}
	if (PPG(qcache)) {
		pefree(PPG(qcache), 1);
		PPG(qcache) = NULL;
	}
}
