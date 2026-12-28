/*
 * php-prometheus-extension: module entry, settings, startup and shutdown.
 *
 * Every setting is PHP_INI_SYSTEM: they shape the shared block and the hooks,
 * which are fixed once MINIT returns. An invalid value logs one startup
 * warning naming the setting and the default is used; PHP startup never fails
 * because of this extension.
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "pp.h"
#include "php_prometheus.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pwd.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "SAPI.h"
#include "ext/standard/info.h"
#include "php_ini.h"

ZEND_DECLARE_MODULE_GLOBALS(php_prometheus)

pp_config pp_cfg;
static bool started;
static pid_t main_pid; /* the process that started PHP: the only one that lingers */

#define DEFAULT_LISTEN  "0.0.0.0:9970"
#define DEFAULT_BUCKETS "0.00005,0.0001,0.00025,0.0005,0.001,0.0025,0.005,0.01,0.025,0.05,0.1,0.25,0.5,1"
#define DEFAULT_EXCLUDE_PATHS "*/vendor/*,*/var/cache/*"
#define DEFAULT_ENTRYPOINT_CALLERS "Symfony\\Component\\HttpKernel\\HttpKernel::handleRaw"
#define DEFAULT_ENTRYPOINT_LABEL_CATEGORIES "db,cache,http"
/* type = worker: Symfony HTTP and Messenger handlers, Laravel jobs and queued listeners (docs/entrypoints.md) */
#define WORKER_ENTRYPOINT_CALLERS DEFAULT_ENTRYPOINT_CALLERS \
	",Symfony\\Component\\Messenger\\Middleware\\HandleMessageMiddleware::handle" \
	",Symfony\\Component\\Messenger\\Middleware\\HandleMessageMiddleware::callHandler"
#define WORKER_ENTRYPOINTS "App\\Jobs\\*::handle,App\\Listeners\\*::handle"
/* type = cron: Symfony Console commands, classic and invokable, and Laravel Artisan commands */
#define CRON_ENTRYPOINTS "App\\Command\\*::execute,App\\Command\\*::__invoke,App\\Console\\Commands\\*::handle"
#define DEFAULT_APP_CATEGORIES "db,cache,http,net,fs,proc,sleep"
#define DEFAULT_EXCLUDE "strlen,count,sizeof,is_*,array_key_exists,in_array,defined,constant,get_class," \
	"spl_object_id,spl_object_hash,func_get_args,method_exists,property_exists,function_exists"

PHP_INI_BEGIN()
	PHP_INI_ENTRY("php_prometheus.enable",          "0",             PHP_INI_SYSTEM, NULL)
	PHP_INI_ENTRY("php_prometheus.log_errors",      "1",             PHP_INI_SYSTEM, NULL)
	PHP_INI_ENTRY("php_prometheus.type",            "",              PHP_INI_SYSTEM, NULL)
	PHP_INI_ENTRY("php_prometheus.listen",          DEFAULT_LISTEN,  PHP_INI_SYSTEM, NULL)
	PHP_INI_ENTRY("php_prometheus.mode",            "self",          PHP_INI_SYSTEM, NULL)
	PHP_INI_ENTRY("php_prometheus.functions",       "app",           PHP_INI_SYSTEM, NULL)
	PHP_INI_ENTRY("php_prometheus.exclude_paths",   DEFAULT_EXCLUDE_PATHS, PHP_INI_SYSTEM, NULL)
	PHP_INI_ENTRY("php_prometheus.app_categories",  DEFAULT_APP_CATEGORIES, PHP_INI_SYSTEM, NULL)
	PHP_INI_ENTRY("php_prometheus.app_constructors", "0",            PHP_INI_SYSTEM, NULL)
	PHP_INI_ENTRY("php_prometheus.include",         "",              PHP_INI_SYSTEM, NULL)
	PHP_INI_ENTRY("php_prometheus.exclude",         DEFAULT_EXCLUDE, PHP_INI_SYSTEM, NULL)
	PHP_INI_ENTRY("php_prometheus.sample_rate",     "1",             PHP_INI_SYSTEM, NULL)
	PHP_INI_ENTRY("php_prometheus.max_functions",   "4096",          PHP_INI_SYSTEM, NULL)
	PHP_INI_ENTRY("php_prometheus.max_stack",       "512",           PHP_INI_SYSTEM, NULL)
	PHP_INI_ENTRY("php_prometheus.buckets",         DEFAULT_BUCKETS, PHP_INI_SYSTEM, NULL)
	PHP_INI_ENTRY("php_prometheus.auth_token_file", "",              PHP_INI_SYSTEM, NULL)
	PHP_INI_ENTRY("php_prometheus.user",            "nobody",        PHP_INI_SYSTEM, NULL)
	PHP_INI_ENTRY("php_prometheus.collect_cpu",     "1",             PHP_INI_SYSTEM, NULL)
	PHP_INI_ENTRY("php_prometheus.collect_memory",  "1",             PHP_INI_SYSTEM, NULL)
	PHP_INI_ENTRY("php_prometheus.collect_sizes",   "1",             PHP_INI_SYSTEM, NULL)
	PHP_INI_ENTRY("php_prometheus.categories",      "",              PHP_INI_SYSTEM, NULL)
	PHP_INI_ENTRY("php_prometheus.duration_histogram", "0",          PHP_INI_SYSTEM, NULL)
	PHP_INI_ENTRY("php_prometheus.category_histogram", "0",          PHP_INI_SYSTEM, NULL)
	PHP_INI_ENTRY("php_prometheus.function_metrics", "0",            PHP_INI_SYSTEM, NULL)
	PHP_INI_ENTRY("php_prometheus.function_series", "10",            PHP_INI_SYSTEM, NULL)
	PHP_INI_ENTRY("php_prometheus.function_categories", "all",       PHP_INI_SYSTEM, NULL)
	PHP_INI_ENTRY("php_prometheus.caller_categories", "",            PHP_INI_SYSTEM, NULL)
	PHP_INI_ENTRY("php_prometheus.run_metrics",     "0",             PHP_INI_SYSTEM, NULL)
	PHP_INI_ENTRY("php_prometheus.linger",          "0",             PHP_INI_SYSTEM, NULL)
	PHP_INI_ENTRY("php_prometheus.linger_until_scraped", "0",        PHP_INI_SYSTEM, NULL)
	PHP_INI_ENTRY("php_prometheus.entrypoint_liveness", "0",         PHP_INI_SYSTEM, NULL)
	PHP_INI_ENTRY("php_prometheus.worker_lifecycle", "0",            PHP_INI_SYSTEM, NULL)
	PHP_INI_ENTRY("php_prometheus.queries",         "0",             PHP_INI_SYSTEM, NULL)
	PHP_INI_ENTRY("php_prometheus.max_queries",     "512",           PHP_INI_SYSTEM, NULL)
	PHP_INI_ENTRY("php_prometheus.query_fingerprint", "0",           PHP_INI_SYSTEM, NULL)
	PHP_INI_ENTRY("php_prometheus.clients",         "auto",          PHP_INI_SYSTEM, NULL)
	PHP_INI_ENTRY("php_prometheus.clients_disabled", "",             PHP_INI_SYSTEM, NULL)
	PHP_INI_ENTRY("php_prometheus.last_duration",   "1",             PHP_INI_SYSTEM, NULL)
	PHP_INI_ENTRY("php_prometheus.gauge_expiry",    "15",            PHP_INI_SYSTEM, NULL)
	PHP_INI_ENTRY("php_prometheus.slot_idle_expiry", "300",         PHP_INI_SYSTEM, NULL)
	PHP_INI_ENTRY("php_prometheus.zero_series",     "0",             PHP_INI_SYSTEM, NULL)
	PHP_INI_ENTRY("php_prometheus.function_hook",   "auto",          PHP_INI_SYSTEM, NULL)
	PHP_INI_ENTRY("php_prometheus.entrypoint_callers",     DEFAULT_ENTRYPOINT_CALLERS,       PHP_INI_SYSTEM, NULL)
	PHP_INI_ENTRY("php_prometheus.entrypoint_passthrough", "",       PHP_INI_SYSTEM, NULL)
	PHP_INI_ENTRY("php_prometheus.entrypoints",            "",       PHP_INI_SYSTEM, NULL)
	PHP_INI_ENTRY("php_prometheus.entrypoint_errors",      "1",      PHP_INI_SYSTEM, NULL)
	PHP_INI_ENTRY("php_prometheus.entrypoint_exceptions",  "0",      PHP_INI_SYSTEM, NULL)
	PHP_INI_ENTRY("php_prometheus.entrypoint_connections", "1",      PHP_INI_SYSTEM, NULL)
	PHP_INI_ENTRY("php_prometheus.entrypoint_histogram",   "0",      PHP_INI_SYSTEM, NULL)
	PHP_INI_ENTRY("php_prometheus.entrypoint_cpu",         "1",      PHP_INI_SYSTEM, NULL)
	PHP_INI_ENTRY("php_prometheus.entrypoint_label_categories", DEFAULT_ENTRYPOINT_LABEL_CATEGORIES,  PHP_INI_SYSTEM, NULL)
	PHP_INI_ENTRY("php_prometheus.max_entrypoints",        "256",    PHP_INI_SYSTEM, NULL)
	PHP_INI_ENTRY("php_prometheus.cpu_min_duration",       "0.001",  PHP_INI_SYSTEM, NULL)
	PHP_INI_ENTRY("php_prometheus.flush_interval",         "1000", PHP_INI_SYSTEM, NULL)
	PHP_INI_ENTRY("php_prometheus.connections",            "1",      PHP_INI_SYSTEM, NULL)
	PHP_INI_ENTRY("php_prometheus.max_targets",            "256",    PHP_INI_SYSTEM, NULL)
	PHP_INI_ENTRY("php_prometheus.connection_targets",     "",       PHP_INI_SYSTEM, NULL)
	PHP_INI_ENTRY("php_prometheus.connection_lifetime",    "1",      PHP_INI_SYSTEM, NULL)
	PHP_INI_ENTRY("php_prometheus.connection_histogram",   "0",      PHP_INI_SYSTEM, NULL)
PHP_INI_END()

/*
 * Decimal digits only, saturating at ULONG_MAX. Not strtoul(): built against
 * glibc 2.38 or newer, strtoul() links to __isoc23_strtoul@GLIBC_2.38, and the
 * extension would no longer load on older systems (Ubuntu 22.04, Debian 12).
 */
static unsigned long parse_ulong(const char *s, char **end)
{
	unsigned long v = 0;
	const char *p = s;
	while (*p >= '0' && *p <= '9') {
		unsigned long d = (unsigned long) (*p - '0');
		v = v > (ULONG_MAX - d) / 10 ? ULONG_MAX : v * 10 + d;
		p++;
	}
	*end = (char *) p;
	return v;
}

static const char *ini(const char *name)
{
	const char *v = zend_ini_string_ex((char *) name, strlen(name), 0, NULL);
	return v ? v : "";
}

/*
 * php_prometheus.type: the settings each workload type changes from the
 * built-in defaults. A setting written in php.ini (or with -d) wins over its
 * type's value, even when it is written with the built-in value: the raw ini
 * is read with cfg_get_entry(), which only has what was written. The type's
 * value replaces the entry's value before the settings are read, so ini_get()
 * and phpinfo() show what runs.
 */
enum { PP_TYPE_NONE, PP_TYPE_API, PP_TYPE_WORKER, PP_TYPE_CRON, PP_NTYPES };
static const char *type_names[PP_NTYPES] = {"", "api", "worker", "cron"};
static const struct { const char *name; const char *v[PP_NTYPES]; } type_defaults[] = {
	/*                                    none  api   worker cron */
	{"php_prometheus.function_metrics", {NULL, "top", "1",  "1"}},
	{"php_prometheus.function_categories", {NULL, "other", "other", "other"}},
	{"php_prometheus.entrypoint_label_categories", {NULL, "", "", ""}},
	{"php_prometheus.caller_categories", {NULL, "db,cache,http", "db,cache,http", "db,cache,http"}},
	{"php_prometheus.entrypoint_exceptions", {NULL, "1", "1", "1"}},
	{"php_prometheus.entrypoint_callers", {NULL, NULL, WORKER_ENTRYPOINT_CALLERS, NULL}},
	{"php_prometheus.entrypoints",     {NULL, NULL, WORKER_ENTRYPOINTS, CRON_ENTRYPOINTS}},
	{"php_prometheus.entrypoint_liveness", {NULL, NULL, "1", NULL}},
	{"php_prometheus.queries",          {NULL, "1",  "1",   "1"}},
	{"php_prometheus.worker_lifecycle", {NULL, "1",  "1",   NULL}},
	{"php_prometheus.run_metrics",      {NULL, NULL, NULL,  "1"}},
	{"php_prometheus.linger",           {NULL, NULL, NULL,  "45"}},
	{"php_prometheus.linger_until_scraped", {NULL, NULL, NULL, "1"}},
	{"php_prometheus.flush_interval",   {NULL, NULL, NULL,  "0"}},
	{"php_prometheus.gauge_expiry",     {NULL, NULL, NULL,  "0"}},
	{"php_prometheus.slot_idle_expiry", {NULL, NULL, NULL,  "0"}},
};
#define PP_NTYPE_DEFAULTS (sizeof(type_defaults) / sizeof(type_defaults[0]))
static bool type_set[PP_NTYPE_DEFAULTS]; /* the type's value is in use */

static void bad(const char *name, const char *value, const char *expected, const char *dflt)
{
	php_error_docref(NULL, E_WARNING, "%s: invalid value \"%s\", expected %s; using %s",
		name, value, expected, dflt);
}

static bool ini_bool(const char *name, bool dflt)
{
	const char *v = ini(name);
	if (!strcasecmp(v, "1") || !strcasecmp(v, "on") || !strcasecmp(v, "yes") || !strcasecmp(v, "true")) {
		return true;
	}
	if (!*v || !strcasecmp(v, "0") || !strcasecmp(v, "off") || !strcasecmp(v, "no") || !strcasecmp(v, "false")) {
		return false;
	}
	bad(name, v, "a boolean", dflt ? "1" : "0");
	return dflt;
}

static uint32_t ini_uint(const char *name, uint32_t lo, uint32_t hi, uint32_t dflt)
{
	const char *v = ini(name);
	char *end;
	unsigned long n = parse_ulong(v, &end);
	if (!*v || *end || n < lo || n > hi) {
		char want[64], d[16];
		snprintf(want, sizeof(want), "an integer from %u to %u", lo, hi);
		snprintf(d, sizeof(d), "%u", dflt);
		bad(name, v, want, d);
		return dflt;
	}
	return (uint32_t) n;
}

static bool written(const char *name)
{
	return cfg_get_entry((char *) name, strlen(name)) != NULL;
}

static void apply_type(void)
{
	const char *v = ini("php_prometheus.type");
	int t = PP_TYPE_NONE;
	for (int k = 1; k < PP_NTYPES; k++) {
		if (!strcmp(v, type_names[k])) {
			t = k;
		}
	}
	if (*v && t == PP_TYPE_NONE) {
		bad("php_prometheus.type", v, "api, worker or cron", "none");
	}
	snprintf(pp_cfg.type, sizeof(pp_cfg.type), "%s", type_names[t]);
	memset(type_set, 0, sizeof(type_set));
	for (size_t k = 0; k < PP_NTYPE_DEFAULTS; k++) {
		const char *tv = type_defaults[k].v[t];
		const char *name = type_defaults[k].name;
		if (!tv || written(name)) {
			continue;
		}
		zend_ini_entry *e = zend_hash_str_find_ptr(EG(ini_directives), name, strlen(name));
		if (!e) {
			continue;
		}
		zend_string *old = e->value;
		e->value = zend_new_interned_string(zend_string_init(tv, strlen(tv), 1));
		if (old) {
			zend_string_release(old);
		}
		type_set[k] = true;
	}
}

/* 0, 1, or top: a slot per function, series for the top ones only */
static void parse_function_metrics(void)
{
	const char *v = ini("php_prometheus.function_metrics");
	pp_cfg.function_series = 0;
	if (!strcmp(v, "top")) {
		pp_cfg.function_metrics = true;
		pp_cfg.function_series = ini_uint("php_prometheus.function_series", 1, 1000, 10);
		return;
	}
	if (!strcasecmp(v, "1") || !strcasecmp(v, "on") || !strcasecmp(v, "yes") || !strcasecmp(v, "true")) {
		pp_cfg.function_metrics = true;
	} else if (!*v || !strcasecmp(v, "0") || !strcasecmp(v, "off") || !strcasecmp(v, "no") || !strcasecmp(v, "false")) {
		pp_cfg.function_metrics = false;
	} else {
		bad("php_prometheus.function_metrics", v, "0, 1 or top", "0");
		pp_cfg.function_metrics = false;
	}
}

/* all, or a list of categories (other is one); an unknown name falls back to
 * all, since pp_cat_list's fallback (none) would drop every function series */
static void parse_function_categories(void)
{
	const char *v = ini("php_prometheus.function_categories");
	if (!strcmp(v, "all")) {
		pp_cfg.fn_cats = UINT32_MAX;
	} else if (pp_cat_mask(v, &pp_cfg.fn_cats) == FAILURE) {
		bad("php_prometheus.function_categories", v, "\"all\" or a comma-separated list of categories", "\"all\"");
		pp_cfg.fn_cats = UINT32_MAX;
	}
}

static void parse_mode(void)
{
	const char *v = ini("php_prometheus.mode");
	if (!strcmp(v, "leaf")) {
		pp_cfg.mode = PP_MODE_LEAF;
	} else if (!strcmp(v, "self")) {
		pp_cfg.mode = PP_MODE_SELF;
	} else if (!strcmp(v, "inclusive")) {
		pp_cfg.mode = PP_MODE_INCLUSIVE;
	} else {
		bad("php_prometheus.mode", v, "leaf, self or inclusive", "self");
		pp_cfg.mode = PP_MODE_SELF;
	}
}

/* The running engine's version: a .so built against 8.1.31's headers also
 * loads into 8.1.2. Constants are registered before any extension's MINIT. */
static long runtime_version(void)
{
	zval *v = zend_get_constant_str("PHP_VERSION_ID", sizeof("PHP_VERSION_ID") - 1);
	zval *s = zend_get_constant_str("PHP_VERSION", sizeof("PHP_VERSION") - 1);
	const char *str = s && Z_TYPE_P(s) == IS_STRING ? Z_STRVAL_P(s) : PHP_VERSION;
	snprintf(pp_cfg.php_version, sizeof(pp_cfg.php_version), "%s", str);
	return v && Z_TYPE_P(v) == IS_LONG ? (long) Z_LVAL_P(v) : (long) PHP_VERSION_ID;
}

/*
 * observer: the Observer API (8.x). execute: wrap zend_execute_ex and
 * zend_execute_internal, the only way on 7.x. auto: observer, except on PHP
 * 8.1.0 to 8.1.2, where any observer crashes the process when an attribute's
 * constructor runs through ReflectionAttribute::newInstance (php-src #81430,
 * fixed in 8.1.3). Symfony and Laravel do that when they build their
 * container, so a debug-mode first request crashed every worker. Distribution
 * packages that backported the fix still report 8.1.2 (Ubuntu 22.04's
 * 8.1.2-1ubuntu2.15 and later): set observer there to get the faster hook.
 */
static const char *hook_reason = "";

/*
 * The one place that names a runtime, as the 8.1.0 to 8.1.2 check names an
 * engine bug: Swoole switches coroutines without telling the Observer API
 * unless swoole.enable_fiber_mock is on, and the engine then loses observed
 * calls and can crash at request end (docs/design.md, 3.5). The execute hook
 * keeps no engine-side chain, so it is safe there. Read from the raw ini,
 * since Swoole's MINIT may not have run yet.
 */
static bool swoole_without_fiber_mock(void)
{
	if (!zend_hash_str_exists(&module_registry, "swoole", sizeof("swoole") - 1)) {
		return false;
	}
	zval *v = cfg_get_entry("swoole.enable_fiber_mock", sizeof("swoole.enable_fiber_mock") - 1);
	if (!v) {
		return true; /* Swoole's default is Off */
	}
	zend_string *s = zval_get_string(v);
	const char *t = ZSTR_VAL(s);
	bool on = !strcasecmp(t, "1") || !strcasecmp(t, "on") || !strcasecmp(t, "yes") || !strcasecmp(t, "true");
	zend_string_release(s);
	return !on;
}

static void parse_hook(void)
{
	const char *v = ini("php_prometheus.function_hook");
	long id = runtime_version();
	bool observer_ok = PHP_VERSION_ID >= 80000;

	if (!strcmp(v, "observer") && observer_ok) {
		pp_cfg.hook = PP_HOOK_OBSERVER;
		hook_reason = "set";
	} else if (!strcmp(v, "execute")) {
		pp_cfg.hook = PP_HOOK_EXECUTE;
		hook_reason = "set";
	} else {
		if (!strcmp(v, "observer")) {
			php_error_docref(NULL, E_WARNING,
				"php_prometheus.function_hook: observer needs PHP 8.0 or newer; using execute");
		} else if (strcmp(v, "auto") != 0) {
			bad("php_prometheus.function_hook", v, "auto, observer or execute", "auto");
		}
		if (!observer_ok) {
			pp_cfg.hook = PP_HOOK_EXECUTE;
			hook_reason = "auto: PHP 7";
		} else if (id >= 80100 && id <= 80102) {
			pp_cfg.hook = PP_HOOK_EXECUTE;
			hook_reason = "auto: PHP 8.1.0 to 8.1.2 crash with observers on attribute instantiation, php-src #81430";
		} else if (swoole_without_fiber_mock()) {
			pp_cfg.hook = PP_HOOK_EXECUTE;
			hook_reason = "auto: Swoole without swoole.enable_fiber_mock";
			php_error_docref(NULL, E_WARNING,
				"php_prometheus: Swoole is loaded without swoole.enable_fiber_mock = On, which the Observer API "
				"needs; using function_hook = execute, which turns the JIT off. Set swoole.enable_fiber_mock = On");
		} else {
			pp_cfg.hook = PP_HOOK_OBSERVER;
			hook_reason = "auto";
		}
	}
}

static void parse_functions(void)
{
	const char *v = ini("php_prometheus.functions");
	if (!strcmp(v, "app")) {
		pp_cfg.app_only = true;
	} else if (!strcmp(v, "all")) {
		pp_cfg.app_only = false;
	} else {
		bad("php_prometheus.functions", v, "app or all", "app");
		pp_cfg.app_only = true;
	}
}

/* seconds as a decimal string -> nanoseconds, without floating point */
static bool parse_seconds(const char *s, size_t len, uint64_t *ns)
{
	uint64_t whole = 0, frac = 0, scale = 1000000000u;
	size_t i = 0;
	if (!len) {
		return false;
	}
	for (; i < len && isdigit((unsigned char) s[i]); i++) {
		whole = whole * 10 + (uint64_t) (s[i] - '0');
		if (whole > 3600) {
			return false;
		}
	}
	if (i < len && s[i] == '.') {
		for (i++; i < len && isdigit((unsigned char) s[i]); i++) {
			if (scale > 1) {
				scale /= 10;
				frac += (uint64_t) (s[i] - '0') * scale;
			}
		}
	}
	if (i != len) {
		return false;
	}
	*ns = whole * 1000000000u + frac;
	return *ns > 0;
}

static bool parse_buckets_str(const char *v)
{
	uint32_t n = 0;
	const char *p = v;
	while (*p) {
		const char *end = strchr(p, ',');
		size_t len = end ? (size_t) (end - p) : strlen(p);
		while (len && isspace((unsigned char) *p)) {
			p++;
			len--;
		}
		while (len && isspace((unsigned char) p[len - 1])) {
			len--;
		}
		uint64_t ns;
		if (n == PP_MAX_BOUNDS || !parse_seconds(p, len, &ns) || (n && ns <= pp_cfg.bounds_ns[n - 1])) {
			return false;
		}
		pp_cfg.bounds_ns[n++] = ns;
		if (!end) {
			break;
		}
		p = end + 1;
	}
	pp_cfg.nbounds = n;
	return n > 0;
}

static void parse_buckets(void)
{
	const char *v = ini("php_prometheus.buckets");
	if (!parse_buckets_str(v)) {
		bad("php_prometheus.buckets", v, "1 to 15 increasing values in seconds", "the default");
		parse_buckets_str(DEFAULT_BUCKETS);
	}
}

/* 0, or 10 to 60000 ms */
static void parse_flush_interval(void)
{
	uint32_t ms = ini_uint("php_prometheus.flush_interval", 0, 60000, 1000);
	if (ms > 0 && ms < 10) {
		bad("php_prometheus.flush_interval", ini("php_prometheus.flush_interval"),
			"0, or milliseconds from 10 to 60000", "1000");
		ms = 1000;
	}
	pp_cfg.flush_ns = (uint64_t) ms * 1000000u;
}

static void parse_cpu_min(void)
{
	const char *v = ini("php_prometheus.cpu_min_duration");
	if (*v && strspn(v, "0.") == strlen(v) && strchr(v, '0')) {
		pp_cfg.cpu_min_ns = 0; /* parse_seconds() wants more than 0 */
	} else if (!parse_seconds(v, strlen(v), &pp_cfg.cpu_min_ns)) {
		bad("php_prometheus.cpu_min_duration", v, "seconds (0 measures every timed call)", "0.001");
		pp_cfg.cpu_min_ns = 1000000;
	}
}

static bool parse_listen_str(const char *v)
{
	char host[64];
	const char *colon;
	if (*v == '[') {
		const char *close = strchr(v, ']');
		if (!close || close[1] != ':' || (size_t) (close - v - 1) >= sizeof(host)) {
			return false;
		}
		memcpy(host, v + 1, (size_t) (close - v - 1));
		host[close - v - 1] = '\0';
		colon = close + 1;
	} else {
		colon = strrchr(v, ':');
		if (!colon || (size_t) (colon - v) >= sizeof(host)) {
			return false;
		}
		memcpy(host, v, (size_t) (colon - v));
		host[colon - v] = '\0';
	}

	char *end;
	unsigned long lo = parse_ulong(colon + 1, &end), hi = lo;
	if (end == colon + 1) {
		return false;
	}
	if (*end == '-') {
		const char *h = end + 1;
		hi = parse_ulong(h, &end);
		if (end == h) {
			return false;
		}
	}
	if (*end || lo == 0 || hi > 65535 || hi < lo || hi - lo > 1000) {
		return false;
	}

	if (!strcmp(host, "localhost")) {
		strcpy(host, "127.0.0.1");
	} else if (!strcmp(host, "*") || !*host) {
		strcpy(host, "0.0.0.0");
	}
	memset(pp_cfg.addr, 0, sizeof(pp_cfg.addr));
	if (inet_pton(AF_INET, host, pp_cfg.addr) == 1) {
		pp_cfg.family = AF_INET;
	} else if (inet_pton(AF_INET6, host, pp_cfg.addr) == 1) {
		pp_cfg.family = AF_INET6;
	} else {
		return false; /* literals only: no DNS lookup in startup or in the listener */
	}
	pp_cfg.port_lo = (uint16_t) lo;
	pp_cfg.port_hi = (uint16_t) hi;
	return true;
}

static void parse_listen(void)
{
	const char *v = ini("php_prometheus.listen");
	pp_cfg.listen = *v != '\0';
	if (pp_cfg.listen && !parse_listen_str(v)) {
		bad("php_prometheus.listen", v, "an IP literal and a port or port range, like 127.0.0.1:9970",
			DEFAULT_LISTEN);
		parse_listen_str(DEFAULT_LISTEN);
	}
}

/* The token is read here, before the fork, and wiped from PHP's memory after
 * it: an ini value would be visible through phpinfo() and ini_get(). */
static bool read_token(void)
{
	const char *path = ini("php_prometheus.auth_token_file");
	pp_cfg.token_len = 0;
	if (!*path) {
		return true;
	}
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0) {
		php_error_docref(NULL, E_WARNING,
			"php_prometheus.auth_token_file: cannot read %s; the listener is not started", path);
		return false;
	}
	ssize_t n = read(fd, pp_cfg.token, sizeof(pp_cfg.token) - 1);
	close(fd);
	while (n > 0 && isspace((unsigned char) pp_cfg.token[n - 1])) {
		n--;
	}
	if (n <= 0) {
		php_error_docref(NULL, E_WARNING,
			"php_prometheus.auth_token_file: %s is empty or over %d bytes; the listener is not started",
			path, PP_TOKEN_MAX - 1);
		return false;
	}
	pp_cfg.token_len = (size_t) n;
	return true;
}

/* Resolved here, not in the listener: user lookups aren't safe after a fork
 * from a multi-threaded process. Accepts a name, "uid" or "uid:gid". */
static bool resolve_user(void)
{
	pp_cfg.drop_privileges = geteuid() == 0;
	if (!pp_cfg.drop_privileges) {
		return true;
	}
	const char *v = ini("php_prometheus.user");
	char *end;
	unsigned long uid = parse_ulong(v, &end);
	if (*v && end != v && (*end == '\0' || *end == ':')) {
		unsigned long gid = uid;
		if (*end == ':') {
			gid = parse_ulong(end + 1, &end);
		}
		if (*end == '\0' && uid != 0) {
			pp_cfg.uid = (uid_t) uid;
			pp_cfg.gid = (gid_t) gid;
			return true;
		}
	} else {
		struct passwd *pw = getpwnam(v);
		if (pw && pw->pw_uid != 0) {
			pp_cfg.uid = pw->pw_uid;
			pp_cfg.gid = pw->pw_gid;
			return true;
		}
	}
	php_error_docref(NULL, E_WARNING,
		"php_prometheus.user: \"%s\" is not a non-root user; the listener is not started "
		"(it never runs as root)", v);
	return false;
}

static void parse_config(void)
{
	memset(&pp_cfg, 0, sizeof(pp_cfg));
	pp_cfg.enable = ini_bool("php_prometheus.enable", false);
	apply_type();
	parse_mode();
	parse_functions();
	parse_function_metrics();
	pp_cfg.app_constructors = ini_bool("php_prometheus.app_constructors", false);
	pp_cfg.sample_rate = ini_uint("php_prometheus.sample_rate", 1, 1000000, 1);
	pp_cfg.max_functions = ini_uint("php_prometheus.max_functions", 64, 16384, 4096);
	pp_cfg.max_stack = ini_uint("php_prometheus.max_stack", 64, 8192, 512);
	pp_cfg.collect_cpu = ini_bool("php_prometheus.collect_cpu", true);
	parse_cpu_min();
	parse_flush_interval();
	pp_cfg.collect_memory = ini_bool("php_prometheus.collect_memory", true);
	pp_cfg.collect_sizes = ini_bool("php_prometheus.collect_sizes", true);
	pp_cfg.duration_histogram = ini_bool("php_prometheus.duration_histogram", false);
	pp_cfg.category_histogram = ini_bool("php_prometheus.category_histogram", false);
	pp_cfg.buckets = pp_cfg.duration_histogram || pp_cfg.category_histogram;
	pp_cfg.last_duration = ini_bool("php_prometheus.last_duration", true);
	pp_cfg.gauge_expiry_s = ini_uint("php_prometheus.gauge_expiry", 0, 86400, 15);
	pp_cfg.slot_idle_expiry_s = ini_uint("php_prometheus.slot_idle_expiry", 0, 2592000, 300);
	pp_cfg.zero_series = ini_bool("php_prometheus.zero_series", false);
	parse_buckets();
	parse_listen();
	pp_names_config(ini("php_prometheus.include"), ini("php_prometheus.exclude"),
		ini("php_prometheus.exclude_paths"), ini("php_prometheus.categories"),
		ini("php_prometheus.app_categories"));
	pp_entry_config(ini("php_prometheus.entrypoint_callers"), ini("php_prometheus.entrypoint_passthrough"),
		ini("php_prometheus.entrypoints"), ini("php_prometheus.entrypoint_label_categories"));
	pp_cat_list(ini("php_prometheus.caller_categories"), "php_prometheus.caller_categories", &pp_cfg.caller_cats);
	parse_function_categories(); /* after pp_names_config: the categories rules name more categories */
	/* the run and the linger belong to one-shot CLI processes; elsewhere they do nothing */
	pp_cfg.is_cli = !strcmp(sapi_module.name, "cli");
	pp_cfg.run_metrics = ini_bool("php_prometheus.run_metrics", false) && pp_cfg.is_cli;
	pp_cfg.linger_s = ini_uint("php_prometheus.linger", 0, 3600, 0);
	if (!pp_cfg.is_cli) {
		pp_cfg.linger_s = 0;
	}
	pp_cfg.linger_until_scraped = ini_bool("php_prometheus.linger_until_scraped", false) && pp_cfg.linger_s;
	pp_detect_process_manager();
	pp_cfg.log_errors = ini_bool("php_prometheus.log_errors", true);
	pp_cfg.worker_lifecycle = ini_bool("php_prometheus.worker_lifecycle", false);
	pp_cfg.queries = ini_bool("php_prometheus.queries", false);
	pp_cfg.max_queries = pp_cfg.queries ? ini_uint("php_prometheus.max_queries", 16, 4096, 512) : 0; /* no region when off */
	pp_cfg.query_fingerprint = ini_bool("php_prometheus.query_fingerprint", false) && pp_cfg.queries;
	int cbad = pp_client_config(ini("php_prometheus.clients"), ini("php_prometheus.clients_disabled"));
	if (cbad & 1) {
		bad("php_prometheus.clients", ini("php_prometheus.clients"),
			"\"auto\" or a comma-separated list of pdo, mysqli, pgsql, redis, predis, amqp, amqplib, rdkafka",
			"\"auto\"");
	}
	if (cbad & 2) {
		bad("php_prometheus.clients_disabled", ini("php_prometheus.clients_disabled"),
			"a comma-separated list of pdo, mysqli, pgsql, redis, predis, amqp, amqplib, rdkafka", "none");
	}
	pp_cfg.entry_histogram = ini_bool("php_prometheus.entrypoint_histogram", false);
	pp_cfg.entry_errors = ini_bool("php_prometheus.entrypoint_errors", true) && pp_cfg.entrypoints;
	pp_cfg.entry_exceptions = ini_bool("php_prometheus.entrypoint_exceptions", false) && pp_cfg.entrypoints;
	pp_cfg.entry_cpu = ini_bool("php_prometheus.entrypoint_cpu", true);
	pp_cfg.entry_liveness = ini_bool("php_prometheus.entrypoint_liveness", false) && pp_cfg.entrypoints;
	pp_cfg.max_entrypoints = pp_cfg.entrypoints
		? ini_uint("php_prometheus.max_entrypoints", 16, 4096, 256) : 0; /* no region when off */
	pp_cfg.connections = ini_bool("php_prometheus.connections", true);
	pp_cfg.connection_histogram = ini_bool("php_prometheus.connection_histogram", false);
	pp_cfg.connection_lifetime = ini_bool("php_prometheus.connection_lifetime", true) && pp_cfg.connections;
	pp_cfg.entry_connections = ini_bool("php_prometheus.entrypoint_connections", true)
		&& pp_cfg.entrypoints && pp_cfg.connections;
	pp_cfg.max_targets = pp_cfg.connections
		? ini_uint("php_prometheus.max_targets", 16, 4096, 256) : 0; /* no region when off */
	if (pp_conn_config(ini("php_prometheus.connection_targets")) == FAILURE) {
		bad("php_prometheus.connection_targets", ini("php_prometheus.connection_targets"),
			"at most 64 comma-separated globs of up to 127 bytes", "every target");
	}
	parse_hook();
	if (pp_cfg.listen && !(read_token() && resolve_user())) {
		pp_cfg.listen = false;
	}
}

/* " (type)" when the value comes from php_prometheus.type, " (default)" when
 * it is the built-in one */
static const char *dflt(const char *name, const char *value)
{
	for (size_t k = 0; k < PP_NTYPE_DEFAULTS; k++) {
		if (type_set[k] && !strcmp(type_defaults[k].name, name)) {
			return " (type)";
		}
	}
	return strcmp(ini(name), value) == 0 ? " (default)" : "";
}

/*
 * The effective settings in one line, written by the listener once the
 * process group has run for a moment (pp_http.c): what a crash report needs
 * first, and nothing for commands that only inspect PHP.
 */
static void build_startup_line(void)
{
	static const char *modes[] = {"leaf", "self", "inclusive"};
	char mf[12], ms[12], fi[12], ge[12], se[12], fm[20];
	snprintf(fm, sizeof(fm), "top (%u)", pp_cfg.function_series);
	char lg[12];
	snprintf(lg, sizeof(lg), "%u", pp_cfg.linger_s);
	snprintf(mf, sizeof(mf), "%u", pp_cfg.max_functions);
	snprintf(ms, sizeof(ms), "%u", pp_cfg.max_stack);
	snprintf(fi, sizeof(fi), "%u", (unsigned) (pp_cfg.flush_ns / 1000000u));
	snprintf(ge, sizeof(ge), "%u", pp_cfg.gauge_expiry_s);
	snprintf(se, sizeof(se), "%u", pp_cfg.slot_idle_expiry_s);
	snprintf(pp_cfg.startup_line, sizeof(pp_cfg.startup_line),
		"php_prometheus " PHP_PROMETHEUS_VERSION ": PHP %s, type=%s, function_hook=%s (%s), listen=%s%s, "
		"functions=%s%s, function_metrics=%s%s, mode=%s%s, exclude_paths=\"%s\"%s, max_functions=%s%s, max_stack=%s%s, "
		"flush_interval=%s%s, gauge_expiry=%s%s, slot_idle_expiry=%s%s, "
		"entrypoint_callers=\"%s\"%s, entrypoints=\"%s\"%s, caller_categories=\"%s\"%s, "
		"function_categories=\"%s\"%s, entrypoint_label_categories=\"%s\"%s, linger=%s%s, linger_until_scraped=%s%s, "
		"queries=%s, clients=%s%s, clients_disabled=\"%s\"\n",
		pp_cfg.php_version, *pp_cfg.type ? pp_cfg.type : "none",
		pp_cfg.hook == PP_HOOK_EXECUTE ? "execute" : "observer", hook_reason,
		ini("php_prometheus.listen"), dflt("php_prometheus.listen", DEFAULT_LISTEN),
		pp_cfg.app_only ? "app" : "all", dflt("php_prometheus.functions", "app"),
		pp_cfg.function_series ? fm : pp_cfg.function_metrics ? "1" : "0", dflt("php_prometheus.function_metrics", "0"),
		modes[pp_cfg.mode], dflt("php_prometheus.mode", "self"),
		ini("php_prometheus.exclude_paths"), dflt("php_prometheus.exclude_paths", DEFAULT_EXCLUDE_PATHS),
		mf, dflt("php_prometheus.max_functions", "4096"),
		ms, dflt("php_prometheus.max_stack", "512"),
		fi, dflt("php_prometheus.flush_interval", "1000"),
		ge, dflt("php_prometheus.gauge_expiry", "15"),
		se, dflt("php_prometheus.slot_idle_expiry", "300"),
		pp_cfg.entry_callers.n ? ini("php_prometheus.entrypoint_callers") : "",
		dflt("php_prometheus.entrypoint_callers", DEFAULT_ENTRYPOINT_CALLERS),
		pp_cfg.entry_named.n ? ini("php_prometheus.entrypoints") : "",
		dflt("php_prometheus.entrypoints", ""),
		pp_cfg.caller_cats ? ini("php_prometheus.caller_categories") : "",
		dflt("php_prometheus.caller_categories", ""),
		ini("php_prometheus.function_categories"), dflt("php_prometheus.function_categories", "all"),
		ini("php_prometheus.entrypoint_label_categories"),
		dflt("php_prometheus.entrypoint_label_categories", DEFAULT_ENTRYPOINT_LABEL_CATEGORIES),
		lg, dflt("php_prometheus.linger", "0"),
		pp_cfg.linger_until_scraped ? "1" : "0", dflt("php_prometheus.linger_until_scraped", "0"),
		pp_cfg.queries ? "1" : "0", ini("php_prometheus.clients"), dflt("php_prometheus.clients", "auto"),
		ini("php_prometheus.clients_disabled"));
}

static PHP_GINIT_FUNCTION(php_prometheus)
{
#if defined(COMPILE_DL_PHP_PROMETHEUS) && defined(ZTS)
	ZEND_TSRMLS_CACHE_UPDATE();
#endif
	memset(php_prometheus_globals, 0, sizeof(*php_prometheus_globals));
}

static PHP_GSHUTDOWN_FUNCTION(php_prometheus)
{
	(void) php_prometheus_globals;
	pp_thread_free();
}

static PHP_MINIT_FUNCTION(php_prometheus)
{
	(void) type;
	REGISTER_INI_ENTRIES();
	parse_config();
	if (!pp_cfg.enable) {
		return SUCCESS; /* no hook registered at all: zero cost */
	}
	if (pp_shm_create() == FAILURE) {
		php_error_docref(NULL, E_WARNING, "php_prometheus: cannot map %u slots of shared memory; disabled",
			PP_FIRST_NAMED + pp_cfg.max_functions);
		return SUCCESS;
	}
	build_startup_line();
	if (pp_cfg.listen && pp_listener_start() == FAILURE) {
		php_error_docref(NULL, E_WARNING, "php_prometheus: cannot start the listener: %s", strerror(errno));
	}
	pp_fork_flag_init();
	pp_hooks_register();
	pp_runtime_register();
	pp_crash_register(pp_listener_fd()); /* after the listener's fork: it handles no crash */
	/* the pid table lists processes that run code (registered at their first
	 * call, see pp_fork_flag), not the process that only started up */
	started = true;
	main_pid = getpid();
	return SUCCESS;
}

/*
 * The run is over and its counts are in the shared block. Wait for a scrape
 * that began after this moment and has been fully written (the listener notes
 * it in the header), so a run that is scraped at once does not hold its pod
 * for the whole linger. The linger stays the longest it waits: a Prometheus
 * that never comes does not keep the process up for longer.
 */
static void linger_until_scraped(void)
{
	const uint64_t from = pp_mono_ns();
	const uint64_t until = from + (uint64_t) pp_cfg.linger_s * 1000000000u;
	const struct timespec nap = {0, 20000000};
	while (pp_mono_ns() < until) {
		if (__atomic_load_n(&pp_hdr->last_scrape_ns, __ATOMIC_ACQUIRE) > from) {
			return;
		}
		nanosleep(&nap, NULL);
	}
}

static PHP_MSHUTDOWN_FUNCTION(php_prometheus)
{
	(void) type;
	if (started) {
		/* linger: keep the listener up after a CLI run until it has been
		 * scraped; the run's counts were flushed at request end. A forked
		 * child (pcntl) shutting down never lingers. */
		if (pp_cfg.linger_s && pp_cfg.listen && getpid() == main_pid && pp_cfg.linger_until_scraped) {
			linger_until_scraped();
		} else if (pp_cfg.linger_s && pp_cfg.listen && getpid() == main_pid) {
			struct timespec left = {(time_t) pp_cfg.linger_s, 0};
			while (nanosleep(&left, &left) == -1 && errno == EINTR) {
			}
		}
		pp_crash_unregister();
		pp_hooks_unregister();
		pp_runtime_unregister();
		pp_listener_stop();
		/* the mapping stays until exit: observers can't be removed, and late
		 * errors or calls during engine shutdown may still reach the hooks */
		started = false;
	}
	UNREGISTER_INI_ENTRIES();
	return SUCCESS;
}

static PHP_RINIT_FUNCTION(php_prometheus)
{
	(void) type;
	(void) module_number;
#if defined(COMPILE_DL_PHP_PROMETHEUS) && defined(ZTS)
	ZEND_TSRMLS_CACHE_UPDATE();
#endif
	if (!started) {
		return SUCCESS;
	}
	if (pp_thread_alloc() == FAILURE) {
		pp_log_unmeasured();
	}
	if (!pp_fork_flag_wipes) {
		pp_shm_note_process();
	}
	PPG(depth) = 0;
	PPG(bailing) = false;
	PPG(cdepth) = 0;
	PPG(nops) = 0;
	PPG(quiet) = false;
	if (pp_cfg.run_metrics && __atomic_load_n(&pp_hdr->run_state, __ATOMIC_ACQUIRE) == 0) {
		uint32_t zero = 0; /* the first request of the group is the run */
		if (__atomic_compare_exchange_n(&pp_hdr->run_state, &zero, 1, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
			pp_hdr->run_pid = (int32_t) getpid();
			pp_hdr->run_start_ms = pp_unix_ms();
		}
	}
	if (pp_workers) {
		/* per request: php-fpm pools may set their own (php_admin_value) */
		pp_hdr->memory_limit = PG(memory_limit) > 0 ? (uint64_t) PG(memory_limit) : 0;
	}
	return SUCCESS;
}

static PHP_RSHUTDOWN_FUNCTION(php_prometheus)
{
	(void) type;
	(void) module_number;
	if (started) {
		pp_flush(); /* every SAPI ends its requests here */
		pp_detect_framework();
		pp_running_forget();
		/* the run ends here: shutdown functions have run, so exit_status is final */
		if (pp_cfg.run_metrics && pp_hdr->run_pid == (int32_t) getpid()
				&& __atomic_load_n(&pp_hdr->run_state, __ATOMIC_ACQUIRE) == 1) {
			pp_hdr->run_end_ms = pp_unix_ms();
			pp_hdr->run_exit = (int32_t) EG(exit_status);
			__atomic_store_n(&pp_hdr->run_state, 2, __ATOMIC_RELEASE);
		}
	}
	/* safety net: frames left open by a bailout (8.1 internal calls) or by an
	 * abandoned coroutine are dropped here */
	PPG(depth) = 0;
	PPG(bailing) = false;
	PPG(cdepth) = 0;
	if (PPG(nops)) {
		pp_client_reset();
	}
	PPG(quiet) = false;
	return SUCCESS;
}

/* after the request's objects and resources are freed: its connections are closed */
static ZEND_MODULE_POST_ZEND_DEACTIVATE_D(php_prometheus)
{
	if (started && PPG(nlconns)) {
		pp_open_forget(true);
	}
	return SUCCESS;
}

static PHP_MINFO_FUNCTION(php_prometheus)
{
	static const char *modes[] = {"leaf", "self", "inclusive"};
	php_info_print_table_start();
	php_info_print_table_row(2, "php_prometheus", started ? "enabled" : "disabled");
	php_info_print_table_row(2, "Version", PHP_PROMETHEUS_VERSION);
	php_info_print_table_row(2, "Mode", modes[pp_cfg.mode]);
	php_info_print_table_row(2, "Functions", pp_cfg.app_only ? "app" : "all");
	php_info_print_table_row(2, "Function hook", pp_cfg.hook == PP_HOOK_EXECUTE
		? "execute: zend_execute_ex (user) + zend_execute_internal (internal)"
		: PHP_VERSION_ID < 80200
		? "observer: Observer API (user) + zend_execute_internal (internal)" : "observer: Observer API");
	php_info_print_table_row(2, "Function hook chosen by", hook_reason);
	php_info_print_table_end();
	DISPLAY_INI_ENTRIES();
}

static const zend_module_dep php_prometheus_deps[] = {
	ZEND_MOD_REQUIRED("spl") /* zend_autoload is set in SPL's MINIT */
	ZEND_MOD_END
};

zend_module_entry php_prometheus_module_entry = {
	STANDARD_MODULE_HEADER_EX,
	NULL,
	php_prometheus_deps,
	"php_prometheus",
	NULL,
	PHP_MINIT(php_prometheus),
	PHP_MSHUTDOWN(php_prometheus),
	PHP_RINIT(php_prometheus),
	PHP_RSHUTDOWN(php_prometheus),
	PHP_MINFO(php_prometheus),
	PHP_PROMETHEUS_VERSION,
	PHP_MODULE_GLOBALS(php_prometheus),
	PHP_GINIT(php_prometheus),
	PHP_GSHUTDOWN(php_prometheus),
	ZEND_MODULE_POST_ZEND_DEACTIVATE_N(php_prometheus),
	STANDARD_MODULE_PROPERTIES_EX
};

#ifdef COMPILE_DL_PHP_PROMETHEUS
#ifdef ZTS
ZEND_TSRMLS_CACHE_DEFINE()
#endif
ZEND_GET_MODULE(php_prometheus)
#endif
