--TEST--
Worker preset: a handler called the way Symfony Messenger calls it (a Closure::fromCallable, unpacked arguments) is an entrypoint named after its method
--SKIPIF--
<?php if (PHP_VERSION_ID < 70100) die('skip Closure::fromCallable needs PHP 7.1'); ?>
--INI--
php_prometheus.enable=1
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19873
php_prometheus.entrypoint_callers="Symfony\Component\Messenger\Middleware\HandleMessageMiddleware::handle,Symfony\Component\Messenger\Middleware\HandleMessageMiddleware::callHandler"
--FILE--
<?php
/* the call shapes of HandleMessageMiddleware: callHandler() from 6.2, handle() up to 6.1
 * (without its object types: this runs on PHP 7.1) */
namespace Symfony\Component\Messenger\Middleware {
class HandleMessageMiddleware {
    public function callHandler(callable $handler, $message) { $arguments = [$message]; return $handler(...$arguments); }
    public function handle($message, callable $handler) { return $handler($message); }
}
}
namespace App\MessageHandler {
class SendMail { public function __invoke($m) { return \mt_rand(); } }
class Resize { public function onResize($m) { return \mt_rand(); } }   /* #[AsMessageHandler(method: 'onResize')] */
}
namespace {
require __DIR__ . '/pp.inc';
$mw = new Symfony\Component\Messenger\Middleware\HandleMessageMiddleware;
$mw->callHandler(Closure::fromCallable(new App\MessageHandler\SendMail), new stdClass);
$mw->callHandler(Closure::fromCallable([new App\MessageHandler\Resize, 'onResize']), new stdClass);
$mw->handle(new stdClass, Closure::fromCallable(new App\MessageHandler\SendMail));
$m = pp_scrape(19873);
var_dump(pp_ep_calls($m, 'App\\\\MessageHandler\\\\SendMail::__invoke'));
var_dump(pp_ep_calls($m, 'App\\\\MessageHandler\\\\Resize::onResize'));
var_dump(str_contains($m, 'entrypoint="{closure}'));
}
?>
--EXPECT--
int(2)
int(1)
bool(false)
