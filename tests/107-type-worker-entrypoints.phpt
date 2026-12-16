--TEST--
type = worker: Laravel jobs and queued listeners, and Messenger handlers, are entrypoints with nothing else set
--SKIPIF--
<?php if (PHP_VERSION_ID < 70100) die('skip Closure::fromCallable needs PHP 7.1'); ?>
--INI--
php_prometheus.enable=1
php_prometheus.type=worker
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19930
--FILE--
<?php
namespace Symfony\Component\Messenger\Middleware {
class HandleMessageMiddleware {
    public function callHandler(callable $handler, $message) { $arguments = [$message]; return $handler(...$arguments); }
}
}
namespace App\Jobs { class Resize { public function handle() { return 1; } } }
namespace App\Listeners { class Notify { public function handle() { return 2; } } }
namespace App\MessageHandler { class SendMail { public function __invoke($m) { return 3; } } }
namespace App\Service { class Mailer { public function handle() { return 4; } } }
namespace {
require __DIR__ . '/pp.inc';
(new App\Jobs\Resize)->handle();
(new App\Listeners\Notify)->handle();
(new App\Service\Mailer)->handle();
(new Symfony\Component\Messenger\Middleware\HandleMessageMiddleware)->callHandler(Closure::fromCallable(new App\MessageHandler\SendMail), new stdClass);
$m = pp_scrape(19930);
var_dump(pp_ep_calls($m, 'App\\\\Jobs\\\\Resize::handle'));
var_dump(pp_ep_calls($m, 'App\\\\Listeners\\\\Notify::handle'));
var_dump(pp_ep_calls($m, 'App\\\\MessageHandler\\\\SendMail::__invoke'));
var_dump(pp_value($m, 'php_entrypoint_calls_total{entrypoint="App\\\\Service\\\\Mailer::handle"}'));
var_dump(str_contains(ini_get('php_prometheus.entrypoint_callers'), 'HttpKernel::handleRaw'));
}
?>
--EXPECT--
int(1)
int(1)
int(1)
NULL
bool(true)
