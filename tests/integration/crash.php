<?php
/* fpm.sh: a call through __call, which must work, then a worker that dies on a signal */
class Magic { function __call($m, $a) { return $m; } }
class Crash { function now() { posix_kill(getmypid(), 11); usleep(100000); } }
if ((new Magic)->hello() !== 'hello') { exit(1); }
if (($_SERVER['QUERY_STRING'] ?? '') === 'kind=crash') { (new Crash)->now(); }
