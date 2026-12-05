--TEST--
collect_cpu reads the CPU clock only for functions averaging cpu_min_duration
--INI--
php_prometheus.enable=1
php_prometheus.function_metrics=1
; counts as each call ends, so a scrape mid-request sees them
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19841
php_prometheus.mode=inclusive
php_prometheus.functions=all
php_prometheus.collect_cpu=1
php_prometheus.cpu_min_duration=0.002
--FILE--
<?php
require __DIR__ . '/pp.inc';
/* side effects: opcache removes calls to pure functions */
function fast() { static $n = 0; return ++$n; }
function slow() { static $n = 0; usleep(5000); return ++$n; }
for ($i = 0; $i < 500; $i++) { fast(); }
for ($i = 0; $i < 4; $i++) { slow(); }
$m = pp_scrape(19841);
$v = function ($f, $n) use ($m) { return pp_value($m, "php_function_{$f}{name=\"$n\"}"); };
/* fast: none; slow: every call but its first, which had no slot yet */
var_dump($v('calls_total', 'fast'), $v('cpu_calls_total', 'fast'));
/* not usleep's own count: pp.inc's pp_scrape() may call usleep() while the
 * listener starts, and those calls are measured too */
var_dump($v('cpu_calls_total', 'slow'));
?>
--EXPECT--
string(3) "500"
string(1) "0"
string(1) "3"
