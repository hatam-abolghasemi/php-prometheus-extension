<?php
/* PHP 8 only (bailout.php): an attribute's constructor calls an observed
 * function while another observed call is open, then the request runs out
 * of memory inside it. */
#[Attribute]
class Marker { public $v; public function __construct($v) { $this->v = helper($v); hog(); } }
#[Marker('a')]
class Target {}
function outer() { return (new ReflectionClass(Target::class))->getAttributes()[0]->newInstance(); }
outer();
