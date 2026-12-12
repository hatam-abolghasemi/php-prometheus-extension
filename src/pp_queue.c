/*
 * Queue operations: RabbitMQ through the amqp extension or php-amqplib, and
 * Kafka through the rdkafka extension.
 *
 * operation: publish, get, ack, nack, reject, consume, declare, bind, ... for
 * RabbitMQ; produce, flush, consume, commit for Kafka. resource: the queue,
 * the exchange (or the routing key, for the default exchange, where it names
 * the queue), the topic. Never a message, a key or a routing key otherwise.
 *
 * What a message costs to handle is an operation of its own, "handle":
 *  - a message taken with get, from the get's end to its ack, nack or reject;
 *  - a message php-amqplib delivers to a consumer, its callback's time;
 *  - a Kafka message, from the consume that returned it to the consumer's
 *    next consume.
 * Messages and their bytes count where they arrive (get, handle, consume) and
 * where they leave (publish, produce); a redelivered RabbitMQ message counts
 * as a redelivery too.
 */
#include "pp_client.h"

#include <stdio.h>
#include <string.h>

#define PP_PENDING 64   /* messages taken with get and not yet acked, per thread */
#define PP_CTAGS   16   /* php-amqplib consumer tags and their queues, per thread */

typedef struct {
	const zend_object *obj;   /* the queue (amqp) or the channel (php-amqplib) */
	uint32_t handle;
	uint64_t tag;
	uint64_t t0;              /* the get's end */
	pp_shape q;               /* the handle operation's shape */
} pp_pend;

typedef struct pp_pending {
	pp_pend  p[PP_PENDING];
	struct { uint64_t h; uint8_t rlen; char res[PP_RES_LEN]; } ctag[PP_CTAGS];
} pp_pending;

#define AMQP_AUTOACK  128 /* the amqp extension's flag: the server acks at delivery */
#define AMQP_MULTIPLE 4096

static const struct { const char *name; uint8_t kind; uint8_t type; } queue_fns[] = {
	{"AMQPExchange::publish", PP_QK_AMQP_PUBLISH, PP_CT_AMQP},
	{"AMQPQueue::get", PP_QK_AMQP_GET, PP_CT_AMQP},
	{"AMQPQueue::ack", PP_QK_AMQP_ACK, PP_CT_AMQP},
	{"AMQPQueue::nack", PP_QK_AMQP_ACK, PP_CT_AMQP},
	{"AMQPQueue::reject", PP_QK_AMQP_ACK, PP_CT_AMQP},
	{"AMQPQueue::consume", PP_QK_AMQP_CONSUME, PP_CT_AMQP},
	{"AMQPQueue::declareQueue", PP_QK_AMQP_OTHER, PP_CT_AMQP},
	{"AMQPQueue::declare", PP_QK_AMQP_OTHER, PP_CT_AMQP},
	{"AMQPQueue::bind", PP_QK_AMQP_OTHER, PP_CT_AMQP},
	{"AMQPQueue::unbind", PP_QK_AMQP_OTHER, PP_CT_AMQP},
	{"AMQPQueue::purge", PP_QK_AMQP_OTHER, PP_CT_AMQP},
	{"AMQPQueue::delete", PP_QK_AMQP_OTHER, PP_CT_AMQP},
	{"AMQPQueue::cancel", PP_QK_AMQP_OTHER, PP_CT_AMQP},
	{"AMQPExchange::declareExchange", PP_QK_AMQP_OTHER, PP_CT_AMQP},
	{"AMQPExchange::declare", PP_QK_AMQP_OTHER, PP_CT_AMQP},
	{"AMQPExchange::bind", PP_QK_AMQP_OTHER, PP_CT_AMQP},
	{"AMQPExchange::unbind", PP_QK_AMQP_OTHER, PP_CT_AMQP},
	{"AMQPExchange::delete", PP_QK_AMQP_OTHER, PP_CT_AMQP},
	{"RdKafka\\ProducerTopic::produce", PP_QK_RK_PRODUCE, PP_CT_RDKAFKA},
	{"RdKafka\\ProducerTopic::producev", PP_QK_RK_PRODUCE, PP_CT_RDKAFKA},
	{"RdKafka::flush", PP_QK_RK_FLUSH, PP_CT_RDKAFKA},
	{"RdKafka\\KafkaConsumer::consume", PP_QK_RK_CONSUME, PP_CT_RDKAFKA},
	{"RdKafka\\ConsumerTopic::consume", PP_QK_RK_CONSUME, PP_CT_RDKAFKA},
	{"RdKafka\\ConsumerTopic::consumeBatch", PP_QK_RK_CONSUME, PP_CT_RDKAFKA},
	{"RdKafka\\Queue::consume", PP_QK_RK_CONSUME, PP_CT_RDKAFKA},
	{"RdKafka\\KafkaConsumer::commit", PP_QK_RK_COMMIT, PP_CT_RDKAFKA},
	{"RdKafka\\KafkaConsumer::commitAsync", PP_QK_RK_COMMIT, PP_CT_RDKAFKA},
	{"RdKafka\\Producer::__construct", PP_QK_RK_CLIENT, PP_CT_RDKAFKA},
	{"RdKafka\\Consumer::__construct", PP_QK_RK_CLIENT, PP_CT_RDKAFKA},
	{"RdKafka\\KafkaConsumer::__construct", PP_QK_RK_CLIENT, PP_CT_RDKAFKA},
	{"RdKafka::addBrokers", PP_QK_RK_BROKERS, PP_CT_RDKAFKA},
	{"RdKafka::newTopic", PP_QK_RK_TOPIC, PP_CT_RDKAFKA},
	{"RdKafka\\KafkaConsumer::newTopic", PP_QK_RK_TOPIC, PP_CT_RDKAFKA},
};

/* php-amqplib: methods of PhpAmqpLib\Channel\AMQPChannel */
static const struct { const char *name; uint8_t kind; } amqplib_fns[] = {
	{"basic_publish", PP_QK_AL_PUBLISH},
	{"batch_basic_publish", PP_QK_AL_PUBLISH},
	{"publish_batch", PP_QK_AL_BATCH},
	{"basic_get", PP_QK_AL_GET},
	{"basic_ack", PP_QK_AL_ACK},
	{"basic_nack", PP_QK_AL_ACK},
	{"basic_reject", PP_QK_AL_ACK},
	{"basic_consume", PP_QK_AL_CONSUME},
	{"basic_deliver", PP_QK_AL_DELIVER},
	{"queue_declare", PP_QK_AL_OTHER},
	{"exchange_declare", PP_QK_AL_OTHER},
	{"queue_bind", PP_QK_AL_OTHER},
	{"queue_unbind", PP_QK_AL_OTHER},
	{"queue_purge", PP_QK_AL_OTHER},
	{"queue_delete", PP_QK_AL_OTHER},
	{"exchange_delete", PP_QK_AL_OTHER},
};

#define AL_CHANNEL "PhpAmqpLib\\Channel\\AMQPChannel::"

uint8_t pp_queue_kind(const char *name, size_t len, bool user, uint8_t *type)
{
	if (user) {
		size_t pl = sizeof(AL_CHANNEL) - 1;
		if (len <= pl || strncasecmp(name, AL_CHANNEL, pl)) {
			return 0;
		}
		for (size_t i = 0; i < sizeof(amqplib_fns) / sizeof(amqplib_fns[0]); i++) {
			if (strlen(amqplib_fns[i].name) == len - pl && !strncasecmp(amqplib_fns[i].name, name + pl, len - pl)) {
				*type = PP_CT_AMQPLIB;
				return amqplib_fns[i].kind;
			}
		}
		return 0;
	}
	for (size_t i = 0; i < sizeof(queue_fns) / sizeof(queue_fns[0]); i++) {
		if (strlen(queue_fns[i].name) == len && !strncasecmp(queue_fns[i].name, name, len)) {
			*type = queue_fns[i].type;
			return queue_fns[i].kind;
		}
	}
	return 0;
}

/* ---- helpers ---- */

static const char *str_of(zval *z, size_t *len)
{
	if (z && Z_TYPE_P(z) == IS_STRING) {
		*len = Z_STRLEN_P(z);
		return Z_STRVAL_P(z);
	}
	*len = 0;
	return "";
}

static void set_res_zv(pp_shape *q, zval *z)
{
	size_t n;
	const char *s = str_of(z, &n);
	PP_SET_RES(q, s, n);
}

/* the method's name, lowercased, as the operation; declareQueue -> declare */
static void op_from_method(pp_op *op, zend_execute_data *ex, const char *strip_prefix)
{
	const zend_string *fn = ex->func->common.function_name;
	const char *m = ZSTR_VAL(fn);
	size_t n = ZSTR_LEN(fn);
	if (n >= 7 && !strncasecmp(m, "declare", 7)) {
		n = 7;
	} else if (n >= 6 && !strncasecmp(m, "basic_", 6)) {
		m += 6;
		n -= 6;
	} else if (strip_prefix) { /* queue_declare -> declare, exchange_delete -> delete */
		const char *u = memchr(m, '_', n);
		if (u) {
			n -= (size_t) (u + 1 - m);
			m = u + 1;
		}
	}
	PP_SET_OP(&op->q, m, n);
	pp_op_lower(op->q.op, op->q.oplen);
}

static pp_pending *pending(bool take)
{
	if (!PPG(pending) && take) {
		PPG(pending) = pp_lazy_alloc(sizeof(pp_pending));
	}
	return PPG(pending);
}

static void pend_add(const zend_object *obj, uint64_t tag, uint64_t t0, const pp_shape *q)
{
	pp_pending *s = pending(true);
	if (!s || !obj) {
		return;
	}
	pp_pend *e = &s->p[pp_mix((uint64_t) (uintptr_t) obj ^ (tag * 31)) % PP_PENDING];
	e->obj = obj;
	e->handle = obj->handle;
	e->tag = tag;
	e->t0 = t0;
	e->q = *q;
	PP_SET_OP(&e->q, "handle", 6);
}

static pp_pend *pend_find(const zend_object *obj, uint64_t tag)
{
	pp_pending *s = pending(false);
	if (!s || !obj) {
		return NULL;
	}
	pp_pend *e = &s->p[pp_mix((uint64_t) (uintptr_t) obj ^ (tag * 31)) % PP_PENDING];
	return e->obj == obj && e->handle == obj->handle && e->tag == tag && e->t0 ? e : NULL;
}

/* the ack's end: each message it settles has been handled */
static void pend_settle(const pp_op *op, uint64_t tag, bool multiple, uint64_t end_ns)
{
	pp_pending *s = pending(false);
	if (!s || !op->obj) {
		return;
	}
	for (uint32_t k = 0; k < PP_PENDING; k++) {
		pp_pend *e = &s->p[k];
		if (e->t0 && e->obj == op->obj && e->handle == op->obj->handle && (multiple ? e->tag <= tag : e->tag == tag)) {
			pp_op c;
			memset(&c, 0, offsetof(pp_op, q));
			pp_client_emit(&e->q, op->caller, PP_OK, end_ns > e->t0 ? end_ns - e->t0 : 0, &c);
			e->t0 = 0;
			if (!multiple) {
				return;
			}
		}
	}
}

static void ctag_put(zval *tag, const pp_shape *q)
{
	pp_pending *s = pending(true);
	if (!s || !tag || Z_TYPE_P(tag) != IS_STRING) {
		return;
	}
	uint64_t h = pp_fnv1a(Z_STRVAL_P(tag), Z_STRLEN_P(tag)) | 1;
	uint32_t i = (uint32_t) (h % PP_CTAGS);
	s->ctag[i].h = h;
	memcpy(s->ctag[i].res, q->res, q->rlen);
	s->ctag[i].rlen = q->rlen;
}

static bool ctag_get(zval *tag, pp_shape *q)
{
	pp_pending *s = pending(false);
	if (!s || !tag || Z_TYPE_P(tag) != IS_STRING) {
		return false;
	}
	uint64_t h = pp_fnv1a(Z_STRVAL_P(tag), Z_STRLEN_P(tag)) | 1;
	uint32_t i = (uint32_t) (h % PP_CTAGS);
	if (s->ctag[i].h != h) {
		return false;
	}
	PP_SET_RES(q, s->ctag[i].res, s->ctag[i].rlen);
	return true;
}

/* ---- the amqp extension ---- */

/* the queue's or exchange's name, and its connection's target */
static void amqp_of(pp_op *op, zend_object *o)
{
	op->q.type = PP_CT_AMQP;
	op->obj = o;
	if (!o) {
		return;
	}
	set_res_zv(&op->q, pp_prop(o, "name", 4));
	zval *conn = pp_prop(o, "connection", 10);
	op->q.tslot = conn && Z_TYPE_P(conn) == IS_OBJECT ? pp_conn_target_of(Z_OBJ_P(conn)) : PP_NO_SLOT;
}

/* an envelope or a php-amqplib message: its delivery tag, size and redelivery */
static void message_of(pp_op *op, zend_object *m, uint64_t *tag)
{
	zval *body = pp_prop(m, "body", 4);
	zval *t = pp_prop2(m, "deliveryTag", "delivery_tag");
	zval *r = pp_prop2(m, "isRedelivery", "is_redelivery");
	if (!r) {
		r = pp_prop(m, "redelivered", 11);
	}
	op->msgs = 1;
	op->bytes = body && Z_TYPE_P(body) == IS_STRING ? Z_STRLEN_P(body) : 0;
	op->redeliv = r && zend_is_true(r) ? 1 : 0;
	*tag = t ? (uint64_t) zval_get_long(t) : 0;
	if (!t) { /* php-amqplib 2: only in delivery_info */
		zval *di = pp_prop(m, "delivery_info", 13);
		zval *dt = di && Z_TYPE_P(di) == IS_ARRAY ? zend_hash_str_find(Z_ARRVAL_P(di), "delivery_tag", 12) : NULL;
		zval *rd = di && Z_TYPE_P(di) == IS_ARRAY ? zend_hash_str_find(Z_ARRVAL_P(di), "redelivered", 11) : NULL;
		*tag = dt ? (uint64_t) zval_get_long(dt) : 0;
		op->redeliv = rd && zend_is_true(rd) ? 1 : 0;
	}
}

/* ---- php-amqplib ---- */

/* the channel's connection's host:port, read once per channel */
static void amqplib_of(pp_op *op, zend_object *channel)
{
	op->q.type = PP_CT_AMQPLIB;
	op->obj = channel;
	pp_cobj *c = pp_cobj_take(channel);
	if (!c) {
		return;
	}
	if (!c->known) {
		c->known = 1;
		zval *conn = pp_prop(channel, "connection", 10);
		zval *io = conn && Z_TYPE_P(conn) == IS_OBJECT ? pp_prop(Z_OBJ_P(conn), "io", 2) : NULL;
		zval *host = io && Z_TYPE_P(io) == IS_OBJECT ? pp_prop(Z_OBJ_P(io), "host", 4) : NULL;
		zval *port = io && Z_TYPE_P(io) == IS_OBJECT ? pp_prop(Z_OBJ_P(io), "port", 4) : NULL;
		if (host && Z_TYPE_P(host) == IS_STRING) {
			char b[PP_TGT_LEN];
			int n = snprintf(b, sizeof(b), "%s:%ld", Z_STRVAL_P(host), port ? (long) zval_get_long(port) : 5672L);
			pp_op_set(c->target, &c->tlen, PP_TGT_LEN, b, (size_t) n < sizeof(b) ? (size_t) n : sizeof(b) - 1);
		}
	}
	PP_SET_TGT(&op->q, c->target, c->tlen);
}

/* exchange, or the routing key for the default exchange: the queue it names */
static void publish_res(pp_op *op, zval *exchange, zval *key)
{
	size_t n;
	str_of(exchange, &n);
	set_res_zv(&op->q, n ? exchange : key);
}

/* a php-amqplib message delivered to a callback that is still running on this channel */
static zend_object *delivering(const zend_object *channel)
{
	for (uint32_t k = PPG(nops); k > 0; k--) {
		const pp_op *o = &PPG(ops)[k - 1];
		if (o->kind == PP_QK_AL_DELIVER && o->obj == channel && o->obj2 && pp_obj_alive(o->obj2, o->handle2)) {
			return o->obj2;
		}
	}
	return NULL;
}

/* ---- rdkafka ---- */

static const char *kafka_kind(long code)
{
	switch (code) {
		case -185: return "timeout";
		case -195: case -187: return "connection";
		case -184: return "queue_full";
	}
	return "other";
}

/* the first broker of a list: "PLAINTEXT://kafka-1:9092,kafka-2:9092" -> kafka-1:9092 */
static void first_broker(char *dst, uint8_t *len, const char *s, size_t n)
{
	const char *c = memchr(s, ',', n);
	if (c) {
		n = (size_t) (c - s);
	}
	for (size_t i = 0; i + 2 < n; i++) {
		if (s[i] == ':' && s[i + 1] == '/' && s[i + 2] == '/') {
			s += i + 3;
			n -= i + 3;
			break;
		}
	}
	while (n && (*s == ' ')) {
		s++;
		n--;
	}
	pp_op_set(dst, len, PP_TGT_LEN, s, n);
}

static void kafka_of(pp_op *op, zend_object *o)
{
	op->q.type = PP_CT_RDKAFKA;
	op->obj = o;
	pp_cobj *c = pp_cobj_find(o);
	if (c) {
		PP_SET_TGT(&op->q, c->target, c->tlen);
	}
}

/* a Message: its size and topic when it carries one; its error otherwise */
static void kafka_message(pp_op *op, zend_object *m, pp_shape *last)
{
	zval *err = pp_prop(m, "err", 3);
	long e = err ? (long) zval_get_long(err) : 0;
	if (e == 0) {
		zval *len = pp_prop(m, "len", 3);
		zval *payload = pp_prop(m, "payload", 7);
		op->msgs++;
		op->bytes += len && Z_TYPE_P(len) == IS_LONG ? (uint64_t) Z_LVAL_P(len)
			: payload && Z_TYPE_P(payload) == IS_STRING ? Z_STRLEN_P(payload) : 0;
		if (!op->q.rlen) {
			set_res_zv(&op->q, pp_prop(m, "topic_name", 10));
		}
		*last = op->q;
	} else if (e != -185 && e != -191) { /* a timeout or the partition's end: nothing to consume */
		op->flags |= PP_OPF_FAILED;
		op->err = kafka_kind(e);
	}
}

/* ---- begin ---- */

void pp_queue_begin(pp_op *op, zend_execute_data *ex)
{
	switch (op->kind) {
		case PP_QK_AMQP_PUBLISH: {
			amqp_of(op, pp_this(ex));
			if (!op->q.rlen) {
				set_res_zv(&op->q, pp_arg(ex, 2));
			}
			PP_SET_OP(&op->q, "publish", 7);
			zval *body = pp_arg(ex, 1);
			op->msgs = 1;
			op->bytes = body && Z_TYPE_P(body) == IS_STRING ? Z_STRLEN_P(body) : 0;
			return;
		}
		case PP_QK_AMQP_GET: {
			amqp_of(op, pp_this(ex));
			PP_SET_OP(&op->q, "get", 3);
			zval *fl = pp_arg(ex, 1);
			if (fl && (zval_get_long(fl) & AMQP_AUTOACK)) {
				op->flags |= PP_OPF_MARK; /* acked at delivery: no handling to measure */
			}
			return;
		}
		case PP_QK_AMQP_ACK: {
			amqp_of(op, pp_this(ex));
			op_from_method(op, ex, NULL);
			zval *tag = pp_arg(ex, 1), *fl = pp_arg(ex, 2);
			op->aux = tag ? (uint64_t) zval_get_long(tag) : 0;
			if (fl && (zval_get_long(fl) & AMQP_MULTIPLE)) {
				op->flags |= PP_OPF_MARK;
			}
			return;
		}
		case PP_QK_AMQP_CONSUME:
			amqp_of(op, pp_this(ex));
			PP_SET_OP(&op->q, "consume", 7);
			op->flags |= PP_OPF_UNTIMED; /* it blocks for as long as it consumes */
			return;
		case PP_QK_AMQP_OTHER:
			amqp_of(op, pp_this(ex));
			op_from_method(op, ex, NULL);
			return;

		case PP_QK_AL_PUBLISH: {
			amqplib_of(op, pp_this(ex));
			PP_SET_OP(&op->q, "publish", 7);
			publish_res(op, pp_arg(ex, 2), pp_arg(ex, 3));
			zend_object *m = pp_arg_obj(ex, 1);
			zval *body = m ? pp_prop(m, "body", 4) : NULL;
			op->msgs = 1;
			op->bytes = body && Z_TYPE_P(body) == IS_STRING ? Z_STRLEN_P(body) : 0;
			if (!strncasecmp(ZSTR_VAL(ex->func->common.function_name), "batch_", 6)) {
				op->flags |= PP_OPF_UNTIMED; /* batch_basic_publish only buffers it */
			}
			return;
		}
		case PP_QK_AL_BATCH:
			amqplib_of(op, pp_this(ex));
			PP_SET_OP(&op->q, "publish_batch", 13);
			return;
		case PP_QK_AL_GET: {
			amqplib_of(op, pp_this(ex));
			PP_SET_OP(&op->q, "get", 3);
			set_res_zv(&op->q, pp_arg(ex, 1));
			zval *no_ack = pp_arg(ex, 2);
			if (no_ack && zend_is_true(no_ack)) {
				op->flags |= PP_OPF_MARK;
			}
			return;
		}
		case PP_QK_AL_ACK: {
			amqplib_of(op, pp_this(ex));
			op_from_method(op, ex, NULL);
			zval *tag = pp_arg(ex, 1), *multiple = pp_arg(ex, 2);
			op->aux = tag ? (uint64_t) zval_get_long(tag) : 0;
			if (multiple && op->q.op[0] != 'r' && zend_is_true(multiple)) {
				op->flags |= PP_OPF_MARK; /* basic_reject's second argument is requeue */
			}
			/* the queue: of the get that took the message, or of the consumer it was delivered to */
			pp_pend *p = pend_find(op->obj, op->aux);
			if (p) {
				PP_SET_RES(&op->q, p->q.res, p->q.rlen);
			} else {
				zend_object *m = delivering(op->obj);
				if (m) {
					ctag_get(pp_prop2(m, "consumerTag", NULL), &op->q);
				}
			}
			return;
		}
		case PP_QK_AL_CONSUME:
			amqplib_of(op, pp_this(ex));
			PP_SET_OP(&op->q, "consume", 7);
			set_res_zv(&op->q, pp_arg(ex, 1));
			return;
		case PP_QK_AL_DELIVER:
			amqplib_of(op, pp_this(ex));
			PP_SET_OP(&op->q, "handle", 6);
			op->obj2 = pp_arg_obj(ex, 2); /* its delivery info is set inside, before the callback */
			return;
		case PP_QK_AL_OTHER:
			amqplib_of(op, pp_this(ex));
			op_from_method(op, ex, "_");
			set_res_zv(&op->q, pp_arg(ex, 1));
			return;

		case PP_QK_RK_CLIENT:
			op->flags |= PP_OPF_SKIP;
			op->obj = pp_this(ex);
			op->obj2 = pp_arg_obj(ex, 1);
			return;
		case PP_QK_RK_BROKERS: {
			op->flags |= PP_OPF_SKIP;
			op->obj = pp_this(ex);
			size_t n;
			const char *s = str_of(pp_arg(ex, 1), &n);
			first_broker(op->q.target, &op->q.tlen, s, n);
			return;
		}
		case PP_QK_RK_TOPIC:
			op->flags |= PP_OPF_SKIP;
			kafka_of(op, pp_this(ex));
			set_res_zv(&op->q, pp_arg(ex, 1));
			return;
		case PP_QK_RK_PRODUCE: {
			zend_object *topic = pp_this(ex);
			kafka_of(op, topic);
			PP_SET_OP(&op->q, "produce", 7);
			pp_cobj *c = pp_cobj_find(topic);
			if (c && c->rlen) {
				PP_SET_RES(&op->q, c->res, c->rlen);
			} else {
				zval name;
				if (pp_call_method(topic, "getname", 0, NULL, &name)) {
					set_res_zv(&op->q, &name);
					zval_ptr_dtor(&name);
				}
			}
			zval *payload = pp_arg(ex, 3);
			op->msgs = 1;
			op->bytes = payload && Z_TYPE_P(payload) == IS_STRING ? Z_STRLEN_P(payload) : 0;
			return;
		}
		case PP_QK_RK_FLUSH:
			kafka_of(op, pp_this(ex));
			PP_SET_OP(&op->q, "flush", 5);
			return;
		case PP_QK_RK_CONSUME: {
			zend_object *o = pp_this(ex);
			kafka_of(op, o);
			PP_SET_OP(&op->q, "consume", 7);
			pp_cobj *c = pp_cobj_find(o);
			if (c && c->rlen && !pp_class_is(o->ce, "rdkafka\\kafkaconsumer", 21)
					&& !pp_class_is(o->ce, "rdkafka\\queue", 13)) {
				PP_SET_RES(&op->q, c->res, c->rlen); /* a ConsumerTopic: its own topic */
			}
			/* the consumer is back for more: the last message has been handled */
			if (c && c->t0) {
				pp_shape h;
				memset(&h, 0, offsetof(pp_shape, op));
				h.type = PP_CT_RDKAFKA;
				h.tslot = PP_NO_SLOT;
				PP_SET_TGT(&h, c->target, c->tlen);
				PP_SET_OP(&h, "handle", 6);
				PP_SET_RES(&h, c->res, c->rlen);
				pp_op e;
				memset(&e, 0, offsetof(pp_op, q));
				uint64_t now = pp_mono_ns();
				pp_client_emit(&h, op->caller, PP_OK, now > c->t0 ? now - c->t0 : 0, &e);
				c->t0 = 0;
			}
			return;
		}
		case PP_QK_RK_COMMIT: {
			kafka_of(op, pp_this(ex));
			PP_SET_OP(&op->q, "commit", 6);
			zend_object *m = pp_arg_obj(ex, 1);
			if (m && pp_class_is(m->ce, "rdkafka\\message", 15)) {
				set_res_zv(&op->q, pp_prop(m, "topic_name", 10));
			}
			return;
		}
	}
}

/* ---- end ---- */

void pp_queue_end(pp_op *op, zval *retval, uint8_t *status, uint64_t end_ns)
{
	bool ok = *status == PP_OK;
	switch (op->kind) {
		case PP_QK_AMQP_GET:
		case PP_QK_AL_GET:
			if (ok && retval && Z_TYPE_P(retval) == IS_OBJECT) {
				uint64_t tag;
				message_of(op, Z_OBJ_P(retval), &tag);
				if (!(op->flags & PP_OPF_MARK) && op->obj) {
					pend_add(op->obj, tag, end_ns, &op->q);
				}
			}
			return;
		case PP_QK_AMQP_ACK:
		case PP_QK_AL_ACK:
			if (ok) {
				pend_settle(op, op->aux, (op->flags & PP_OPF_MARK) != 0, end_ns);
			}
			return;
		case PP_QK_AMQP_PUBLISH:
		case PP_QK_AL_PUBLISH:
			if (ok && retval && Z_TYPE_P(retval) == IS_FALSE) {
				op->flags |= PP_OPF_FAILED;
			}
			return;
		case PP_QK_AL_CONSUME:
			if (ok && retval) {
				ctag_put(retval, &op->q);
			}
			return;
		case PP_QK_AL_DELIVER:
			if (op->obj2) {
				uint64_t tag;
				message_of(op, op->obj2, &tag);
				zval *ct = pp_prop2(op->obj2, "consumerTag", NULL);
				if (!ct) {
					zval *di = pp_prop(op->obj2, "delivery_info", 13);
					ct = di && Z_TYPE_P(di) == IS_ARRAY ? zend_hash_str_find(Z_ARRVAL_P(di), "consumer_tag", 12) : NULL;
				}
				ctag_get(ct, &op->q);
			}
			return;

		case PP_QK_RK_CLIENT:
			if (ok && op->obj && op->obj2) {
				zval conf;
				if (pp_call_method(op->obj2, "dump", 0, NULL, &conf)) {
					zval *b = Z_TYPE(conf) == IS_ARRAY ? zend_hash_str_find(Z_ARRVAL(conf), "metadata.broker.list", 20) : NULL;
					if (!b && Z_TYPE(conf) == IS_ARRAY) {
						b = zend_hash_str_find(Z_ARRVAL(conf), "bootstrap.servers", 17);
					}
					pp_cobj *c = b && Z_TYPE_P(b) == IS_STRING ? pp_cobj_take(op->obj) : NULL;
					if (c) {
						first_broker(c->target, &c->tlen, Z_STRVAL_P(b), Z_STRLEN_P(b));
					}
					zval_ptr_dtor(&conf);
				}
			}
			return;
		case PP_QK_RK_BROKERS:
			if (ok && op->q.tlen) {
				pp_cobj *c = pp_cobj_take(op->obj);
				if (c) {
					pp_op_set(c->target, &c->tlen, PP_TGT_LEN, op->q.target, op->q.tlen);
				}
			}
			return;
		case PP_QK_RK_TOPIC:
			if (ok && retval && Z_TYPE_P(retval) == IS_OBJECT) {
				pp_cobj *c = pp_cobj_take(Z_OBJ_P(retval));
				if (c) {
					pp_op_set(c->target, &c->tlen, PP_TGT_LEN, op->q.target, op->q.tlen);
					pp_op_set(c->res, &c->rlen, PP_RES_LEN, op->q.res, op->q.rlen);
				}
			}
			return;
		case PP_QK_RK_FLUSH:
			if (ok && retval && Z_TYPE_P(retval) == IS_LONG && Z_LVAL_P(retval) != 0) {
				op->flags |= PP_OPF_FAILED;
				op->err = kafka_kind((long) Z_LVAL_P(retval));
			}
			break;
		case PP_QK_RK_CONSUME: {
			pp_shape last;
			last.rlen = 0;
			if (ok && retval && Z_TYPE_P(retval) == IS_OBJECT) {
				kafka_message(op, Z_OBJ_P(retval), &last);
			} else if (ok && retval && Z_TYPE_P(retval) == IS_ARRAY) {
				zval *m;
				ZEND_HASH_FOREACH_VAL(Z_ARRVAL_P(retval), m) {
					if (Z_TYPE_P(m) == IS_OBJECT) {
						kafka_message(op, Z_OBJ_P(m), &last);
					}
				} ZEND_HASH_FOREACH_END();
			}
			if (op->msgs && op->obj) {
				pp_cobj *c = pp_cobj_take(op->obj);
				if (c) {
					c->t0 = end_ns;
					/* a ConsumerTopic keeps its own name; a consumer takes the message's */
					if (!c->rlen || !pp_class_is(op->obj->ce, "rdkafka\\consumertopic", 21)) {
						pp_op_set(c->res, &c->rlen, PP_RES_LEN, last.res, last.rlen);
					}
				}
			}
			return;
		}
		default:
			break;
	}
	if (*status == PP_EXCEPTION && EG(exception) && op->q.type == PP_CT_RDKAFKA) {
		zval *code = pp_prop(EG(exception), "code", 4);
		long c = code ? (long) zval_get_long(code) : 0;
		if (c < 0) {
			op->err = kafka_kind(c);
		}
	}
}

void pp_queue_free(void)
{
	if (PPG(pending)) {
		pp_lazy_free(PPG(pending), sizeof(pp_pending));
		PPG(pending) = NULL;
	}
}
