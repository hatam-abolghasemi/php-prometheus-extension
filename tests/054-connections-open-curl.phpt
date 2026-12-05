--TEST--
connection_lifetime with curl: connections a live handle can still reuse; a new connect on an easy handle replaces the gone one; a freed handle frees them
--SKIPIF--
<?php if (!function_exists('curl_init')) die('skip curl'); ?>
--INI--
php_prometheus.enable=1
php_prometheus.function_metrics=1
php_prometheus.listen=127.0.0.1:19861
php_prometheus.flush_interval=0
php_prometheus.connection_lifetime=1
--FILE--
<?php
require __DIR__ . '/pp.inc';
function tick() { static $n = 0; return ++$n; }
pp_scrape(19861);
$open = function () {
    $m = pp_scrape(19861);
    return (int) pp_value($m, 'php_connections_open{type="http",target="http://127.0.0.1:19861",persistent="false"}');
};
$h = curl_init('http://127.0.0.1:19861/healthz');
curl_setopt($h, CURLOPT_RETURNTRANSFER, true);
curl_exec($h);
var_dump($open());
/* the listener closes each connection: the next transfer connects anew,
 * and the one the handle held is gone */
curl_exec($h);
curl_exec($h);
var_dump($open());
/* the handle is freed: at the next check */
$h = null;
usleep(1100000);
tick();
var_dump($open());
?>
--EXPECT--
int(1)
int(1)
int(0)
