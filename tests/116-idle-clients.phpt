--TEST--
Clients that hold every connection of the listener without sending a request don't keep a scrape out
--INI--
php_prometheus.enable=1
php_prometheus.listen=127.0.0.1:19939
--FILE--
<?php
require __DIR__ . '/pp.inc';
pp_wait_listen(19939);
$idle = [];
for ($i = 0; $i < 20; $i++) {
    $idle[] = stream_socket_client('tcp://127.0.0.1:19939');
}
usleep(300000);
$t = microtime(true);
$m = pp_scrape(19939);
var_dump(strpos($m, 'php_prometheus_info{') !== false, microtime(true) - $t < 3);
?>
--EXPECT--
bool(true)
bool(true)
