--TEST--
linger_until_scraped (on with type = cron): the process ends once a scrape that began after the run has been written, not at the end of the linger; a run still going is never cut short; nobody scraping ends it at the linger; the exit code is the run's
--SKIPIF--
<?php if (!function_exists('proc_open') || !is_readable('/proc/self/maps')) die('skip proc_open and /proc'); ?>
--INI--
; this process only starts the children: loaded, not running
php_prometheus.enable=0
--FILE--
<?php
require __DIR__ . '/pp.inc';

/* 1. the run fails (exit 3), is scraped once it has ended: the process ends well before the 30 s linger */
$t = microtime(true);
pp_child('usleep(200000); exit(3);', ['type' => 'cron', 'linger' => 30, 'listen' => '127.0.0.1:19917'], $p);
pp_scrape_run_end(19917);
pp_scrape(19917); /* one that began after the run's end, whatever the first one did */
var_dump(pp_exit_code($p, 10));
var_dump(microtime(true) - $t < 20);
proc_close($p);

/* 2. a run that is still going is not ended by scrapes: it stays up, and ends after the first scrape that follows its end */
pp_child('usleep(1500000); exit(0);', ['type' => 'cron', 'linger' => 30, 'listen' => '127.0.0.1:19918'], $p);
$m = pp_scrape(19918);
var_dump(pp_value($m, 'php_run_exit_code'));
usleep(300000);
$m = pp_scrape(19918);
var_dump(pp_value($m, 'php_run_exit_code'), proc_get_status($p)['running']);
pp_scrape_run_end(19918);
pp_scrape(19918);
var_dump(pp_exit_code($p, 10));
proc_close($p);

/* 3. nobody scrapes: the linger is the longest it waits */
$t = microtime(true);
pp_child('exit(0);', ['type' => 'cron', 'linger' => 2, 'listen' => '127.0.0.1:19919'], $p);
var_dump(pp_exit_code($p, 15));
var_dump(microtime(true) - $t >= 1.8);
proc_close($p);

/* 4. linger_until_scraped = 0 written: scraped, it still waits out the linger (a type's value is only a default) */
pp_child('exit(0);', ['type' => 'cron', 'linger' => 8, 'linger_until_scraped' => 0, 'listen' => '127.0.0.1:19920'], $p);
pp_scrape_run_end(19920);
pp_scrape(19920);
sleep(1);
var_dump(proc_get_status($p)['running']);
proc_terminate($p);
proc_close($p);
?>
--EXPECT--
int(3)
bool(true)
NULL
NULL
bool(true)
int(0)
int(0)
bool(true)
bool(true)
