<?php
function work(int $i) { static $n = 0; return $n += $i; }
function handle() { work(1); return json_encode(['ok' => true]); }
echo handle();
