/*
 * Redis operations: phpredis (Redis, RedisCluster) and Predis.
 *
 * operation: the command, lowercased (get, hgetall, setex); resource: the
 * database number. Never a key or a value. The database is the one selected
 * on the connection: 0 after a connect, the number after select(), Predis's
 * "database" parameter until a select. A read command (get, hget, getex,
 * getdel, hgetall) that finds nothing is a miss: hits are its other calls.
 */
#include "pp_client.h"

#include <stdio.h>
#include <string.h>

/* phpredis methods that never reach the server: not operations */
static const char *redis_local[] = {
	"__construct", "__destruct", "close", "auth", "setoption", "getoption", "isconnected", "gethost",
	"getport", "getdbnum", "gettimeout", "getreadtimeout", "getpersistentid", "getauth", "getlasterror",
	"clearlasterror", "getmode", "_prefix", "_serialize", "_unserialize", "_pack", "_unpack", "_compress",
	"_uncompress", "_masters", "_redir", "getsocket", "multi", "pipeline", "discard", "watch", "unwatch",
	"cleartransferredbytes", "gettransferredbytes", "_digest",
};

/* read commands whose empty answer means "not there": a cache's miss */
static const char *miss_cmds[] = {"get", "hget", "getex", "getdel", "hgetall"};

static bool in(const char *const *list, size_t n, const char *s, size_t len)
{
	for (size_t i = 0; i < n; i++) {
		if (strlen(list[i]) == len && !strncasecmp(list[i], s, len)) {
			return true;
		}
	}
	return false;
}

static bool is(const char *name, size_t len, const char *want)
{
	return strlen(want) == len && !strncasecmp(name, want, len);
}

uint8_t pp_redis_kind(const char *name, size_t len, bool user, uint8_t *type)
{
	if (user) {
		*type = PP_CT_PREDIS;
		if (is(name, len, "Predis\\Client::__call")) {
			return PP_QK_PREDIS;
		}
		if (is(name, len, "Predis\\Pipeline\\Pipeline::execute") || is(name, len, "Predis\\Transaction\\MultiExec::execute")) {
			return PP_QK_PREDIS_PIPE;
		}
		return 0;
	}
	size_t pl = len >= 7 && !strncasecmp(name, "Redis::", 7) ? 7
		: len >= 14 && !strncasecmp(name, "RedisCluster::", 14) ? 14 : 0;
	if (!pl) {
		return 0;
	}
	*type = PP_CT_REDIS;
	const char *m = name + pl;
	size_t ml = len - pl;
	if (in((const char *const[]) {"connect", "pconnect", "open", "popen"}, 4, m, ml)) {
		return pl == 7 ? PP_QK_REDIS_CONNECT : 0;
	}
	if (ml == 6 && !strncasecmp(m, "select", 6)) {
		return PP_QK_REDIS_SELECT;
	}
	return in(redis_local, sizeof(redis_local) / sizeof(redis_local[0]), m, ml) ? 0 : PP_QK_REDIS;
}

static void set_db(pp_shape *q, int32_t db)
{
	char b[12];
	int n = snprintf(b, sizeof(b), "%d", db < 0 ? 0 : (int) db);
	PP_SET_RES(q, b, (size_t) n);
}

static void set_cmd(pp_op *op, const char *s, size_t n)
{
	if (n >= PP_OP_LEN) {
		s = "other";
		n = 5;
	}
	PP_SET_OP(&op->q, s, n);
	pp_op_lower(op->q.op, op->q.oplen);
	if (in(miss_cmds, sizeof(miss_cmds) / sizeof(miss_cmds[0]), op->q.op, op->q.oplen)) {
		op->flags |= PP_OPF_MISS;
	}
}

/* Predis: host:port (or the socket's path) and the database, from the
 * client's connection's parameters, read once per client */
static pp_cobj *predis_client(zend_object *client)
{
	pp_cobj *c = pp_cobj_take(client);
	if (!c || c->known) {
		return c;
	}
	c->known = 1;
	zval *conn = pp_prop(client, "connection", 10);
	zval *pz = conn && Z_TYPE_P(conn) == IS_OBJECT ? pp_prop(Z_OBJ_P(conn), "parameters", 10) : NULL;
	zval *params = pz && Z_TYPE_P(pz) == IS_OBJECT ? pp_prop(Z_OBJ_P(pz), "parameters", 10) : NULL;
	if (!params || Z_TYPE_P(params) != IS_ARRAY) {
		return c; /* a cluster or replication connection: no one target */
	}
	zval *scheme = zend_hash_str_find(Z_ARRVAL_P(params), "scheme", 6);
	zval *host = zend_hash_str_find(Z_ARRVAL_P(params), "host", 4);
	zval *port = zend_hash_str_find(Z_ARRVAL_P(params), "port", 4);
	zval *path = zend_hash_str_find(Z_ARRVAL_P(params), "path", 4);
	zval *db = zend_hash_str_find(Z_ARRVAL_P(params), "database", 8);
	char b[PP_TGT_LEN];
	int n = 0;
	if (scheme && Z_TYPE_P(scheme) == IS_STRING && !strcmp(Z_STRVAL_P(scheme), "unix") && path
			&& Z_TYPE_P(path) == IS_STRING) {
		n = snprintf(b, sizeof(b), "unix:%s", Z_STRVAL_P(path));
	} else if (host && Z_TYPE_P(host) == IS_STRING) {
		n = snprintf(b, sizeof(b), "%s:%ld", Z_STRVAL_P(host),
			port ? (long) zval_get_long(port) : 6379L);
	}
	if (n > 0) {
		pp_op_set(c->target, &c->tlen, PP_TGT_LEN, b, (size_t) n < sizeof(b) ? (size_t) n : sizeof(b) - 1);
	}
	if (db && c->db < 0) {
		c->db = (int32_t) zval_get_long(db);
	}
	return c;
}

void pp_redis_begin(pp_op *op, zend_execute_data *ex)
{
	switch (op->kind) {
		case PP_QK_REDIS_CONNECT:
			op->flags |= PP_OPF_SKIP;
			op->obj = pp_this(ex);
			return;
		case PP_QK_REDIS:
		case PP_QK_REDIS_SELECT: {
			op->q.type = PP_CT_REDIS;
			op->obj = pp_this(ex);
			op->q.tslot = pp_conn_target_of(op->obj);
			const zend_string *fn = ex->func->common.function_name;
			set_cmd(op, ZSTR_VAL(fn), ZSTR_LEN(fn));
			pp_cobj *c = pp_cobj_find(op->obj);
			bool cluster = op->obj && pp_class_is(op->obj->ce, "rediscluster", 12); /* database 0 only */
			set_db(&op->q, c && !cluster ? c->db : 0);
			if (op->kind == PP_QK_REDIS_SELECT) { /* the database it selects */
				zval *d = pp_arg(ex, 1);
				op->aux = d ? (uint64_t) zval_get_long(d) : 0;
				set_db(&op->q, (int32_t) op->aux);
			}
			return;
		}
		case PP_QK_PREDIS: {
			op->q.type = PP_CT_PREDIS;
			op->obj = pp_this(ex);
			zval *cmd = pp_arg(ex, 1);
			if (cmd && Z_TYPE_P(cmd) == IS_STRING) {
				set_cmd(op, Z_STRVAL_P(cmd), Z_STRLEN_P(cmd));
			} else {
				set_cmd(op, "other", 5);
			}
			pp_cobj *c = predis_client(op->obj);
			if (c) {
				PP_SET_TGT(&op->q, c->target, c->tlen);
			}
			set_db(&op->q, c ? c->db : 0);
			if (op->q.oplen == 6 && !memcmp(op->q.op, "select", 6)) {
				zval *args = pp_arg(ex, 2);
				zval *d = args && Z_TYPE_P(args) == IS_ARRAY ? zend_hash_index_find(Z_ARRVAL_P(args), 0) : NULL;
				op->aux = d ? (uint64_t) zval_get_long(d) : 0;
				op->flags |= PP_OPF_MARK; /* the end applies it */
				set_db(&op->q, (int32_t) op->aux);
			}
			return;
		}
		case PP_QK_PREDIS_PIPE: {
			op->q.type = PP_CT_PREDIS;
			op->obj = pp_this(ex);
			const char *cn = op->obj ? ZSTR_VAL(op->obj->ce->name) : "";
			bool multi = strstr(cn, "MultiExec") != NULL;
			PP_SET_OP(&op->q, multi ? "exec" : "pipeline", multi ? 4 : 8);
			zval *cl = op->obj ? pp_prop(op->obj, "client", 6) : NULL;
			pp_cobj *c = cl && Z_TYPE_P(cl) == IS_OBJECT ? predis_client(Z_OBJ_P(cl)) : NULL;
			if (c) {
				PP_SET_TGT(&op->q, c->target, c->tlen);
			}
			set_db(&op->q, c ? c->db : 0);
			return;
		}
	}
}

static bool empty_result(const zval *rv)
{
	return !rv || Z_TYPE_P(rv) == IS_FALSE || Z_TYPE_P(rv) == IS_NULL
		|| (Z_TYPE_P(rv) == IS_ARRAY && zend_hash_num_elements(Z_ARRVAL_P(rv)) == 0);
}

void pp_redis_end(pp_op *op, zval *retval, uint8_t *status, uint64_t end_ns)
{
	(void) end_ns;
	bool ok = *status == PP_OK;
	switch (op->kind) {
		case PP_QK_REDIS_CONNECT:
			if (ok && retval && Z_TYPE_P(retval) == IS_TRUE) {
				pp_cobj *c = pp_cobj_take(op->obj);
				if (c) {
					c->db = 0;
				}
			}
			return;
		case PP_QK_REDIS_SELECT:
			if (ok && retval && Z_TYPE_P(retval) == IS_TRUE) {
				pp_cobj *c = pp_cobj_take(op->obj);
				if (c) {
					c->db = (int32_t) op->aux;
				}
			}
			break;
		case PP_QK_PREDIS:
			if ((op->flags & PP_OPF_MARK) && ok && op->obj) {
				pp_cobj *c = pp_cobj_find(op->obj);
				if (c) {
					c->db = (int32_t) op->aux;
				}
			}
			break;
		default:
			break;
	}
	/* a read that found nothing; in a phpredis pipeline or transaction the
	 * call returns the client, not an answer: never a miss */
	if ((op->flags & PP_OPF_MISS) && ok && (!retval || Z_TYPE_P(retval) != IS_OBJECT) && empty_result(retval)) {
		op->misses = retval ? 1 : 0;
	}
}
