--TEST--
flush_interval: counts are held per process and added at request end or after the interval; a fork's child drops its parent's
--SKIPIF--
<?php if (!function_exists('pcntl_fork')) die('skip pcntl not available'); ?>
--INI--
php_prometheus.enable=1
php_prometheus.function_metrics=1
php_prometheus.listen=127.0.0.1:19853
php_prometheus.flush_interval=1000
php_prometheus.mode=inclusive
php_prometheus.duration_histogram=1
--FILE--
<?php
require __DIR__ . '/pp.inc';
/* side effects: opcache removes calls to pure functions */
function work() { static $n = 0; return ++$n; }
function tick() { static $n = 0; return ++$n; }
$calls = function ($m, $n) { return pp_calls($m, $n); };

for ($i = 0; $i < 10; $i++) { work(); }
$m = pp_scrape(19853);
var_dump($calls($m, 'work'));            /* held: the interval has not passed */

/* a child gets a copy of the held counts: it must not add them again */
$pid = pcntl_fork();
if ($pid === 0) {
    for ($i = 0; $i < 3; $i++) { work(); }
    exit(0);                             /* request end: the child adds its own 3 */
}
pcntl_waitpid($pid, $status);
$m = pp_scrape(19853);
var_dump($calls($m, 'work'));

/* a child that makes no observed call: its request end must not add the copy */
$pid = pcntl_fork();
if ($pid === 0) {
    exit(0);
}
pcntl_waitpid($pid, $status);
$m = pp_scrape(19853);
var_dump($calls($m, 'work'));

usleep(1100000);
tick();                                  /* a timed call after the interval: the parent adds its 10 */
$m = pp_scrape(19853);
var_dump($calls($m, 'work'));
var_dump(pp_count($m, 'work'));
var_dump((float) pp_value($m, 'php_function_duration_seconds{name="work"}') > 0);
?>
--EXPECT--
int(0)
int(3)
int(3)
int(13)
int(13)
bool(true)
