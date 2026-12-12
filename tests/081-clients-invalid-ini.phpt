--TEST--
clients: invalid clients and clients_disabled values warn once at startup; every client is then hooked
--INI--
php_prometheus.enable=1
php_prometheus.listen=127.0.0.1:19893
php_prometheus.queries=1
php_prometheus.flush_interval=0
php_prometheus.clients=redis,mongodb
php_prometheus.clients_disabled=kafka
display_startup_errors=1
--FILE--
<?php
require __DIR__ . '/pp.inc';
require __DIR__ . '/fixtures/vendor/clients/stubs.php';
(new \Predis\Client())->get('x');
$m = pp_scrape(19893);
var_dump(pp_total($m, 'php_client_operations_total{type="predis"}'));
?>
--EXPECTF--
%Aphp_prometheus.clients: invalid value "redis,mongodb", expected "auto" or a comma-separated list of pdo, mysqli, pgsql, redis, predis, amqp, amqplib, rdkafka; using "auto"%A
%Aphp_prometheus.clients_disabled: invalid value "kafka", expected a comma-separated list of pdo, mysqli, pgsql, redis, predis, amqp, amqplib, rdkafka; using none%A
float(1)
