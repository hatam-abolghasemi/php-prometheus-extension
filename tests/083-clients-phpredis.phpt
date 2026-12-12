--TEST--
clients: phpredis by database (0 after a connect, the number after select), misses of read commands, the last-duration gauge
--SKIPIF--
<?php
if (!extension_loaded('redis')) die('skip phpredis not available');
$port = (int) (getenv('PP_REDIS_PORT') ?: 6379);
$s = @fsockopen('127.0.0.1', $port, $e, $m, 0.5);
if (!$s) die("skip no Redis server on 127.0.0.1:$port (PP_REDIS_PORT)");
?>
--INI--
php_prometheus.enable=1
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19896
php_prometheus.queries=1
--FILE--
<?php
namespace App;
require __DIR__ . '/pp.inc';
class Cache {
    public $r;
    public function run($port) {
        $r = $this->r = new \Redis;
        $r->connect('127.0.0.1', $port);
        $r->set('pp-083:a', 'v'); $r->get('pp-083:a'); $r->get('pp-083:none'); $r->hGet('pp-083:h', 'f'); $r->hGetAll('pp-083:h');
        $r->select(5); $r->get('pp-083:none');
        $r->connect('127.0.0.1', $port);   /* a new connection: database 0 again */
        $r->get('pp-083:none');
        $r->del('pp-083:a');
    }
}
$port = (int) (getenv('PP_REDIS_PORT') ?: 6379);
(new Cache)->run($port);
$m = \pp_scrape(19896);
$v = function ($metric, $labels) use ($m, $port) { return \pp_total($m, "php_client_$metric{type=\"redis\",target=\"127.0.0.1:$port\"," . $labels . '}'); };
var_dump($v('operations_total', 'operation="get",resource="0",caller="App\\\\Cache::run",status="ok"'));
var_dump($v('misses_total', 'operation="get",resource="0"'), $v('misses_total', 'operation="hget"'), $v('misses_total', 'operation="hgetall"'));
var_dump($v('operations_total', 'operation="select",resource="5"'), $v('operations_total', 'operation="get",resource="5"'), $v('misses_total', 'resource="5"'));
var_dump(\pp_value($m, "php_client_operation_duration_seconds{type=\"redis\",target=\"127.0.0.1:$port\",operation=\"set\"}") > 0);
var_dump(strpos($m, 'pp-083') === false);
?>
--EXPECT--
float(3)
float(2)
float(1)
float(1)
float(1)
float(1)
float(1)
bool(true)
bool(true)
