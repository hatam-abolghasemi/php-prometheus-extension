--TEST--
Entrypoint exceptions: the class of an exception that escaped an entrypoint, on with any type
--INI--
php_prometheus.enable=1
php_prometheus.type=api
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19863
php_prometheus.entrypoint_callers=
php_prometheus.entrypoints="App\Handler\*::__invoke"
--FILE--
<?php
namespace App\Handler {
    class Pay { public function __invoke($fail) {
        try { throw new \LogicException('caught inside'); } catch (\LogicException $e) {}
        if ($fail === 1) { throw new \RuntimeException('no'); }
        if ($fail === 2) { throw new \App\PaymentDeclined('no'); }
        if ($fail === 3) { throw new class('anon') extends \RuntimeException {}; }
        return 1;
    } }
}
namespace App { class PaymentDeclined extends \DomainException {} }
namespace {
require __DIR__ . '/pp.inc';
$h = new App\Handler\Pay;
foreach ([0, 1, 1, 2, 3] as $f) { try { $h($f); } catch (Exception $e) {} }
$m = pp_scrape(19863);
$ep = 'App\\\\Handler\\\\Pay::__invoke';
var_dump(ini_get('php_prometheus.entrypoint_exceptions'));
var_dump(pp_ep_calls($m, $ep, 'exception'));
var_dump((int) pp_value($m, "php_entrypoint_exceptions_total{entrypoint=\"$ep\",class=\"RuntimeException\"}"));
var_dump((int) pp_value($m, "php_entrypoint_exceptions_total{entrypoint=\"$ep\",class=\"App\\\\PaymentDeclined\"}"));
var_dump((bool) preg_match('/^php_entrypoint_exceptions_total\{entrypoint="[^"]+",class="RuntimeException@anonymous"\} 1$/m', $m));
/* caught inside the call: not counted */
var_dump(str_contains($m, 'class="LogicException"'));
/* not an error level */
var_dump(str_contains($m, 'php_entrypoint_errors_total{entrypoint="' . $ep . '",level="' . "\x1e"));
}
?>
--EXPECT--
string(1) "1"
int(4)
int(2)
int(1)
bool(true)
bool(false)
bool(false)
