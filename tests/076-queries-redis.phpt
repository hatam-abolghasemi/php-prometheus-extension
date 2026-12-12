--TEST--
queries with phpredis: each command by command name, target and caller; client-side methods are not queries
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
php_prometheus.listen=127.0.0.1:19878
php_prometheus.queries=1
--FILE--
<?php
namespace App;
require __DIR__ . '/pp.inc';
class Cache {
    public $r;
    public function warm() { for ($i = 0; $i < 3; $i++) { $this->r->set("pp-test:$i", 'v'); } }
    public function read() { return [$this->r->get('pp-test:1'), $this->r->mget(['pp-test:1', 'pp-test:2'])]; }
}
$port = (int) (getenv('PP_REDIS_PORT') ?: 6379);
$c = new Cache;
$c->r = new \Redis;
$c->r->connect('127.0.0.1', $port);
$c->r->setOption(\Redis::OPT_READ_TIMEOUT, 2);   /* client-side: not a query */
$c->warm(); $c->read(); $c->read();
$c->r->del(['pp-test:0', 'pp-test:1', 'pp-test:2']);
$m = \pp_scrape(19878);
$q = function ($op, $caller) use ($m, $port) {
    return \pp_value($m, "php_client_operations_total{type=\"redis\",target=\"127.0.0.1:$port\",operation=\"$op\",resource=\"0\",caller=\"$caller\",status=\"ok\"}");
};
var_dump($q('set', 'App\\\\Cache::warm'), $q('get', 'App\\\\Cache::read'), $q('mget', 'App\\\\Cache::read'), $q('del', ''));
var_dump(strpos($m, 'operation="setoption"') === false && strpos($m, 'operation="connect"') === false);
var_dump(strpos($m, 'pp-test') === false);      /* never a key */
?>
--EXPECT--
string(1) "3"
string(1) "2"
string(1) "2"
string(1) "1"
bool(true)
bool(true)
