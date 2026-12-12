/*
 * Client operations (php_prometheus.queries): what pp_client.c, pp_query.c,
 * pp_redis.c and pp_queue.c share. Not seen by the listener.
 *
 * An operation is one call of a client's API that talks to a server: a query,
 * a Redis command, a publish, a consume. Its shape names its series: client
 * type, target, operation, resource (a table, a Redis database, a queue or
 * exchange, a topic) and, with query_fingerprint, the statement's query_id.
 * Never a value, a key or a message.
 */
#ifndef PP_CLIENT_H
#define PP_CLIENT_H

#include "pp.h"

#define PP_OP_LEN   24
#define PP_RES_LEN  64
#define PP_TGT_LEN  64

#define PP_QID_NONE  0 /* no fingerprint: query_id="" */
#define PP_QID_OTHER 1 /* the statement store was full: query_id="other" */

typedef struct {
	uint8_t  type;           /* PP_CT_* */
	uint8_t  oplen, rlen, tlen;
	uint32_t tslot;          /* a connection slot naming the target, or PP_NO_SLOT: target[] */
	uint64_t qid;            /* query_fingerprint: the statement's query_id */
	char     op[PP_OP_LEN];
	char     res[PP_RES_LEN];
	char     target[PP_TGT_LEN];
} pp_shape;

/* One operation in progress, from its call's begin to its end. */
typedef struct pp_op {
	const zend_execute_data *ex;     /* matched at the end by pointer only: never read there */
	const zend_function *caller;     /* the nearest observed function below, or NULL */
	zend_object *obj;                /* the object the operation is about; read at the end only if alive */
	zend_object *obj2;               /* a second one: a message, a configuration */
	uint32_t handle, handle2;
	uint8_t  kind;                   /* PP_QK_* */
	uint8_t  flags;                  /* PP_OPF_* */
	const char *err;                 /* set by the end: the error's kind, for php_client_errors_total */
	uint64_t start_ns;
	uint64_t aux;                    /* kind-specific: a database number, a delivery tag, ... */
	uint64_t msgs, bytes, misses, redeliv;
	pp_shape q;
} pp_op;

#define PP_OPF_SKIP    1u  /* not an operation of its own (a prepare, a constructor): nothing counted */
#define PP_OPF_UNTIMED 2u  /* counted without a duration: a call that blocks for as long as it consumes */
#define PP_OPF_MISS    4u  /* a read command: an empty result is a miss */
#define PP_OPF_FAILED  8u  /* set by the end: the call reported a failure through its result */
#define PP_OPF_MARK    16u /* the kind's own mark: a Predis select, a get that acks itself */

/*
 * Kinds, by client. A kind's begin reads the call's arguments into the
 * operation (the arguments of a user function are gone by its end on the
 * execute backend); its end reads only the result and objects still alive.
 */
enum {
	PP_QK_NONE = 0,
	/* SQL (pp_query.c) */
	PP_QK_SQL_QUERY,      /* (sql) on $this, or (link, sql) */
	PP_QK_SQL_PREPARE,    /* remembers the statement's shape; returns it */
	PP_QK_SQL_EXECUTE,    /* a prepared statement: $this or (stmt) */
	PP_QK_PG_QUERY,       /* pg_query, pg_query_params: ([conn,] sql, ...) */
	PP_QK_PG_PREPARE,     /* pg_prepare([conn,] name, sql) */
	PP_QK_PG_EXECUTE,     /* pg_execute([conn,] name, params) */
	PP_QK_TX_BEGIN,       /* beginTransaction, begin_transaction */
	PP_QK_TX_COMMIT,
	PP_QK_TX_ROLLBACK,
	/* Redis (pp_redis.c) */
	PP_QK_REDIS,          /* a phpredis command: the method's name */
	PP_QK_REDIS_SELECT,
	PP_QK_REDIS_CONNECT,  /* connect, pconnect, ...: the database is 0 again */
	PP_QK_PREDIS,         /* Predis\Client::__call(command, arguments) */
	PP_QK_PREDIS_PIPE,    /* Predis pipelines and transactions */
	/* queues (pp_queue.c) */
	PP_QK_AMQP_PUBLISH,
	PP_QK_AMQP_GET,
	PP_QK_AMQP_ACK,       /* ack, nack, reject: the operation is the method */
	PP_QK_AMQP_CONSUME,
	PP_QK_AMQP_OTHER,     /* declare, bind, purge, ...: on $this's queue or exchange */
	PP_QK_AL_PUBLISH,     /* php-amqplib: basic_publish, batch_basic_publish */
	PP_QK_AL_BATCH,       /* publish_batch */
	PP_QK_AL_GET,
	PP_QK_AL_ACK,
	PP_QK_AL_CONSUME,
	PP_QK_AL_DELIVER,     /* basic_deliver: one consumed message and its callback */
	PP_QK_AL_OTHER,       /* queue_declare, exchange_declare, ...: (name, ...) */
	PP_QK_RK_PRODUCE,
	PP_QK_RK_FLUSH,
	PP_QK_RK_CONSUME,     /* KafkaConsumer::consume, ConsumerTopic::consume, Queue::consume */
	PP_QK_RK_COMMIT,
	PP_QK_RK_CLIENT,      /* new Producer($conf), KafkaConsumer, Consumer: their brokers */
	PP_QK_RK_BROKERS,     /* addBrokers() */
	PP_QK_RK_TOPIC,       /* newTopic(): the topic's name and brokers */
	PP_QK_END
};

/* ---- the engine (pp_client.c) ---- */

void        pp_op_set(char *dst, uint8_t *len, size_t cap, const char *s, size_t n);
#define PP_SET_OP(q, s, n)  pp_op_set((q)->op, &(q)->oplen, PP_OP_LEN, (s), (n))
#define PP_SET_RES(q, s, n) pp_op_set((q)->res, &(q)->rlen, PP_RES_LEN, (s), (n))
#define PP_SET_TGT(q, s, n) pp_op_set((q)->target, &(q)->tlen, PP_TGT_LEN, (s), (n))
void        pp_op_lower(char *s, size_t n);

/* another operation, besides the one in progress: a transaction's span, a
 * message's handling */
void        pp_client_emit(const pp_shape *q, const zend_function *caller, uint8_t status, uint64_t ns,
                           const pp_op *counts);
bool        pp_obj_alive(const zend_object *o, uint32_t handle);
zval       *pp_prop(zend_object *o, const char *name, size_t len); /* a declared property, any visibility, or NULL */
zval       *pp_prop2(zend_object *o, const char *a, const char *b); /* the first of two names that exists */
bool        pp_call_method(zend_object *o, const char *lcname, uint32_t argc, zval *argv, zval *ret);
bool        pp_call_function(const char *name, uint32_t argc, zval *argv, zval *ret);
zend_object *pp_this(zend_execute_data *ex);
zend_object *pp_arg_obj(zend_execute_data *ex, uint32_t n);
const char *pp_error_kind(zend_object *exc);  /* a bounded name for an exception, by class and message */
bool        pp_class_is(const zend_class_entry *ce, const char *lcname, size_t len);

/*
 * Per-thread state of a client object (a Redis connection, a Kafka consumer,
 * a topic): direct-mapped by the object's handle, made at first use. An entry
 * belongs to an object while the object lives; a newer object with the same
 * handle resets it.
 */
typedef struct pp_cobj {
	const zend_object *obj;
	uint32_t handle;
	const zend_class_entry *ce;
	int32_t  db;            /* Redis: the selected database, -1 when unknown */
	uint8_t  tlen, rlen;
	uint8_t  known;         /* the target was read */
	uint64_t t0;            /* a transaction's begin; Kafka: the last consumed message's arrival */
	char     target[PP_TGT_LEN];
	char     res[PP_RES_LEN];
} pp_cobj;

pp_cobj    *pp_cobj_find(const zend_object *o);   /* the object's entry, or NULL */
pp_cobj    *pp_cobj_take(const zend_object *o);   /* ... made (or reset) when missing; NULL without memory */

/* ---- clients ---- */

uint8_t pp_sql_kind(const char *name, size_t len, bool user, uint8_t *type);
void    pp_sql_begin(pp_op *op, zend_execute_data *ex);
void    pp_sql_end(pp_op *op, zval *retval, uint8_t *status, uint64_t end_ns);
void    pp_sql_free(void);

uint8_t pp_redis_kind(const char *name, size_t len, bool user, uint8_t *type);
void    pp_redis_begin(pp_op *op, zend_execute_data *ex);
void    pp_redis_end(pp_op *op, zval *retval, uint8_t *status, uint64_t end_ns);

uint8_t pp_queue_kind(const char *name, size_t len, bool user, uint8_t *type);
void    pp_queue_begin(pp_op *op, zend_execute_data *ex);
void    pp_queue_end(pp_op *op, zval *retval, uint8_t *status, uint64_t end_ns);
void    pp_queue_free(void);

#endif
