--TEST--
queries with function_metrics = top (type = api): the busiest query shapes get series; the rest are summed per shape with caller="other"
--SKIPIF--
<?php if (!extension_loaded('pdo_sqlite')) die('skip pdo_sqlite not available'); ?>
--INI--
php_prometheus.enable=1
php_prometheus.type=api
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19875
php_prometheus.function_series=1
--FILE--
<?php
namespace App;
require __DIR__ . '/pp.inc';
function setup($db) {
    $db->exec('CREATE TABLE t (x INTEGER)');
    $db->exec('INSERT INTO t WITH RECURSIVE c(x) AS (SELECT 1 UNION ALL SELECT x + 1 FROM c WHERE x < 20000) SELECT x FROM c');
}
function heavy($db) { for ($i = 0; $i < 40; $i++) { $db->query("SELECT count(*) FROM t WHERE x % 7 = $i % 7")->fetchAll(); } }
function light($db) { $db->query('SELECT x FROM t WHERE x = 1')->fetchAll(); }
function lighter($db) { $db->query('SELECT x FROM t WHERE x = 2')->fetchAll(); }
$db = new \PDO('sqlite::memory:');
setup($db);
heavy($db);
light($db); light($db); lighter($db);
$m = \pp_scrape(19875);
var_dump(ini_get('php_prometheus.queries'));
$q = function ($op, $caller) use ($m) {
    return \pp_value($m, "php_client_operations_total{type=\"pdo\",operation=\"$op\",resource=\"t\",caller=\"$caller\",status=\"ok\"}");
};
var_dump($q('select', 'App\\\\heavy'), $q('select', 'other'), $q('select', 'App\\\\light'));
var_dump($q('insert', 'other'));
?>
--EXPECT--
string(1) "1"
string(2) "40"
string(1) "3"
NULL
string(1) "1"
