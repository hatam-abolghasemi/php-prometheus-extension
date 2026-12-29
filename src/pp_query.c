/*
 * SQL operations: PDO, mysqli and pgsql queries, prepared statements and
 * transactions, by operation, table, target and caller, without their values.
 *
 * The SQL is read only far enough to find its shape: the first keyword (the
 * operation) and the first table after FROM, INTO or UPDATE. A small scanner,
 * not a parser: it skips comments, strings and parentheses, and reads at most
 * PP_SQL_SCAN bytes. A query run directly (PDO::query, mysqli::query) is read
 * at each call; a prepared one once at prepare(), and its shape is found again
 * at execute() through a small per-thread table keyed by the statement.
 *
 * A failed query (an exception, or false from a client in silent mode) is an
 * error, by the kind its SQLSTATE names: a deadlock, a lock wait timeout, a
 * constraint, a lost connection. A transaction is also an operation of its
 * own, from begin to commit or rollback: the time it held its locks.
 */
#include "pp_client.h"

#include <string.h>

#include "zend_exceptions.h"

#define PP_SQL_SCAN   4096 /* bytes of SQL read for the shape */
#define PP_TABLE_MAX  63
#define PP_STMTS      256  /* prepared statements remembered per thread (direct-mapped) */
#define PP_FP_IN      16384 /* query_fingerprint: bytes of SQL normalized */
#define PP_FP_SEEN    256   /* SQL strings a thread remembers the query_id of */

enum { OP_SELECT, OP_INSERT, OP_UPDATE, OP_DELETE, OP_OTHER };
static const char *op_names[] = {"select", "insert", "update", "delete", "other"};

/* what the scanner finds */
typedef struct {
	uint8_t op;
	uint8_t tlen;
	char    table[PP_TABLE_MAX + 1];
} shape_t;

typedef struct pp_stmt {
	uint64_t key;       /* the statement object, or a pgsql statement's name and connection */
	pp_shape shape;
} pp_stmt;

#define FN 1 /* a function: the connection or statement is its first argument */

static const struct { const char *name; uint8_t kind; uint8_t type; uint8_t flags; } sql_fns[] = {
	{"PDO::query", PP_QK_SQL_QUERY, PP_CT_PDO, 0},
	{"PDO::exec", PP_QK_SQL_QUERY, PP_CT_PDO, 0},
	{"PDO::prepare", PP_QK_SQL_PREPARE, PP_CT_PDO, 0},
	{"PDOStatement::execute", PP_QK_SQL_EXECUTE, PP_CT_PDO, 0},
	{"PDO::beginTransaction", PP_QK_TX_BEGIN, PP_CT_PDO, 0},
	{"PDO::commit", PP_QK_TX_COMMIT, PP_CT_PDO, 0},
	{"PDO::rollBack", PP_QK_TX_ROLLBACK, PP_CT_PDO, 0},
	{"mysqli::query", PP_QK_SQL_QUERY, PP_CT_MYSQLI, 0},
	{"mysqli::real_query", PP_QK_SQL_QUERY, PP_CT_MYSQLI, 0},
	{"mysqli::multi_query", PP_QK_SQL_QUERY, PP_CT_MYSQLI, 0},
	{"mysqli::execute_query", PP_QK_SQL_QUERY, PP_CT_MYSQLI, 0},
	{"mysqli_query", PP_QK_SQL_QUERY, PP_CT_MYSQLI, FN},
	{"mysqli_real_query", PP_QK_SQL_QUERY, PP_CT_MYSQLI, FN},
	{"mysqli_multi_query", PP_QK_SQL_QUERY, PP_CT_MYSQLI, FN},
	{"mysqli_execute_query", PP_QK_SQL_QUERY, PP_CT_MYSQLI, FN},
	{"mysqli::prepare", PP_QK_SQL_PREPARE, PP_CT_MYSQLI, 0},
	{"mysqli_prepare", PP_QK_SQL_PREPARE, PP_CT_MYSQLI, FN},
	{"mysqli_stmt::execute", PP_QK_SQL_EXECUTE, PP_CT_MYSQLI, 0},
	{"mysqli_stmt_execute", PP_QK_SQL_EXECUTE, PP_CT_MYSQLI, FN},
	{"mysqli::begin_transaction", PP_QK_TX_BEGIN, PP_CT_MYSQLI, 0},
	{"mysqli::commit", PP_QK_TX_COMMIT, PP_CT_MYSQLI, 0},
	{"mysqli::rollback", PP_QK_TX_ROLLBACK, PP_CT_MYSQLI, 0},
	{"mysqli_begin_transaction", PP_QK_TX_BEGIN, PP_CT_MYSQLI, FN},
	{"mysqli_commit", PP_QK_TX_COMMIT, PP_CT_MYSQLI, FN},
	{"mysqli_rollback", PP_QK_TX_ROLLBACK, PP_CT_MYSQLI, FN},
	{"pg_query", PP_QK_PG_QUERY, PP_CT_PGSQL, 0},
	{"pg_query_params", PP_QK_PG_QUERY, PP_CT_PGSQL, 0},
	{"pg_prepare", PP_QK_PG_PREPARE, PP_CT_PGSQL, 0},
	{"pg_execute", PP_QK_PG_EXECUTE, PP_CT_PGSQL, 0},
};

uint8_t pp_sql_kind(const char *name, size_t len, bool user, uint8_t *type)
{
	if (user) {
		return 0;
	}
	for (size_t i = 0; i < sizeof(sql_fns) / sizeof(sql_fns[0]); i++) {
		if (strlen(sql_fns[i].name) == len && !strncasecmp(sql_fns[i].name, name, len)) {
			*type = sql_fns[i].type;
			return sql_fns[i].kind;
		}
	}
	return 0;
}

/* whether a function of the table takes its connection or statement first */
static bool is_fn(const zend_execute_data *ex)
{
	return !ex->func->common.scope;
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

/* ---- the fingerprint (query_fingerprint) ---- */

/*
 * The statement without its values, in out (at most PP_FP_IN bytes): string
 * literals, numbers and placeholders become ?, comments go, whitespace is one
 * space and none around ( ) and before ,; a list of only ? collapses to (?),
 * and repeated rows "(?), (?)" to one. Double-quoted text is taken for a
 * string (MySQL), not an identifier, so no value ever reaches /metrics.
 *
 * quote: what a backslash before a quote means in a string, which depends on
 * the database. *escaped: a string has one; *open: a string never ended.
 */
enum { BS_ESCAPES, BS_PLAIN, BS_STOP /* unknown: nothing from that string on */ };

/* the end of a dollar-quoted string ($$...$$, $tag$...$tag$) at i, or 0 */
static size_t dollar_end(const char *s, size_t i, size_t n)
{
	size_t t = i + 1;
	while (t < n && s[t] != '$' && ident_char((unsigned char) s[t])) {
		t++;
	}
	if (t >= n || s[t] != '$' || (s[i + 1] >= '0' && s[i + 1] <= '9')) {
		return 0;
	}
	size_t len = t + 1 - i;
	for (size_t k = t + 1; k + len <= n; k++) {
		if (!memcmp(s + k, s + i, len)) {
			return k + len;
		}
	}
	return n; /* it never ends: all of the rest is its text */
}

/* a [quoted name] (SQL Server) at i, not an array or a subscript (PostgreSQL) */
static bool bracket_name(const char *s, size_t i, size_t n, char prev)
{
	if (ident_char((unsigned char) prev) || prev == ']' || prev == ')' || prev == '?' || i + 1 >= n
			|| !ident_char((unsigned char) s[i + 1]) || (s[i + 1] >= '0' && s[i + 1] <= '9')) {
		return false;
	}
	for (i++; i < n && s[i] != ']'; i++) {
		if (s[i] == '\'' || s[i] == '"' || s[i] == '$') {
			return false;
		}
	}
	return i < n;
}

static size_t normalize_as(const char *s, size_t n, char *out, int quote, bool *escaped, bool *open)
{
	size_t o = 0;
	bool space = false;
	*escaped = *open = false;
#define EMIT(c) do { if (o < PP_FP_IN) { out[o++] = (c); } } while (0)
	for (size_t i = 0; i < n; ) {
		unsigned char c = (unsigned char) s[i];
		if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'
				|| c == '#' || (c == '-' && i + 1 < n && s[i + 1] == '-')
				|| (c == '/' && i + 1 < n && s[i + 1] == '*')) {
			size_t j = skip_space(s, i, n);
			i = j > i ? j : i + 1;
			space = true;
			continue;
		}
		if (space && o && out[o - 1] != '(' && c != ')' && c != ',') {
			EMIT(' ');
		}
		space = false;
		char prev = o ? out[o - 1] : ' '; /* what the token follows: a number only after a non-word */
		if (c == '\'' || c == '"') {           /* a string: '...', "...", with \ and doubled quotes */
			bool ended = false;
			for (i++; i < n; i++) {
				if (s[i] == '\\' && quote != BS_PLAIN) {
					i++;
					if (i < n && (unsigned char) s[i] == c) {
						*escaped = true;
						if (quote == BS_STOP) {
							EMIT('?');
							return o;
						}
					}
				} else if ((unsigned char) s[i] == c) {
					if (i + 1 < n && (unsigned char) s[i + 1] == c) {
						i++;
					} else {
						ended = true;
						break;
					}
				}
			}
			*open |= !ended;
			i++;
			EMIT('?');
		} else if (c == '$' && !ident_char((unsigned char) prev) && dollar_end(s, i, n)) {
			i = dollar_end(s, i, n);
			EMIT('?');
		} else if ((c >= '0' && c <= '9' && !ident_char((unsigned char) prev))
				|| (c == '.' && i + 1 < n && s[i + 1] >= '0' && s[i + 1] <= '9' && !ident_char((unsigned char) prev))) {
			for (i++; i < n; i++) {              /* 12, 1.5, 0x1F, 1e-3 */
				unsigned char d = (unsigned char) s[i];
				if (!(ident_char(d) || d == '.' || ((d == '+' || d == '-') && (s[i - 1] == 'e' || s[i - 1] == 'E')))) {
					break;
				}
			}
			EMIT('?');
		} else if ((c == ':' && i + 1 < n && ident_char((unsigned char) s[i + 1]) && prev != ':'
				&& !(i > 0 && s[i - 1] == ':'))
				|| (c == '$' && i + 1 < n && s[i + 1] >= '0' && s[i + 1] <= '9')) {
			i = word_end(s, i + 1, n);           /* :name, $1 */
			EMIT('?');
		} else if (c == '`' || (c == '[' && bracket_name(s, i, n, prev))) { /* a quoted identifier: kept */
			char close = c == '`' ? '`' : ']';
			EMIT((char) c);
			for (i++; i < n && s[i] != close; i++) {
				EMIT(s[i]);
			}
			if (i < n) {
				EMIT(close);
				i++;
			}
		} else if (ident_char(c)) {
			size_t e = word_end(s, i, n);
			for (; i < e; i++) {
				EMIT(s[i]);
			}
		} else {
			i++;
			if (c == ',') {
				EMIT(',');
				space = true;                      /* one space after a comma */
				continue;
			}
			EMIT((char) c);
			if (c == ']') {
				/* "[?, ?, ?]" -> "[?]" */
				size_t k = o - 1;
				while (k > 0 && (out[k - 1] == '?' || out[k - 1] == ',' || out[k - 1] == ' ')) {
					k--;
				}
				if (k > 0 && out[k - 1] == '[' && out[k] == '?') {
					o = k;
					EMIT('?');
					EMIT(']');
				}
			}
			if (c == ')') {
				/* "(?, ?, ?)" -> "(?)" */
				size_t k = o - 1, q = 0;
				while (k > 0 && (out[k - 1] == '?' || out[k - 1] == ',' || out[k - 1] == ' ')) {
					q += out[k - 1] == '?';
					k--;
				}
				if (k > 0 && out[k - 1] == '(' && q > 0) {
					o = k;
					EMIT('?');
					EMIT(')');
				}
				/* "(?), (?)" -> "(?)": rows of VALUES */
				if (o >= 8 && !memcmp(out + o - 8, "(?), (?)", 8)) {
					o -= 5;
				}
			}
		}
	}
#undef EMIT
	return o;
}

/*
 * 'it\'s' is one string on MySQL, and 'C:\' is one on PostgreSQL and SQLite.
 * Read the wrong way, a value would be taken for SQL. The reading that ends
 * every string is the database's; when that doesn't tell, the text stops at
 * the first such string.
 */
static size_t normalize(const char *s, size_t n, char *out)
{
	bool escaped, open, open_plain, unused;
	const bool cut = n > PP_FP_IN;
	if (cut) {
		n = PP_FP_IN;
	}
	size_t o = normalize_as(s, n, out, BS_ESCAPES, &escaped, &open);
	if (EXPECTED(!escaped)) {
		return o;
	}
	o = normalize_as(s, n, out, BS_PLAIN, &unused, &open_plain);
	if (!cut && open != open_plain) {
		return open ? o : normalize_as(s, n, out, BS_ESCAPES, &unused, &open);
	}
	return normalize_as(s, n, out, BS_STOP, &unused, &open);
}

/* the store's entry for qid: claimed if new; NULL when the store is full */
static bool stmt_store(uint64_t qid, const char *text, size_t len, bool truncated)
{
	uint32_t n = pp_hdr->max_queries;
	for (uint32_t k = 0; k < n; k++) {
		pp_stmt_text *e = &pp_stmt_texts[(qid + k) % n];
		uint32_t st = __atomic_load_n(&e->state, __ATOMIC_ACQUIRE);
		if (st == PP_SLOT_READY) {
			if (e->qid == qid) {
				return true;
			}
			continue;
		}
		uint32_t empty = PP_SLOT_EMPTY;
		if (st == PP_SLOT_EMPTY && __atomic_compare_exchange_n(&e->state, &empty, PP_SLOT_CLAIMING, false,
				__ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
			e->qid = qid;
			e->len = (uint16_t) (len < PP_STMT_TEXT ? len : PP_STMT_TEXT);
			e->truncated = len > PP_STMT_TEXT;
			memcpy(e->text, text, e->len);
			__atomic_store_n(&e->state, PP_SLOT_READY, __ATOMIC_RELEASE);
			return true;
		}
		/* being claimed by another process, perhaps for this very statement:
		 * a duplicate entry is harmless, the listener writes each qid once */
	}
	(void) truncated;
	return false;
}

/*
 * The statement's query_id. A thread remembers it by the SQL string's own
 * hash, which PHP keeps in the string: an ORM that runs the same SQL string
 * again (Doctrine's query cache) gets it with one lookup, without normalizing.
 * SQL with values written into it is new text each time: normalized and
 * hashed at every call. Stored in the shared store when first seen;
 * PP_QID_OTHER when the store is full.
 */
static uint64_t fingerprint(zend_string *sql)
{
	if (!PPG(fpbuf)) {
		PPG(fpbuf) = pemalloc(PP_FP_IN, 1);
		PPG(fpseen) = pecalloc(PP_FP_SEEN * 2, sizeof(uint64_t), 1);
	}
	uint64_t raw = (uint64_t) zend_string_hash_val(sql) ^ ((uint64_t) ZSTR_LEN(sql) << 40);
	uint64_t *seen = &PPG(fpseen)[(raw % PP_FP_SEEN) * 2]; /* [raw key, query_id] */
	if (seen[0] == raw && seen[1]) {
		return seen[1];
	}
	size_t len = normalize(ZSTR_VAL(sql), ZSTR_LEN(sql), PPG(fpbuf));
	uint64_t qid = (pp_fnv1a(PPG(fpbuf), len) & UINT64_C(0xffffffffffff)) | 2; /* never NONE or OTHER */
	if (!stmt_store(qid, PPG(fpbuf), len, len > PP_STMT_TEXT)) {
		qid = PP_QID_OTHER;
	}
	seen[0] = raw;
	seen[1] = qid;
	return qid;
}


/* ---- prepared statements ---- */

static pp_stmt *stmt_entry(uint64_t key, bool take)
{
	if (!PPG(stmts)) {
		if (!take || !(PPG(stmts) = pp_lazy_alloc(PP_STMTS * sizeof(pp_stmt)))) {
			return NULL;
		}
	}
	pp_stmt *e = &PPG(stmts)[pp_mix(key) % PP_STMTS];
	return take || e->key == key ? e : NULL;
}

static uint64_t obj_key(const zend_object *o)
{
	return ((uint64_t) (uintptr_t) o << 1) ^ ((uint64_t) o->handle << 48) ^ 1;
}

/* a pgsql statement: its name on its connection */
static uint64_t pg_key(zval *conn, zval *name)
{
	uint64_t c = conn && Z_TYPE_P(conn) == IS_OBJECT ? (uint64_t) (uintptr_t) Z_OBJ_P(conn)
		: conn && Z_TYPE_P(conn) == IS_RESOURCE ? (uint64_t) Z_RES_HANDLE_P(conn) : 0;
	return (pp_fnv1a(Z_STRVAL_P(name), Z_STRLEN_P(name)) ^ pp_mix(c + 7)) | 2;
}

/* ---- shapes ---- */

static void set_sql(pp_op *op, zval *z)
{
	if (!z || Z_TYPE_P(z) != IS_STRING) {
		PP_SET_OP(&op->q, "other", 5);
		return;
	}
	shape_t s;
	sql_shape(Z_STRVAL_P(z), Z_STRLEN_P(z), &s);
	PP_SET_OP(&op->q, op_names[s.op], strlen(op_names[s.op]));
	PP_SET_RES(&op->q, s.table, s.tlen);
	op->q.qid = pp_stmt_texts ? fingerprint(Z_STR_P(z)) : PP_QID_NONE;
}

static void set_conn(pp_op *op, zend_object *conn)
{
	op->obj = conn;
	op->q.tslot = pp_conn_target_of(conn);
}

/* pgsql functions take an optional connection first: a string there is the SQL or the name */
static zval *pg_args(zend_execute_data *ex, zval **conn)
{
	zval *a1 = pp_arg(ex, 1);
	if (a1 && Z_TYPE_P(a1) != IS_STRING) {
		*conn = a1;
		return pp_arg(ex, 2);
	}
	*conn = NULL;
	return a1;
}

void pp_sql_begin(pp_op *op, zend_execute_data *ex)
{
	/* the client, from the class or function name: PDO*, mysqli*, pg_* */
	const zend_string *n = ex->func->common.scope ? ex->func->common.scope->name : ex->func->common.function_name;
	char c0 = ZSTR_LEN(n) > 1 ? (char) (ZSTR_VAL(n)[0] | 32) : 0, c1 = ZSTR_LEN(n) > 1 ? (char) (ZSTR_VAL(n)[1] | 32) : 0;
	op->q.type = c0 == 'm' ? PP_CT_MYSQLI : c1 == 'g' ? PP_CT_PGSQL : PP_CT_PDO;
	bool fn = is_fn(ex);

	switch (op->kind) {
		case PP_QK_SQL_QUERY:
		case PP_QK_SQL_PREPARE:
			set_conn(op, fn ? pp_arg_obj(ex, 1) : pp_this(ex));
			set_sql(op, pp_arg(ex, fn ? 2 : 1));
			if (op->kind == PP_QK_SQL_PREPARE) {
				op->flags |= PP_OPF_SKIP; /* remembered for its executes */
			}
			return;
		case PP_QK_SQL_EXECUTE: {
			zend_object *st = fn ? pp_arg_obj(ex, 1) : pp_this(ex);
			pp_stmt *e = st ? stmt_entry(obj_key(st), false) : NULL;
			op->obj = st;
			if (e) {
				op->q = e->shape;
			} else { /* prepared before queries were seen, or its entry was taken since */
				PP_SET_OP(&op->q, "other", 5);
			}
			return;
		}
		case PP_QK_PG_QUERY:
		case PP_QK_PG_PREPARE: {
			zval *conn, *a = pg_args(ex, &conn);
			if (conn && Z_TYPE_P(conn) == IS_OBJECT) {
				set_conn(op, Z_OBJ_P(conn));
			} else {
				op->q.tslot = pp_conn_target_zv(conn); /* a resource on PHP 7 */
			}
			if (op->kind == PP_QK_PG_PREPARE) {
				op->flags |= PP_OPF_SKIP;
				zval *sql = pp_arg(ex, conn ? 3 : 2);
				set_sql(op, sql);
				op->aux = a && Z_TYPE_P(a) == IS_STRING ? pg_key(conn, a) : 0;
			} else {
				set_sql(op, a);
			}
			return;
		}
		case PP_QK_PG_EXECUTE: {
			zval *conn, *name = pg_args(ex, &conn);
			pp_stmt *e = name && Z_TYPE_P(name) == IS_STRING ? stmt_entry(pg_key(conn, name), false) : NULL;
			if (e) {
				op->q = e->shape;
			} else {
				PP_SET_OP(&op->q, "other", 5);
				op->q.tslot = pp_conn_target_zv(conn);
			}
			if (conn && Z_TYPE_P(conn) == IS_OBJECT) {
				op->obj = Z_OBJ_P(conn);
			}
			return;
		}
		case PP_QK_TX_BEGIN:
		case PP_QK_TX_COMMIT:
		case PP_QK_TX_ROLLBACK:
			set_conn(op, fn ? pp_arg_obj(ex, 1) : pp_this(ex));
			if (op->kind == PP_QK_TX_BEGIN) {
				PP_SET_OP(&op->q, "begin", 5);
			} else if (op->kind == PP_QK_TX_COMMIT) {
				PP_SET_OP(&op->q, "commit", 6);
			} else {
				PP_SET_OP(&op->q, "rollback", 8);
			}
			return;
	}
}

/* ---- errors ---- */

/* a bounded name for a failed statement: from its SQLSTATE, and the driver's
 * own code where the SQLSTATE says too little (MySQL's HY000) */
static const char *sqlstate_kind(const char *st, size_t len, long code)
{
	switch (code) {
		case 1205: case 3572: return "lock_timeout";   /* lock wait timeout, NOWAIT */
		case 1213: return "deadlock";
		case 2002: case 2003: case 2006: case 2013: case 2055: return "connection";
		case 3024: return "timeout";                    /* max_execution_time */
	}
	if (len < 2) {
		return NULL;
	}
	if (len >= 5 && !strncmp(st, "55P03", 5)) {
		return "lock_timeout";
	}
	if (len >= 5 && !strncmp(st, "57014", 5)) {
		return "timeout";                               /* statement_timeout, a cancel */
	}
	if (!strncmp(st, "40", 2)) {
		return "deadlock";                              /* deadlock, serialization failure */
	}
	if (!strncmp(st, "08", 2) || !strncmp(st, "57P", 3)) {
		return "connection";
	}
	if (!strncmp(st, "23", 2)) {
		return "constraint";
	}
	if (!strncmp(st, "42", 2)) {
		return "syntax_or_access";
	}
	if (!strncmp(st, "22", 2)) {
		return "data";
	}
	if (!strncmp(st, "53", 2)) {
		return "resources";
	}
	return "other";
}

/* [SQLSTATE, driver code, message] as errorInfo() gives it */
static const char *from_info(zval *info)
{
	if (!info || Z_TYPE_P(info) != IS_ARRAY) {
		return NULL;
	}
	zval *st = zend_hash_index_find(Z_ARRVAL_P(info), 0);
	zval *code = zend_hash_index_find(Z_ARRVAL_P(info), 1);
	if (!st || Z_TYPE_P(st) != IS_STRING) {
		return NULL;
	}
	if (!strcmp(Z_STRVAL_P(st), "00000")) {
		return NULL;
	}
	return sqlstate_kind(Z_STRVAL_P(st), Z_STRLEN_P(st), code && Z_TYPE_P(code) == IS_LONG ? (long) Z_LVAL_P(code) : 0);
}

static const char *exception_kind(zend_object *exc)
{
	const char *k = from_info(pp_prop(exc, "errorInfo", 9)); /* PDOException */
	if (k) {
		return k;
	}
	zval *st = pp_prop(exc, "sqlstate", 8);                     /* mysqli_sql_exception */
	zval *code = pp_prop(exc, "code", 4);
	long c = code && Z_TYPE_P(code) == IS_LONG ? (long) Z_LVAL_P(code) : 0;
	if (st && Z_TYPE_P(st) == IS_STRING) {
		k = sqlstate_kind(Z_STRVAL_P(st), Z_STRLEN_P(st), c);
	} else if (code && Z_TYPE_P(code) == IS_STRING) {             /* a PDOException's code is its SQLSTATE */
		k = sqlstate_kind(Z_STRVAL_P(code), Z_STRLEN_P(code), 0);
	}
	return k && strcmp(k, "other") ? k : pp_error_kind(exc);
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

/* pgsql reports a failed query by false and a message only: its wording */
static const char *pg_message_kind(zend_object *conn)
{
	zval arg, rv;
	ZVAL_OBJ(&arg, conn);
	if (!pp_call_function("pg_last_error", 1, &arg, &rv)) {
		return "other";
	}
	const char *k = "other";
	if (Z_TYPE(rv) == IS_STRING) {
		const char *m = Z_STRVAL(rv);
		size_t n = Z_STRLEN(rv) < 256 ? Z_STRLEN(rv) : 256;
		k = has(m, n, "constraint") ? "constraint"
			: has(m, n, "deadlock") || has(m, n, "could not serialize") ? "deadlock"
			: has(m, n, "lock timeout") || has(m, n, "could not obtain lock") ? "lock_timeout"
			: has(m, n, "statement timeout") || has(m, n, "canceling statement") ? "timeout"
			: has(m, n, "syntax error") || has(m, n, "does not exist") || has(m, n, "permission denied") ? "syntax_or_access"
			: has(m, n, "invalid input") || has(m, n, "out of range") ? "data"
			: has(m, n, "connection") || has(m, n, "server closed") ? "connection" : "other";
	}
	zval_ptr_dtor(&rv);
	return k;
}

/* a failure reported by the result: the connection's or statement's own error */
static const char *object_kind(zend_object *o)
{
	if (!o) {
		return "other";
	}
	zval rv;
	if (pp_class_is(o->ce, "pgsql\\connection", 16)) {
		return pg_message_kind(o);
	}
	if (pp_class_is(o->ce, "pdo", 3) || pp_class_is(o->ce, "pdostatement", 12)) {
		if (pp_call_method(o, "errorinfo", 0, NULL, &rv)) {
			const char *k = from_info(&rv);
			zval_ptr_dtor(&rv);
			return k ? k : "other";
		}
		return "other";
	}
	if (pp_class_is(o->ce, "mysqli", 6) || pp_class_is(o->ce, "mysqli_stmt", 11)) {
		zval st, no;
#if PHP_VERSION_ID >= 80000
		zval *s = zend_read_property(o->ce, o, "sqlstate", 8, 1, &st);
		zval *n = zend_read_property(o->ce, o, "errno", 5, 1, &no);
#else
		zval obj;
		ZVAL_OBJ(&obj, o);
		zval *s = zend_read_property(o->ce, &obj, "sqlstate", 8, 1, &st);
		zval *n = zend_read_property(o->ce, &obj, "errno", 5, 1, &no);
#endif
		const char *k = s && Z_TYPE_P(s) == IS_STRING
			? sqlstate_kind(Z_STRVAL_P(s), Z_STRLEN_P(s), n && Z_TYPE_P(n) == IS_LONG ? (long) Z_LVAL_P(n) : 0)
			: NULL;
		if (s == &st) {
			zval_ptr_dtor(&st);
		}
		if (n == &no) {
			zval_ptr_dtor(&no);
		}
		if (EG(exception)) {
			zend_clear_exception();
		}
		return k ? k : "other";
	}
	return "other";
}

void pp_sql_end(pp_op *op, zval *retval, uint8_t *status, uint64_t end_ns)
{
	bool ok = *status == PP_OK;
	if (ok && retval && Z_TYPE_P(retval) == IS_FALSE) {
		op->flags |= PP_OPF_FAILED;
	}
	switch (op->kind) {
		case PP_QK_SQL_PREPARE:
		case PP_QK_PG_PREPARE: {
			bool good = ok && retval && Z_TYPE_P(retval) != IS_FALSE && Z_TYPE_P(retval) != IS_NULL;
			uint64_t key = op->kind == PP_QK_PG_PREPARE ? op->aux
				: retval && Z_TYPE_P(retval) == IS_OBJECT ? obj_key(Z_OBJ_P(retval)) : 0;
			pp_stmt *e = good && key ? stmt_entry(key, true) : NULL;
			if (e) {
				e->key = key;
				e->shape = op->q;
			}
			return;
		}
		case PP_QK_TX_BEGIN:
			if (ok && !(op->flags & PP_OPF_FAILED)) {
				pp_cobj *c = pp_cobj_take(op->obj);
				if (c) {
					c->t0 = op->start_ns;
				}
			}
			break;
		case PP_QK_TX_COMMIT:
		case PP_QK_TX_ROLLBACK: {
			pp_cobj *c = pp_cobj_find(op->obj);
			if (c && c->t0) {
				pp_shape t = op->q;
				PP_SET_OP(&t, "transaction", 11);
				PP_SET_RES(&t, op->kind == PP_QK_TX_COMMIT ? "commit" : "rollback",
					op->kind == PP_QK_TX_COMMIT ? 6 : 8);
				uint8_t st = (op->flags & PP_OPF_FAILED) && *status == PP_OK ? PP_EXCEPTION : *status;
				pp_op e;
				memset(&e, 0, offsetof(pp_op, q));
				if (st == PP_EXCEPTION) {
					e.err = EG(exception) ? exception_kind(EG(exception)) : object_kind(op->obj);
				}
				pp_client_emit(&t, op->caller, st, end_ns - c->t0, &e);
				c->t0 = 0;
			}
			break;
		}
		default:
			break;
	}
	if (EG(exception) && *status == PP_EXCEPTION) {
		op->err = exception_kind(EG(exception));
	} else if (op->flags & PP_OPF_FAILED) {
		op->err = object_kind(op->obj);
	}
}

void pp_sql_free(void)
{
	if (PPG(stmts)) {
		pp_lazy_free(PPG(stmts), PP_STMTS * sizeof(pp_stmt));
		PPG(stmts) = NULL;
	}
	if (PPG(fpbuf)) {
		pefree(PPG(fpbuf), 1);
		pefree(PPG(fpseen), 1);
		PPG(fpbuf) = NULL;
		PPG(fpseen) = NULL;
	}
}
