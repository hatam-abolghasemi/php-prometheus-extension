--TEST--
clients: Predis and php-amqplib (library classes, under vendor/) by operation, resource and target; misses, messages, handling, redeliveries and error kinds
--INI--
php_prometheus.enable=1
php_prometheus.listen=127.0.0.1:19890
php_prometheus.queries=1
php_prometheus.flush_interval=0
--FILE--
<?php
namespace App;
require __DIR__ . '/pp.inc';
require __DIR__ . '/fixtures/vendor/clients/stubs.php';
class Cache {
    public function run($r) {
        $r->set('a', 1); $r->get('a'); $r->get('b'); $r->hgetall('h');
        $r->select(4); $r->get('b');
        $r->pipeline(function () {});
        try { $r->lpush('a', 1); } catch (\Exception $e) {}
        try { $r->ping(); } catch (\Exception $e) {}
    }
}
class Jobs {
    public function publish($ch) { for ($i = 0; $i < 3; $i++) { $ch->basic_publish(new \PhpAmqpLib\Message\AMQPMessage("job-$i"), '', 'jobs'); } }
    public function work($ch) {
        $m = $ch->basic_get('jobs'); usleep(20000); $ch->basic_ack($m->getDeliveryTag());
        $m = $ch->basic_get('jobs'); $ch->basic_nack($m->getDeliveryTag(), false, true);
        var_dump($ch->basic_get('nothing'));
    }
    public function consume($ch) {
        $ch->basic_consume('jobs', '', false, false, false, false, function ($m) use ($ch) { usleep(10000); $ch->basic_ack($m->getDeliveryTag()); });
        $ch->wait();
    }
}
(new Cache)->run(new \Predis\Client(['database' => 2]));
$ch = (new \PhpAmqpLib\Connection\AMQPStreamConnection())->channel();
$ch->queue_declare('jobs');
$j = new Jobs; $j->publish($ch); $j->work($ch); $j->consume($ch);
$m = \pp_scrape(19890);
$p = function ($metric, $labels) use ($m) { return \pp_total($m, "php_client_$metric{" . $labels . '}'); };
echo "predis\n";
var_dump($p('operations_total', 'type="predis",target="127.0.0.1:6379",operation="get",resource="2",caller="App\\\\Cache::run",status="ok"'));
var_dump($p('operations_total', 'type="predis",operation="get",resource="4"'), $p('operations_total', 'type="predis",operation="select",resource="4"'));
var_dump($p('misses_total', 'type="predis",resource="2"'), $p('misses_total', 'type="predis",operation="get",resource="4"'));
var_dump($p('operations_total', 'type="predis",operation="pipeline"'));
var_dump($p('errors_total', 'type="predis",operation="lpush",error="wrongtype"'), $p('errors_total', 'type="predis",operation="ping",error="connection"'));
var_dump($p('operations_total', 'type="predis",operation="lpush",status="error"'));
echo "amqplib\n";
$t = 'type="amqplib",target="rabbit.test:5673"';
var_dump($p('operations_total', "$t,operation=\"publish\",resource=\"jobs\""), $p('messages_total', "$t,operation=\"publish\""), $p('message_bytes_total', "$t,operation=\"publish\""));
var_dump($p('operations_total', "$t,operation=\"get\""), $p('messages_total', "$t,operation=\"get\""));
var_dump($p('operations_total', "$t,operation=\"ack\",resource=\"jobs\""), $p('operations_total', "$t,operation=\"nack\",resource=\"jobs\""));
/* handled: 2 taken with get (ack, nack), 2 delivered to the callback (one redelivered) */
var_dump($p('operations_total', "$t,operation=\"handle\",resource=\"jobs\""), $p('messages_total', "$t,operation=\"handle\""));
var_dump($p('redeliveries_total', "$t,operation=\"handle\""));
var_dump($p('operation_duration_seconds_total', "$t,operation=\"handle\",caller=\"App\\\\Jobs::work\"") >= 0.02);
var_dump($p('operations_total', "$t,operation=\"consume\",resource=\"jobs\""), $p('operations_total', "$t,operation=\"declare\",resource=\"jobs\""));
/* never a value, a key or a body */
var_dump(strpos($m, 'job-') === false && strpos($m, '"a"') === false);
?>
--EXPECT--
NULL
predis
float(2)
float(1)
float(1)
float(2)
float(1)
float(1)
float(1)
float(1)
float(1)
amqplib
float(3)
float(3)
float(15)
float(3)
float(2)
float(3)
float(1)
float(4)
float(2)
float(1)
bool(true)
float(1)
float(1)
bool(true)
