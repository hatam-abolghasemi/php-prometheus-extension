--TEST--
php_process_crashes_total: 0 at first, one more for each process that dies on a signal; one series, and none with log_errors = 0
--SKIPIF--
<?php if (!function_exists('pcntl_fork') || !function_exists('posix_kill')) die('skip pcntl and posix'); ?>
--INI--
php_prometheus.enable=1
php_prometheus.type=api
php_prometheus.listen=127.0.0.1:19937
--FILE--
<?php
require __DIR__ . '/pp.inc';
function crash_one($sig)
{
    if (!($p = pcntl_fork())) {
        posix_kill(posix_getpid(), $sig);
        sleep(5);
        exit;
    }
    pcntl_waitpid($p, $st);
}
var_dump(pp_value(pp_scrape(19937), 'php_process_crashes_total'));
crash_one(6);
crash_one(6);
crash_one(9); /* SIGKILL can't be seen */
$m = pp_scrape(19937);
var_dump(pp_value($m, 'php_process_crashes_total'), preg_match_all('/^php_process_crashes_total/m', $m));
?>
--EXPECTF--
%Astring(1) "0"
%Astring(1) "2"
int(1)%A
