--TEST--
Forked workers add into the same counters
--SKIPIF--
<?php if (!function_exists('pcntl_fork')) die('skip pcntl not available'); ?>
--INI--
php_prometheus.enable=1
php_prometheus.function_metrics=1
php_prometheus.listen=127.0.0.1:19814
php_prometheus.mode=inclusive
--FILE--
<?php
require __DIR__ . '/pp.inc';
function job() { static $n = 0; return ++$n; }
$pids = [];
for ($w = 0; $w < 4; $w++) {
    $pid = pcntl_fork();
    if ($pid === 0) { for ($i = 0; $i < 250; $i++) { job(); } exit(0); }
    $pids[] = $pid;
}
foreach ($pids as $pid) { pcntl_waitpid($pid, $status); }
$m = pp_scrape(19814);
var_dump(pp_calls($m, 'job'), (int) pp_value($m, 'php_prometheus_workers'));
?>
--EXPECT--
int(1000)
int(1)
