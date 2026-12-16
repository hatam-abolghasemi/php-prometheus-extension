--TEST--
php_prometheus_info: the framework whose main class is loaded (and its version) and the process manager, found without autoloading anything
--SKIPIF--
<?php if (!function_exists('proc_open') || !is_readable('/proc/self/maps')) die('skip proc_open and /proc'); ?>
--INI--
; this process only starts the children: loaded, not running
php_prometheus.enable=0
--FILE--
<?php
require __DIR__ . '/pp.inc';

/* the info line's three new labels after a run that defined these classes; the run's exit code says
 * whether anything asked the autoloader, which finding a framework must never do */
function info($port, $classes, $env = '')
{
    $code = $classes . ' namespace { $a = 0; spl_autoload_register(function () use (&$a) { $a = 1; });'
        . ' register_shutdown_function(function () use (&$a) { exit($a ? 4 : 0); }); }';
    pp_child($code, ['type' => 'cron', 'linger' => 30, 'listen' => "127.0.0.1:$port"], $p, $env);
    $m = pp_scrape_run_end($port);
    proc_terminate($p);
    proc_close($p);
    foreach (explode("\n", $m) as $line) {
        if (strpos($line, 'php_prometheus_info{') === 0) {
            preg_match('/framework="([^"]*)",framework_version="([^"]*)",process_manager="([^"]*)"/', $line, $l);
            return implode(' | ', array_slice($l, 1)) . ' | exit ' . pp_value($m, 'php_run_exit_code');
        }
    }
    return 'no info line';
}

$symfony = 'namespace Symfony\Component\HttpKernel { class Kernel { const VERSION = "6.4.3"; } }';
$laravel = 'namespace Illuminate\Foundation { class Application { const VERSION = "10.48.4"; } }';

echo info(19921, $symfony . ''), "\n";
/* a framework built on another's components loads those too: the more specific one is reported */
echo info(19922, $symfony . $laravel . ''), "\n";
/* one without a version constant: no version, not a guess */
echo info(19923, 'namespace { class Yii { } }'), "\n";
/* nothing known loaded: empty, and the autoloader was never asked about a framework class */
echo info(19924, 'namespace App { class Thing { } }'), "\n";
/* a version that needs escaping in a label is written with underscores in its place */
echo info(19925, 'namespace Symfony\Component\HttpKernel { class Kernel { const VERSION = "6.4 \"x\"\\\\y"; } }'), "\n";
/* a runtime that names itself in the environment */
echo info(19926, '', 'RR_MODE=http'), "\n";
?>
--EXPECT--
symfony | 6.4.3 | cli | exit 0
laravel | 10.48.4 | cli | exit 0
yii |  | cli | exit 0
 |  | cli | exit 0
symfony | 6.4__x__y | cli | exit 0
 |  | roadrunner | exit 0
