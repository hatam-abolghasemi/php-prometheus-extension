--TEST--
function_categories = other: callers, clients, connections, entrypoints and the category totals say the same as with any other value (this test and its twin expect the same output)
--INI--
php_prometheus.enable=1
; counts as each call ends, so a scrape mid-request sees them
php_prometheus.flush_interval=0
php_prometheus.type=api
php_prometheus.function_categories=other
php_prometheus.caller_categories=db,fs
php_prometheus.entrypoint_callers="Kernel::handleRaw"
php_prometheus.listen=127.0.0.1:19914
--FILE--
<?php
require __DIR__ . '/pp.inc';
class Kernel { public function handleRaw($c) { return $c(); } }
function app_db() { $p = new PDO('sqlite::memory:'); $p->exec('create table t(a)'); return 1; }
$k = new Kernel;
$k->handleRaw('app_db');
$k->handleRaw('app_db');
/* a connection: the extension's own listener, any socket will do */
pp_wait_listen(19914);
$s = fsockopen('127.0.0.1', 19914);
fclose($s);
$m = pp_scrape(19914);
/* what the categories, callers, clients, connections and entrypoints say, without durations and sizes */
$keep = '/^(php_category_calls_total\{category="db"\}|php_caller_calls_total|php_client_operations_total|php_connection\w*_total|php_entrypoint_function_calls_total|php_entrypoint_calls_total|php_entrypoint_connection\w*_total)/';
$out = [];
foreach (explode("\n", $m) as $l) {
    if (preg_match($keep, $l) && strpos($l, 'seconds') === false && strpos($l, 'pp_wait_listen') === false && strpos($l, 'bytes') === false) { $out[] = str_replace('19914', 'PORT', $l); }
}
sort($out);
echo implode("\n", $out), "\n";
?>
--EXPECT--
php_caller_calls_total{name="PDO::__construct",category="db",caller="app_db",status="ok"} 2
php_caller_calls_total{name="PDO::exec",category="db",caller="app_db",status="ok"} 2
php_category_calls_total{category="db"} 4
php_client_operations_total{type="pdo",target="",operation="other",resource="",caller="app_db",status="ok"} 2
php_connections_opened_total{type="socket",target="127.0.0.1:PORT",persistent="false",status="ok"} 1
php_entrypoint_calls_total{entrypoint="app_db",status="ok"} 2
php_entrypoint_connections_opened_total{entrypoint="",type="socket",target="127.0.0.1:PORT",persistent="false",status="ok"} 1
php_entrypoint_function_calls_total{entrypoint="app_db"} 4
