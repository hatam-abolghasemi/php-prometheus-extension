--TEST--
entrypoint_errors: errors by the entrypoint that raised them and level; "" outside any entrypoint
--INI--
php_prometheus.enable=1
php_prometheus.function_metrics=1
php_prometheus.listen=127.0.0.1:19858
php_prometheus.flush_interval=0
php_prometheus.entrypoint_callers="Kernel::handleRaw"
php_prometheus.entrypoint_errors=1
--FILE--
<?php
require __DIR__ . '/pp.inc';
function helper() { @trigger_error('old', E_USER_DEPRECATED); return 1; }
class Controller {
    public function index() { helper(); helper(); return 1; }
    public function warn() { @trigger_error('careful', E_USER_WARNING); return 1; }
}
class Kernel { public function handleRaw($c) { return call_user_func_array($c, []); } }
/* @, not a handler: on PHP 7 a user handler runs before the error callback,
 * so errors it handles are not counted (docs/runtimes.md) */
$k = new Kernel; $ctl = new Controller;
$k->handleRaw([$ctl, 'index']);
$k->handleRaw([$ctl, 'index']);
$k->handleRaw([$ctl, 'warn']);
@trigger_error('outside', E_USER_NOTICE);
$m = pp_scrape(19858);
$e = function ($ep, $lvl) use ($m) { return pp_value($m, "php_entrypoint_errors_total{entrypoint=\"$ep\",level=\"$lvl\"}"); };
var_dump($e('Controller::index', 'user_deprecated'), $e('Controller::warn', 'user_warning'), $e('', 'user_notice'));
var_dump(pp_value($m, 'php_errors_total{level="user_deprecated"}'));
/* error slots are not functions */
var_dump(strpos($m, 'php_function_calls_total{name="user_deprecated') === false);
?>
--EXPECT--
string(1) "4"
string(1) "1"
string(1) "1"
string(1) "4"
bool(true)
