<?php
/* Interleaved coroutine connects: each one timed and counted once. */
require __DIR__ . '/../pp.inc';
list(, $port) = $argv;
Swoole\Coroutine\run(function () use ($port) {
    for ($c = 0; $c < 3; $c++) {
        Swoole\Coroutine::create(function () use ($port) {
            $ok = new Swoole\Coroutine\Client(SWOOLE_SOCK_TCP);
            $ok->connect('127.0.0.1', (int) $port, 1);  /* the metrics listener */
            $bad = new Swoole\Coroutine\Client(SWOOLE_SOCK_TCP);
            $bad->connect('127.0.0.1', 1, 1);
        });
    }
});
$m = pp_scrape((int) $port);
$opened = function ($target, $status) use ($m) {
    return (int) pp_value($m, "php_connections_opened_total{type=\"swoole\",target=\"$target\",status=\"$status\"}");
};
$ok = $opened("127.0.0.1:$port", 'ok') === 3 && $opened('127.0.0.1:1', 'error') === 3;
printf("%s ok=%d error=%d\n", $ok ? 'ok' : 'FAIL', $opened("127.0.0.1:$port", 'ok'), $opened('127.0.0.1:1', 'error'));
exit($ok ? 0 : 1);
