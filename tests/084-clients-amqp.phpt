--TEST--
clients: the amqp extension against RabbitMQ: publish, get, ack, nack, the handling of each message taken, redeliveries, error kinds
--SKIPIF--
<?php
if (!extension_loaded('amqp')) die('skip the amqp extension is not available');
$h = getenv('PP_AMQP_HOST') ?: '127.0.0.1';
$s = @fsockopen($h, 5672, $e, $m, 0.5);
if (!$s) die("skip no RabbitMQ on $h:5672 (PP_AMQP_HOST)");
?>
--INI--
php_prometheus.enable=1
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19897
php_prometheus.queries=1
--FILE--
<?php
namespace App;
require __DIR__ . '/pp.inc';
class Shop {
    public function publish($x) { for ($i = 0; $i < 3; $i++) { $x->publish("order-$i", 'pp-084'); } }
    public function work($q) {
        while ($e = $q->get()) {
            usleep(10000);
            if ($e->getBody() === 'order-1' && !$e->isRedelivery()) { $q->nack($e->getDeliveryTag(), AMQP_REQUEUE); continue; }
            $q->ack($e->getDeliveryTag());
        }
    }
}
$h = getenv('PP_AMQP_HOST') ?: '127.0.0.1';
$c = new \AMQPConnection(['host' => $h]);
$c->connect();
$ch = new \AMQPChannel($c);
$q = new \AMQPQueue($ch); $q->setName('pp-084'); $q->declareQueue(); $q->purge();
$s = new Shop;
$s->publish(new \AMQPExchange($ch));
usleep(200000);
$s->work($q);
$q->delete();
/* a channel error closes the channel: on one of its own */
try { $n = new \AMQPQueue(new \AMQPChannel($c)); $n->setName('pp-084-missing'); $n->setFlags(AMQP_PASSIVE); $n->declareQueue(); } catch (\AMQPException $e) {}
$m = \pp_scrape(19897);
$v = function ($metric, $labels) use ($m, $h) { return \pp_total($m, "php_client_$metric{type=\"amqp\",target=\"$h:5672\"," . $labels . '}'); };
var_dump($v('operations_total', 'operation="publish",resource="pp-084",caller="App\\\\Shop::publish"'), $v('messages_total', 'operation="publish"'), $v('message_bytes_total', 'operation="publish"'));
var_dump($v('operations_total', 'operation="get",resource="pp-084"'), $v('messages_total', 'operation="get"'), $v('redeliveries_total', 'operation="get"'));
var_dump($v('operations_total', 'operation="ack"'), $v('operations_total', 'operation="nack"'));
var_dump($v('operations_total', 'operation="handle",resource="pp-084",caller="App\\\\Shop::work"'));
var_dump($v('operation_duration_seconds_total', 'operation="handle"') >= 0.04);
var_dump($v('errors_total', 'operation="declare",resource="pp-084-missing",error="not_found"'));
var_dump(strpos($m, 'order-') === false);
?>
--EXPECT--
float(3)
float(3)
float(21)
float(5)
float(4)
float(1)
float(3)
float(1)
float(4)
bool(true)
float(1)
bool(true)
