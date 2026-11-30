<?php
function acme_path(string $s): string { return dirname($s) . '/' . substr($s, 0, 3); }
