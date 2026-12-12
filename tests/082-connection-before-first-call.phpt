--TEST--
connections: a connection opened before the process's first observed call is the process's own: its operations get its target, its close is seen
--INI--
php_prometheus.enable=1
php_prometheus.listen=127.0.0.1:19894
php_prometheus.flush_interval=0
--FILE--
<?php
/* no user function has run yet: the connect is the first hook of this process */
$srv = stream_socket_server('tcp://127.0.0.1:19895');
$c = stream_socket_client('tcp://127.0.0.1:19895');
require __DIR__ . '/pp.inc';
function tick() { static $n = 0; return ++$n; }
tick();
$open = function () { return (int) pp_value(pp_scrape(19894), 'php_connections_open{type="socket",target="127.0.0.1:19895",persistent="false"}'); };
var_dump($open());
fclose($c);
usleep(1100000);
tick(); /* the once-a-second check on a timed call's end */
var_dump($open());
?>
--EXPECT--
int(1)
int(0)
