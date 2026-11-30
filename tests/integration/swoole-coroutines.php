<?php
/* Interleaved Swoole coroutines: each call chain must stay intact. */
require __DIR__ . '/../pp.inc';
list(, $port, $mode) = $argv;
function step() { Swoole\Coroutine::sleep(0.05); }
function task() { step(); step(); $x = 0; for ($i = 0; $i < 100000; $i++) { $x += $i; } return $x; }
Swoole\Coroutine\run(function () {
    for ($c = 0; $c < 3; $c++) {
        Swoole\Coroutine::create('task');
    }
});
$m = pp_scrape((int) $port);
$ok = pp_calls($m, 'task') === 3 && pp_calls($m, 'step') === 6
    && (int) pp_value($m, 'php_prometheus_untimed_calls_total') === 0;
if ($mode === 'self') {
    /* task's own work is a short loop; its 0.1 s of sleeping is in step's children */
    $ok = $ok && pp_sum($m, 'task') < 0.05 && pp_sum($m, 'Swoole\\\\Coroutine::sleep') >= 0.29;
} else {
    $ok = $ok && pp_sum($m, 'task') >= 0.29 && pp_sum($m, 'step') >= 0.29;
}
printf("%s task=%d/%.3fs step=%d/%.3fs\n", $ok ? 'ok' : 'FAIL', pp_calls($m, 'task'), pp_sum($m, 'task'),
    pp_calls($m, 'step'), pp_sum($m, 'step'));
exit($ok ? 0 : 1);
