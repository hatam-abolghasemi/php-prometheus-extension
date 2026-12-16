/*
 * What runs the code and what the application is built on, for the labels of
 * php_prometheus_info. Reporting only: nothing here chooses what is measured
 * or how (docs/design.md, 1), and nothing runs application code.
 *
 * The process manager comes from the SAPI at startup. The framework is the
 * first of a short list whose main class is already loaded when a request
 * ends: the class table is read, never autoloaded, so a class that was not
 * used is not found and nothing is loaded for the sake of a label.
 */
#include <stdlib.h>
#include <string.h>

#include "php.h"
#include "SAPI.h"

#include "pp.h"

/* the SAPI's own name, for the ones that are known by another */
static const struct { const char *sapi; const char *name; } managers[] = {
	{"fpm-fcgi", "php-fpm"},
	{"apache2handler", "apache"},
	{"apache2filter", "apache"},
	{"cgi-fcgi", "fastcgi"},
	{"cli-server", "cli-server"},
	{"frankenphp", "frankenphp"},
	{"litespeed", "litespeed"},
};

void pp_detect_process_manager(void)
{
	const char *name = sapi_module.name ? sapi_module.name : "";
	for (size_t k = 0; k < sizeof(managers) / sizeof(managers[0]); k++) {
		if (!strcmp(name, managers[k].sapi)) {
			name = managers[k].name;
			break;
		}
	}
	/* RoadRunner starts its workers as CLI processes and sets RR_MODE for them */
	if (!strcmp(name, "cli") && getenv("RR_MODE")) {
		name = "roadrunner";
	}
	snprintf(pp_cfg.process_manager, sizeof(pp_cfg.process_manager), "%s", name);
	for (char *p = pp_cfg.process_manager; *p; p++) {
		if (!((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || *p == '-' || *p == '_')) {
			*p = '_';
		}
	}
}

/* More specific classes first: a framework built on another one's components
 * loads those too. Class names are lowercase, as the class table keys them.
 * version: the class constant that holds it, where the framework has one. */
static const struct { const char *class_lc; const char *name; const char *version; } frameworks[] = {
	{"drupal",                               "drupal",      "VERSION"},
	{"illuminate\\foundation\\application",  "laravel",     "VERSION"},
	{"codeigniter\\codeigniter",             "codeigniter", "CI_VERSION"},
	{"cake\\http\\baseapplication",          "cakephp",     NULL},
	{"laminas\\mvc\\application",            "laminas",     NULL},
	{"mezzio\\application",                  "mezzio",      NULL},
	{"slim\\app",                            "slim",        "VERSION"},
	{"yii",                                  "yii",         NULL},
	{"symfony\\component\\httpkernel\\kernel", "symfony",   "VERSION"},
};

/* a plain string constant of a loaded class, or NULL: never evaluates anything */
static const char *class_string_const(const zend_class_entry *ce, const char *name)
{
#if PHP_VERSION_ID >= 70100
	const zend_class_constant *cc = zend_hash_str_find_ptr(&ce->constants_table, name, strlen(name));
	const zval *v = cc ? &cc->value : NULL;
#else
	const zval *v = zend_hash_str_find(&ce->constants_table, name, strlen(name));
#endif
	return v && Z_TYPE_P(v) == IS_STRING ? Z_STRVAL_P(v) : NULL;
}

/* the characters of a version or a name; anything else would need escaping in a label */
static void label_copy(char *to, size_t cap, const char *from)
{
	size_t n = 0;
	for (; from && *from && n + 1 < cap; from++, n++) {
		char ch = *from;
		to[n] = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9')
			|| ch == '.' || ch == '-' || ch == '_' || ch == '+' ? ch : '_';
	}
	to[n] = 0;
}

/* a few request ends per thread: the classes are loaded by the first request that uses the framework */
#define PP_FW_TRIES 16

void pp_detect_framework(void)
{
	if (__atomic_load_n(&pp_hdr->fw_state, __ATOMIC_ACQUIRE) == 2 || PPG(fw_tries) >= PP_FW_TRIES) {
		return;
	}
	PPG(fw_tries)++;
	for (size_t k = 0; k < sizeof(frameworks) / sizeof(frameworks[0]); k++) {
		const zend_class_entry *ce = zend_hash_str_find_ptr(CG(class_table), frameworks[k].class_lc,
			strlen(frameworks[k].class_lc));
		if (!ce) {
			continue;
		}
#ifdef ZEND_ACC_LINKED
		if (!(ce->ce_flags & ZEND_ACC_LINKED)) {
			continue; /* declared, not linked yet: its constants are not there */
		}
#endif
		uint32_t zero = 0;
		if (!__atomic_compare_exchange_n(&pp_hdr->fw_state, &zero, 1, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
			return; /* another thread is writing it */
		}
		label_copy(pp_hdr->framework, sizeof(pp_hdr->framework), frameworks[k].name);
		label_copy(pp_hdr->framework_version, sizeof(pp_hdr->framework_version),
			frameworks[k].version ? class_string_const(ce, frameworks[k].version) : NULL);
		__atomic_store_n(&pp_hdr->fw_state, 2, __ATOMIC_RELEASE);
		return;
	}
}
