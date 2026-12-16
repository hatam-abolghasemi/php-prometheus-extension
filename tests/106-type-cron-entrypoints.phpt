--TEST--
type = cron: commands are entrypoints with nothing else set (Symfony Console execute and __invoke, Artisan handle); other classes' methods of those names are not
--INI--
php_prometheus.enable=1
php_prometheus.type=cron
php_prometheus.linger=0
php_prometheus.listen=127.0.0.1:19929
--FILE--
<?php
namespace App\Command {
class Report { public function execute() { return 1; } }
class Invokable { public function __invoke() { return 2; } }
}
namespace App\Console\Commands {
class Send { public function handle() { return 3; } }
}
namespace App\Service {
class Mailer { public function execute() { return 4; } public function handle() { return 5; } }
}
namespace {
require __DIR__ . '/pp.inc';
(new App\Command\Report)->execute();
(new App\Command\Invokable)();
(new App\Console\Commands\Send)->handle();
(new App\Service\Mailer)->execute();
(new App\Service\Mailer)->handle();
$m = pp_scrape(19929);
var_dump(pp_ep_calls($m, 'App\\\\Command\\\\Report::execute'));
var_dump(pp_ep_calls($m, 'App\\\\Command\\\\Invokable::__invoke'));
var_dump(pp_ep_calls($m, 'App\\\\Console\\\\Commands\\\\Send::handle'));
var_dump(pp_value($m, 'php_entrypoint_calls_total{entrypoint="App\\\\Service\\\\Mailer::execute"}'));
var_dump(ini_get('php_prometheus.entrypoints'));
}
?>
--EXPECT--
int(1)
int(1)
int(1)
NULL
string(77) "App\Command\*::execute,App\Command\*::__invoke,App\Console\Commands\*::handle"
