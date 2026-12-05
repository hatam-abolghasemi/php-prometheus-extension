--TEST--
Entrypoints: a controller outside the app's code is an entrypoint without a function series, and no one's parent
--INI--
php_prometheus.enable=1
php_prometheus.function_metrics=1
; counts as each call ends, so a scrape mid-request sees them
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19837
php_prometheus.mode=leaf
php_prometheus.functions=app
php_prometheus.entrypoint_callers="App\Kernel::handleRaw"
php_prometheus.entrypoint_histogram=1
--FILE--
<?php
namespace App {
    function app_work() { static $n = 0; return ++$n; } /* a side effect: opcache drops calls to constant functions */
    class Kernel { public function handleRaw($c) { return $c(); } }
    class Middleware { public function handle($k, $c) { return $k->handleRaw($c); } }
}
namespace {
    require __DIR__ . '/pp.inc';
    require __DIR__ . '/fixtures/vendor/acme/controller.php';
    function app_work() { return \App\app_work(); }
    $ctl = new \Acme\ErrorController;
    (new \App\Middleware)->handle(new \App\Kernel, [$ctl, 'show']);
    (new \App\Middleware)->handle(new \App\Kernel, [$ctl, 'show']);
    $m = pp_scrape(19837);
    var_dump(pp_ep_calls($m, 'Acme\\\\ErrorController::show'));
    var_dump(pp_ep($m, 'duration_seconds_total', 'Acme\\\\ErrorController::show') >= 0.006);
    /* no function series for the excluded controller */
    var_dump(pp_calls($m, 'Acme\\\\ErrorController::show'));
    /* leaf mode: Middleware::handle called app_work through the (transparent)
     * controller, so it is not a leaf and has no series; App\app_work is */
    var_dump(pp_calls($m, 'App\\\\Middleware::handle'), pp_calls($m, 'App\\\\app_work'));
    var_dump((int) pp_value($m, 'php_entrypoint_duration_seconds_histogram_count{entrypoint="Acme\\\\ErrorController::show"}'));
}
?>
--EXPECT--
int(2)
bool(true)
int(0)
int(0)
int(2)
int(2)
