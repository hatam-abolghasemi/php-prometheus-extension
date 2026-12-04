<?php
/* A controller in vendor code (excluded with functions=app), like a framework's error controller. */
namespace Acme;

class ErrorController
{
    public function show()
    {
        usleep(3000);
        return \app_work();
    }
}
