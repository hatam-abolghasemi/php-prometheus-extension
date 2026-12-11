--TEST--
php_entrypoint_function_calls_total: observed calls made during each entrypoint call, a nested entrypoint's in the outer one too
--INI--
php_prometheus.enable=1
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19865
php_prometheus.entrypoint_callers=
php_prometheus.entrypoints="App\Job\*::handle"
--FILE--
<?php
namespace App { function helper() { return \mt_rand(); } }  /* not a constant: opcache would inline it */
namespace App\Job {
class Sub { public function handle() { \App\helper(); \App\helper(); } }
class Main {
    public function handle() {
        for ($i = 0; $i < 5; $i++) { \App\helper(); }
        (new Sub)->handle();        /* 1 call, plus its 2 */
    }
}
}
namespace {
require __DIR__ . '/pp.inc';
(new App\Job\Main)->handle();
(new App\Job\Main)->handle();
\App\helper();                      /* outside any entrypoint */
$m = pp_scrape(19865);
var_dump(pp_ep_calls($m, 'App\\\\Job\\\\Main::handle'), pp_ep($m, 'function_calls_total', 'App\\\\Job\\\\Main::handle'));
var_dump(pp_ep_calls($m, 'App\\\\Job\\\\Sub::handle'), pp_ep($m, 'function_calls_total', 'App\\\\Job\\\\Sub::handle'));
var_dump(str_contains($m, '# TYPE php_entrypoint_function_calls_total counter'));
}
?>
--EXPECT--
int(2)
float(16)
int(2)
float(4)
bool(true)
