--TEST--
memory_limit reached inside the extension's own curl_getinfo(): PHP's fatal error, not an endless loop
--SKIPIF--
<?php if (!function_exists('curl_init') || !function_exists('proc_open')) die('skip curl and proc_open'); if (PHP_VERSION_ID >= 70400 && getenv('USE_ZEND_ALLOC') === '0') die('skip needs the Zend allocator'); ?>
--INI--
php_prometheus.enable=0
--FILE--
<?php
require __DIR__ . '/pp.inc';
$srv = proc_open('exec ' . escapeshellarg(PHP_BINARY) . ' -n ' . escapeshellarg(__DIR__ . '/fixtures/keepalive.php') . ' 19936',
    [['pipe', 'r'], ['file', '/dev/null', 'w'], ['file', '/dev/null', 'w']], $pipes);
pp_wait_listen(19936);
/* the callback fills the heap up to its limit while the body arrives */
$code = <<<'CODE'
class Api {
    public $keep;
    function get() {
        $ch = curl_init("http://127.0.0.1:19936/"); $this->keep = new SplFixedArray(60000); $n = 0;
        curl_setopt($ch, CURLOPT_WRITEFUNCTION, function ($c, $d) use (&$n) {
            $r = memory_get_usage(true);
            while (memory_get_usage(true) === $r) { $this->keep[$n++] = str_repeat("x", 4000); }
            for ($i = 0; $i < 510; $i++) { $this->keep[$n++] = str_repeat("x", 4000); }
            ini_set("memory_limit", (string) memory_get_usage(true));
            return strlen($d);
        });
        curl_exec($ch);
    }
}
(new Api)->get();
CODE;
$out = __DIR__ . '/113-fatal-in-own-call.out';
pp_child($code, ['listen' => '', 'function_hook' => 'execute', 'connections' => 1], $p, '>' . escapeshellarg($out) . ' 2>&1');
for ($i = 0; $i < 500 && ($st = proc_get_status($p)) && $st['running']; $i++) {
    usleep(20000);
}
if ($st['running']) {
    proc_terminate($p, 9);
}
proc_terminate($srv);
/* where exactly the limit is reached depends on the PHP version: the process ends either way */
echo $st['running'] ? "still running\n" : "ended\n";
echo strpos(file_get_contents($out), 'SIG') === false ? "no crash\n" : file_get_contents($out);
?>
--CLEAN--
<?php @unlink(__DIR__ . '/113-fatal-in-own-call.out'); ?>
--EXPECT--
ended
no crash
