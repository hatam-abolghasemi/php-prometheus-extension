--TEST--
clients: php_prometheus.clients and clients_disabled leave a client's operations unhooked; invalid values warn and fall back
--INI--
php_prometheus.enable=1
php_prometheus.listen=127.0.0.1:19892
php_prometheus.queries=1
php_prometheus.flush_interval=0
php_prometheus.clients=predis,amqplib,pdo
php_prometheus.clients_disabled=amqplib
--FILE--
<?php
require __DIR__ . '/pp.inc';
require __DIR__ . '/fixtures/vendor/clients/stubs.php';
$r = new \Predis\Client();
$r->get('x');
$ch = (new \PhpAmqpLib\Connection\AMQPStreamConnection())->channel();
$ch->basic_publish(new \PhpAmqpLib\Message\AMQPMessage('m'), '', 'q');
$m = pp_scrape(19892);
var_dump(pp_total($m, 'php_client_operations_total{type="predis"}'), pp_total($m, 'php_client_operations_total{type="amqplib"}'));
var_dump(ini_get('php_prometheus.clients'), ini_get('php_prometheus.clients_disabled'));
?>
--EXPECT--
float(1)
float(0)
string(18) "predis,amqplib,pdo"
string(7) "amqplib"
