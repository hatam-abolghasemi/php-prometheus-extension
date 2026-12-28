--TEST--
log_errors: a process that dies on a signal leaves one line with the signal, the innermost call and the entrypoint, with and without a listener; it still dies of that signal; 0 turns it off
--SKIPIF--
<?php if (!function_exists('proc_open') || !is_readable('/proc/self/maps')) die('skip proc_open and /proc'); ?>
--INI--
; this process only starts the children: loaded, not running
php_prometheus.enable=0
--FILE--
<?php
require __DIR__ . '/pp.inc';

/* SIGABRT: the one a sanitizer build leaves to others */
function crash(array $ini)
{
    $err = __DIR__ . '/111-log-crash.err';
    $code = 'class Job { function run() { $this->step(); } function step() { echo "."; while (true) { usleep(1000); } } } (new Job)->run();';
    /* usleep out of app_categories: step() is the innermost observed call */
    pp_child($code, $ini + ['entrypoints' => 'Job::run', 'app_categories' => 'db'], $p, '2>' . escapeshellarg($err) . ' >' . escapeshellarg("$err.out"));
    for ($i = 0; $i < 500 && @file_get_contents("$err.out") !== '.'; $i++) {
        usleep(20000);
    }
    proc_terminate($p, 6);
    for ($i = 0; $i < 500 && ($st = proc_get_status($p)) && $st['running']; $i++) {
        usleep(20000);
    }
    proc_close($p);
    usleep(300000); /* the listener ends right after, and must not say it again */
    echo $st['signaled'] ? "signal {$st['termsig']}\n" : "exit {$st['exitcode']}\n";
    echo preg_replace(['/process \d+/', '/ \d+\.\d+\.\d+:/', '/\(PHP [^,]+, function_hook=\w+\)/'], ['process N', ' V:', '(...)'], file_get_contents($err)), "--\n";
    unlink($err);
    unlink("$err.out");
}
crash(['listen' => '127.0.0.1:19933']);
crash(['listen' => '']);
crash(['listen' => '127.0.0.1:19934', 'log_errors' => 0]);
?>
--CLEAN--
<?php @unlink(__DIR__ . '/111-log-crash.err'); @unlink(__DIR__ . '/111-log-crash.err.out'); ?>
--EXPECT--
signal 6
php_prometheus V: error: PHP process N crashed: SIGABRT in or after Job::step, entrypoint Job::run (...); repeats are logged as a count, every 10 minutes at most
--
signal 6
php_prometheus V: error: PHP process N crashed: SIGABRT in or after Job::step, entrypoint Job::run (...); repeats are logged as a count, every 10 minutes at most
--
signal 6
--
