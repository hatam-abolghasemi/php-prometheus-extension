--TEST--
Named entrypoints: a function matching php_prometheus.entrypoints is an entrypoint whoever calls it, with retained memory
--INI--
php_prometheus.enable=1
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19884
php_prometheus.entrypoint_callers=
php_prometheus.entrypoints="App\Command\*::execute,App\Handler\*::__invoke"
--FILE--
<?php
namespace App\Command { class Import {
    public $kept = [];
    /* called by a fixed name, as Symfony Console's Command::run does */
    public function execute($n) { $this->kept[] = str_repeat('x', 100000); \App\helper(); return $n; }
} }
namespace App\Handler { class Mail {
    public function __invoke() { throw new \RuntimeException('no'); }
} }
namespace App { function helper() { usleep(1000); } class Runner {
    public function run($c, $n) { return $c->execute($n); }
} }
namespace {
require __DIR__ . '/pp.inc';
$cmd = new App\Command\Import;
(new App\Runner)->run($cmd, 1);
(new App\Runner)->run($cmd, 2);
$cmd->execute(3);                      /* from top-level code: still one */
try { (new App\Handler\Mail)(); } catch (RuntimeException $e) {}
$m = pp_scrape(19884);
var_dump(pp_ep_calls($m, 'App\\\\Command\\\\Import::execute'));
var_dump(pp_ep_calls($m, 'App\\\\Handler\\\\Mail::__invoke', 'exception'));
var_dump(pp_ep_calls($m, 'App\\\\Runner::run'), pp_ep_calls($m, 'App\\\\helper'));
/* three calls, each keeps 100 kB */
var_dump(pp_ep($m, 'memory_retained_bytes_total', 'App\\\\Command\\\\Import::execute') >= 300000);
var_dump(pp_ep($m, 'duration_seconds_total', 'App\\\\Command\\\\Import::execute') >= 0.003);
var_dump(str_contains($m, '# TYPE php_entrypoint_memory_retained_bytes_total counter'));
}
?>
--EXPECT--
int(3)
int(1)
int(0)
int(0)
bool(true)
bool(true)
bool(true)
