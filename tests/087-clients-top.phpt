--TEST--
clients with function_metrics = top (type = api): the slowest operations keep their caller, the rest are summed with caller="other" and have no gauge; every error keeps its caller
--INI--
php_prometheus.enable=1
php_prometheus.type=api
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19900
php_prometheus.function_series=1
--FILE--
<?php
namespace App;
require __DIR__ . '/pp.inc';
require __DIR__ . '/fixtures/vendor/clients/stubs.php';
function slow($r) { for ($i = 0; $i < 20; $i++) { $r->get('k'); } }
function quick($r) { $r->set('k', 1); }
function failing($r) { try { $r->lpush('k', 1); } catch (\Exception $e) {} }
$r = new \Predis\Client();
slow($r); quick($r); failing($r);
$m = \pp_scrape(19900);
$v = function ($metric, $labels) use ($m) { return \pp_value($m, "php_client_$metric{type=\"predis\"," . $labels . '}'); };
var_dump($v('operations_total', 'operation="get",caller="App\\\\slow",status="ok"'));
var_dump($v('operations_total', 'operation="set",caller="other",status="ok"'), $v('operations_total', 'operation="set",caller="App\\\\quick"'));
var_dump($v('operation_duration_seconds', 'operation="get",caller="App\\\\slow"') > 0, $v('operation_duration_seconds', 'operation="set"'));
var_dump($v('errors_total', 'operation="lpush",caller="App\\\\failing",error="wrongtype"'));
?>
--EXPECT--
string(2) "20"
string(1) "1"
NULL
bool(true)
NULL
string(1) "1"
