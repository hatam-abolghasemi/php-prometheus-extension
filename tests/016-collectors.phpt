--TEST--
CPU, memory (peak and retained) and size collectors
--INI--
php_prometheus.enable=1
php_prometheus.function_metrics=1
; counts as each call ends, so a scrape mid-request sees them
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19816
php_prometheus.mode=inclusive
php_prometheus.functions=all
php_prometheus.collect_cpu=1
; every timed call, as before 0.4.0 (burn's single call has no history)
php_prometheus.cpu_min_duration=0
php_prometheus.collect_memory=1
php_prometheus.collect_sizes=1
--FILE--
<?php
require __DIR__ . '/pp.inc';
function burn() { $x = 0; for ($i = 0; $i < 2000000; $i++) { $x += $i; } return $x; }
function temp() { $s = str_repeat('x', 4 << 20); strrev('a'); unset($s); }
$keep = [];
function keep(array &$k) { $k[] = str_repeat('y', 1 << 20); }
function echoes(string $s, array $a) { return $s; }
/* the result is used: on PHP 7.4 an unused result reaches no hook */
burn(); usleep(50000); temp(); keep($keep); $r = echoes(str_repeat('z', 100), [1, 2, 3]);
$m = pp_scrape(19816);
$v = function ($f, $n) use ($m) { return (float) pp_value($m, "php_function_{$f}{name=\"$n\"}"); };
/* working: CPU close to wall time; waiting: CPU near zero */
var_dump($v('cpu_seconds_total', 'burn') > 0.5 * pp_sum($m, 'burn'), $v('cpu_seconds_total', 'usleep') < 0.01);
var_dump($v('memory_peak_bytes_total', 'temp') >= 4 << 20, $v('memory_retained_bytes_total', 'temp') < 4096);
var_dump($v('memory_retained_bytes_total', 'keep') >= 1 << 20);
var_dump($v('input_size_total', 'echoes'), $v('output_size_total', 'echoes'));
?>
--EXPECT--
bool(true)
bool(true)
bool(true)
bool(true)
bool(true)
float(103)
float(100)
