--TEST--
run_metrics and linger: a CLI run's start, end, duration and exit code, still scrapeable during the linger after it ended
--SKIPIF--
<?php if (!function_exists('proc_open') || !is_readable('/proc/self/maps')) die('skip proc_open and /proc'); ?>
--INI--
php_prometheus.enable=1
php_prometheus.listen=127.0.0.1:19868
php_prometheus.run_metrics=1
--FILE--
<?php
require __DIR__ . '/pp.inc';
/* this run, while it runs: a start, nothing else yet */
$m = pp_scrape(19868);
var_dump(abs((float) pp_value($m, 'php_run_start_time_seconds') - time()) < 60);
var_dump(pp_value($m, 'php_run_end_time_seconds'), pp_value($m, 'php_run_exit_code'));

/* a cron: exits 3 after its shutdown function, then lingers 2 s (a string
 * command: proc_open takes an array only from PHP 7.4) */
preg_match('~\S*php_prometheus\.so~', file_get_contents('/proc/self/maps'), $so);
$code = 'register_shutdown_function(function () { usleep(100000); }); usleep(200000); exit(3);';
$cmd = 'exec ' . implode(' ', array_map('escapeshellarg', [PHP_BINARY, '-n', '-d', 'extension=' . $so[0],
    '-d', 'php_prometheus.enable=1', '-d', 'php_prometheus.type=cron', '-d', 'php_prometheus.linger=2',
    '-d', 'php_prometheus.listen=127.0.0.1:19869', '-r', $code]));
$p = proc_open($cmd, [], $pipes);
/* scrape once the child listens and has ended its run; at most 10 s */
$exit = null;
$until = microtime(true) + 10;
while ($exit === null && microtime(true) < $until) {
    usleep(100000);
    $c = pp_scrape(19869);
    $exit = pp_value($c, 'php_run_exit_code');
}
var_dump($exit);
var_dump((float) pp_value($c, 'php_run_duration_seconds') >= 0.3);
var_dump(proc_get_status($p)['running']);     /* lingering */
var_dump(proc_close($p));
?>
--EXPECT--
bool(true)
NULL
NULL
string(1) "3"
bool(true)
bool(true)
int(3)
