--TEST--
clients: the rdkafka extension against Kafka: produce, flush, consume (messages and empty polls), commit, and the handling between consumes
--SKIPIF--
<?php
if (!extension_loaded('rdkafka')) die('skip the rdkafka extension is not available');
$b = getenv('PP_KAFKA_BROKERS');
if (!$b) die('skip PP_KAFKA_BROKERS is not set');
?>
--INI--
php_prometheus.enable=1
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19898
php_prometheus.queries=1
--FILE--
<?php
namespace App;
require __DIR__ . '/pp.inc';
class Orders {
    public function send($brokers, $topic) {
        $conf = new \RdKafka\Conf();
        $conf->set('metadata.broker.list', $brokers);
        $p = new \RdKafka\Producer($conf);
        $t = $p->newTopic($topic);
        for ($i = 0; $i < 3; $i++) { $t->produce(RD_KAFKA_PARTITION_UA, 0, "order-$i"); }
        return $p->flush(10000);
    }
    public function read($brokers, $topic) {
        $conf = new \RdKafka\Conf();
        $conf->set('bootstrap.servers', $brokers);
        $conf->set('group.id', 'pp-085-' . getmypid());
        $conf->set('auto.offset.reset', 'earliest');
        $c = new \RdKafka\KafkaConsumer($conf);
        $c->subscribe([$topic]);
        for ($got = 0, $polls = 0; $got < 3 && $polls < 60; $polls++) {
            $m = $c->consume(1000);
            if ($m->err === RD_KAFKA_RESP_ERR_NO_ERROR) { $got++; usleep(20000); $c->commit($m); }
        }
        $c->consume(10);
        $c->close();
        return $got;
    }
}
$b = getenv('PP_KAFKA_BROKERS');
$topic = 'pp-085-' . getmypid();
$o = new Orders;
var_dump($o->send($b, $topic), $o->read($b, $topic));
$m = \pp_scrape(19898);
$first = explode(',', $b)[0];
$v = function ($metric, $labels) use ($m, $first) { return \pp_total($m, "php_client_$metric{type=\"rdkafka\",target=\"$first\"," . $labels . '}'); };
var_dump($v('operations_total', "operation=\"produce\",resource=\"$topic\",caller=\"App\\\\Orders::send\""), $v('message_bytes_total', 'operation="produce"'));
var_dump($v('operations_total', 'operation="flush",status="ok"'));
var_dump($v('messages_total', "operation=\"consume\",resource=\"$topic\""), $v('operations_total', 'operation="consume",resource=""') >= 1);
var_dump($v('operations_total', "operation=\"commit\",resource=\"$topic\""));
var_dump($v('operations_total', "operation=\"handle\",resource=\"$topic\""), $v('operation_duration_seconds_total', 'operation="handle"') >= 0.06);
?>
--EXPECT--
int(0)
int(3)
float(3)
float(21)
float(1)
float(3)
bool(true)
float(3)
float(3)
bool(true)
