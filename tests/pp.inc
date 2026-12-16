<?php
/* Shared helpers: scrape this process group's own listener over HTTP. */

/* PHP 7.4: the PHP 8 string functions the tests use (these get observed as
 * user functions there, but are mostly called after the scrape) */
if (!function_exists('str_contains')) {
    function str_contains(string $h, string $n): bool { return $n === '' || strpos($h, $n) !== false; }
    function str_starts_with(string $h, string $n): bool { return strncmp($h, $n, strlen($n)) === 0; }
    function str_ends_with(string $h, string $n): bool { return $n === '' || substr($h, -strlen($n)) === $n; }
}
/* Waits until the port is listening, without connecting: a refused connection
 * raises a warning, which php_errors_total would count even under @. */
function pp_wait_listen(int $port)
{
    $hex = sprintf(':%04X ', $port);
    /* without IPv6 there is no tcp6 (reading it would count a warning too);
     * without /proc at all (macOS), fall back to retrying the connection */
    $files = array_values(array_filter(['/proc/net/tcp', '/proc/net/tcp6'], 'is_readable'));
    if (!$files) {
        return;
    }
    for ($i = 0; $i < 150; $i++) {
        foreach ($files as $f) {
            $t = @file_get_contents($f);
            if ($t === false) {
                continue;
            }
            foreach (explode("\n", $t) as $line) {
                $c = preg_split('/\s+/', trim($line));
                if (isset($c[3]) && $c[3] === '0A' && substr($c[1] . ' ', -strlen($hex)) === $hex) {
                    return; /* 0A: LISTEN */
                }
            }
        }
        usleep(20000);
    }
}

function pp_scrape(int $port, string $path = '/metrics', array $headers = [], &$status = null): string
{
    pp_wait_listen($port);
    $ctx = stream_context_create(['http' => ['ignore_errors' => true, 'header' => $headers, 'timeout' => 5]]);
    for ($i = 0; $i < 150; $i++) {
        $fp = @fopen("http://127.0.0.1:$port$path", 'r', false, $ctx);
        if ($fp !== false) {
            /* the status line from the stream's metadata: works on every PHP version */
            $status = (int) explode(' ', stream_get_meta_data($fp)['wrapper_data'][0])[1];
            $body = stream_get_contents($fp);
            fclose($fp);
            return $body;
        }
        usleep(20000); /* the listener binds right after startup */
    }
    return '';
}

/* metric{a="x",b="y"} -> [metric, [a => x, b => y]], labels as written (escaped) */
function pp_parse(string $series): array
{
    $brace = strpos($series, '{');
    if ($brace === false) {
        return [$series, []];
    }
    preg_match_all('/(\w+)="((?:[^"\\\\]|\\\\.)*)"/', substr($series, $brace), $m, PREG_SET_ORDER);
    $labels = [];
    foreach ($m as $l) {
        $labels[$l[1]] = $l[2];
    }
    return [substr($series, 0, $brace), $labels];
}

/* The value of the first series of that metric carrying at least those labels:
 * pp_value($m, 'php_function_calls_total{name="f",status="ok"}') also finds
 * php_function_calls_total{name="f",category="other",status="ok"}. */
/* the series value as written, or null */
function pp_value(string $text, string $series)
{
    list($metric, $want) = pp_parse($series);
    foreach (explode("\n", $text) as $line) {
        $sp = strrpos($line, ' ');
        if ($sp === false || $line[0] === '#') {
            continue;
        }
        list($lm, $have) = pp_parse(substr($line, 0, $sp));
        if ($lm === $metric && array_intersect_assoc($want, $have) == $want && (count($want) || !count($have))) {
            return substr($line, $sp + 1);
        }
    }
    return null;
}

function pp_calls(string $text, string $name, string $status = 'ok'): int
{
    return (int) pp_value($text, "php_function_calls_total{name=\"$name\",status=\"$status\"}");
}

function pp_ep_calls(string $text, string $entrypoint, string $status = 'ok'): int
{
    return (int) pp_value($text, "php_entrypoint_calls_total{entrypoint=\"$entrypoint\",status=\"$status\"}");
}

/* a php_entrypoint_* series' value, as a float (seconds or bytes) */
function pp_ep(string $text, string $metric, string $entrypoint)
{
    $v = pp_value($text, "php_entrypoint_{$metric}{entrypoint=\"$entrypoint\"}");
    return $v === null ? null : (float) $v;
}

/* needs php_prometheus.duration_histogram=1 */
function pp_count(string $text, string $name): int
{
    return (int) pp_value($text, "php_function_duration_seconds_histogram_count{name=\"$name\"}");
}

function pp_sum(string $text, string $name): float
{
    return (float) pp_value($text, "php_function_duration_seconds_total{name=\"$name\"}");
}

/* the sum of every series of that metric carrying at least those labels */
function pp_total(string $text, string $series): float
{
    list($metric, $want) = pp_parse($series);
    $sum = 0.0;
    foreach (explode("\n", $text) as $line) {
        $sp = strrpos($line, ' ');
        if ($sp === false || $line === '' || $line[0] === '#') {
            continue;
        }
        list($lm, $have) = pp_parse(substr($line, 0, $sp));
        if ($lm === $metric && array_intersect_assoc($want, $have) == $want) {
            $sum += (float) substr($line, $sp + 1);
        }
    }
    return $sum;
}

/* how many series of that metric carry at least those labels */
function pp_series_count(string $text, string $series): int
{
    list($metric, $want) = pp_parse($series);
    $n = 0;
    foreach (explode("\n", $text) as $line) {
        $sp = strrpos($line, ' ');
        if ($sp === false || $line === '' || $line[0] === '#') {
            continue;
        }
        list($lm, $have) = pp_parse(substr($line, 0, $sp));
        if ($lm === $metric && array_intersect_assoc($want, $have) == $want) {
            $n++;
        }
    }
    return $n;
}

/* A CLI child with this extension loaded, the way a cron runs: no php.ini, php_prometheus.enable=1 and the
 * given settings. $p receives the process. $env: variables set for it ("RR_MODE=http" and the like). */
function pp_child(string $code, array $ini, &$p, string $env = '')
{
    preg_match('~\S*php_prometheus\.so~', file_get_contents('/proc/self/maps'), $so);
    $args = [PHP_BINARY, '-n', '-d', 'extension=' . $so[0], '-d', 'php_prometheus.enable=1'];
    foreach ($ini as $k => $v) {
        $args[] = '-d';
        $args[] = "php_prometheus.$k=$v";
    }
    $args[] = '-r';
    $args[] = $code;
    /* a string command: proc_open takes an array only from PHP 7.4 */
    $p = proc_open(($env === '' ? '' : $env . ' ') . 'exec ' . implode(' ', array_map('escapeshellarg', $args)), [], $pipes);
}

/* The child's exit code once it has ended, or null if it still runs after $seconds. */
function pp_exit_code($p, float $seconds)
{
    $until = microtime(true) + $seconds;
    while (microtime(true) < $until) {
        $st = proc_get_status($p);
        if (!$st['running']) {
            return (int) $st['exitcode'];
        }
        usleep(20000);
    }
    return null;
}

/* Scrapes the child's port until its run has ended (php_run_exit_code is there), at most 10 s; the last scrape. */
function pp_scrape_run_end(int $port): string
{
    $until = microtime(true) + 10;
    do {
        usleep(50000);
        $m = pp_scrape($port);
    } while (pp_value($m, 'php_run_exit_code') === null && microtime(true) < $until);
    return $m;
}

