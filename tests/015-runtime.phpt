--TEST--
Errors, garbage collection and autoloading are counted
--INI--
php_prometheus.enable=1
php_prometheus.function_metrics=1
php_prometheus.listen=127.0.0.1:19815
--FILE--
<?php
require __DIR__ . '/pp.inc';
@trigger_error('quiet', E_USER_WARNING);
set_error_handler(function () { return true; });
trigger_error('handled', E_USER_DEPRECATED);
restore_error_handler();
for ($i = 0; $i < 100; $i++) { $a = new stdClass; $a->self = $a; unset($a); }
gc_collect_cycles();
spl_autoload_register(function ($c) { if ($c === 'Lazy') { eval('class Lazy {}'); } });
new Lazy; class_exists('Missing');
$m = pp_scrape(19815);
var_dump(pp_value($m, 'php_errors_total{level="user_warning"}'));
/* a user error handler took this one: counted from 8.0, where the engine
   reports every error; on 7.4 only errors reaching PHP's own handler */
var_dump(pp_value($m, 'php_errors_total{level="user_deprecated"}') === (PHP_VERSION_ID >= 80000 ? '1' : null));
var_dump((int) pp_value($m, 'php_gc_runs_total') >= 1, (int) pp_value($m, 'php_gc_collected_total') >= 100);
var_dump((int) pp_value($m, 'php_autoload_calls_total') >= 2);
?>
--EXPECT--
string(1) "1"
bool(true)
bool(true)
bool(true)
bool(true)
