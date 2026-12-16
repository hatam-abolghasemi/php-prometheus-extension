--TEST--
type = cron: entrypoints written in php.ini replace the preset, an empty one too
--SKIPIF--
<?php if (!function_exists('proc_open') || !is_readable('/proc/self/maps')) die('skip proc_open and /proc'); ?>
--INI--
php_prometheus.enable=0
--FILE--
<?php
require __DIR__ . '/pp.inc';
$classes = 'namespace App\Command { class Report { function execute() { return 1; } } }'
    . ' namespace Custom { class Job { function run() { return 2; } } }'
    . ' namespace { (new App\Command\Report)->execute(); (new Custom\Job)->run(); }';
foreach ([19931 => 'Custom\*::run', 19932 => ''] as $port => $value) {
    pp_child($classes, ['type' => 'cron', 'linger' => 30, 'listen' => "127.0.0.1:$port", 'entrypoints' => $value], $p);
    $m = pp_scrape_run_end($port);
    proc_terminate($p);
    proc_close($p);
    var_dump(pp_ep_calls($m, 'App\\\\Command\\\\Report::execute'), pp_ep_calls($m, 'Custom\\\\Job::run'));
}
?>
--EXPECT--
int(0)
int(1)
int(0)
int(0)
