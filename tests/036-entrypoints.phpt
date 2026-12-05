--TEST--
Entrypoints: a function called by entrypoint_callers, past internal and passthrough frames, gets inclusive series of its own
--INI--
php_prometheus.enable=1
php_prometheus.function_metrics=1
; counts as each call ends, so a scrape mid-request sees them
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19836
php_prometheus.mode=self
php_prometheus.entrypoint_callers="Kernel::handleRaw,Router::dispatch,Router::direct"
php_prometheus.app_constructors=1
php_prometheus.entrypoint_passthrough="*::callAction"
--FILE--
<?php
require __DIR__ . '/pp.inc';
function helper($n) { usleep(2000); return $n; }
class Controller {
    public function index() { return helper(3); }
    public function boom() { throw new RuntimeException('no'); }
    public function viaAction() { return helper(1); }
    public function callAction($method, $args) { return call_user_func_array([$this, $method], $args); }
    public function forward() { return (new Kernel)->handleRaw([$this, 'index']); }
}
class Event { public $n; public function __construct() { $this->n = 1; } }
class Kernel {
    /* through an internal frame, as Symfony up to 3.4 does; the dispatcher's
     * own calls (a constructor, a method of its own) are not entrypoints */
    public function handleRaw($c) { new Event; return $this->filter(call_user_func_array($c, [])); }
    private function filter($r) { return $r; }
    public function direct($c) { return $c(); }
}
class Router {
    /* through a passthrough, as Laravel's callAction */
    public function dispatch($ctl, $method) { return $ctl->callAction($method, []); }
    /* a method name decided at runtime, as Laravel 11+ without callAction */
    public function direct($ctl, $method) { return $ctl->{$method}(); }
}
$k = new Kernel; $ctl = new Controller;
$k->handleRaw([$ctl, 'index']);
$k->handleRaw([$ctl, 'index']);
try { $k->handleRaw([$ctl, 'boom']); } catch (RuntimeException $e) {}
(new Router)->dispatch($ctl, 'viaAction');
(new Router)->direct($ctl, 'viaAction');
$k->direct([$ctl, 'index']);                       /* not a dispatcher: not an entrypoint */
$k->handleRaw(function () { return helper(1); });  /* a closure route */
$k->handleRaw([$ctl, 'forward']);                  /* a sub-request: both are entrypoints */
$m = pp_scrape(19836);
var_dump(pp_ep_calls($m, 'Controller::index'), pp_ep_calls($m, 'Controller::boom', 'exception'));
var_dump(pp_ep_calls($m, 'Controller::viaAction'), pp_ep_calls($m, 'Controller::callAction'));
var_dump(pp_ep_calls($m, 'Controller::forward'), pp_ep_calls($m, 'Kernel::handleRaw'));
var_dump(pp_ep_calls($m, 'Kernel::filter'), pp_ep_calls($m, 'Event::__construct'));
var_dump((bool) preg_match('/^php_entrypoint_calls_total\{entrypoint="\{closure\}@[^"]+",status="ok"\} 1$/m', $m));
/* inclusive whatever the mode: three calls of index, 2 ms each */
var_dump(pp_ep($m, 'duration_seconds_total', 'Controller::index') >= 0.006);
var_dump(pp_ep($m, 'duration_seconds_total', 'Controller::forward') >= 0.002);
/* the function's own series stay in self mode: index itself does almost nothing */
var_dump((float) pp_value($m, 'php_function_duration_seconds_total{name="Controller::index"}') < 0.002);
var_dump(pp_ep($m, 'cpu_seconds_total', 'Controller::index') !== null);
var_dump(pp_ep($m, 'memory_peak_bytes_total', 'Controller::index') !== null);
var_dump(pp_ep($m, 'duration_seconds', 'Controller::index') !== null);
var_dump(strpos($m, 'php_entrypoint_duration_seconds_histogram') === false);
?>
--EXPECT--
int(3)
int(1)
int(2)
int(0)
int(1)
int(0)
int(0)
int(0)
bool(true)
bool(true)
bool(true)
bool(true)
bool(true)
bool(true)
bool(true)
bool(true)
