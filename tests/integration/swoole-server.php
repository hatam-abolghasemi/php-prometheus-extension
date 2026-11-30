<?php
/* Swoole HTTP server, 2 worker processes forked by the manager. */
function handle() { static $n = 0; return ++$n; }
$s = new Swoole\Http\Server('127.0.0.1', (int) $argv[1], SWOOLE_PROCESS);
$s->set(['worker_num' => 2, 'log_level' => SWOOLE_LOG_WARNING]);
$s->on('request', function ($req, $res) { handle(); $res->end('ok'); });
$s->start();
