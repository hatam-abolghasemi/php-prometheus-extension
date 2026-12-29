/*
 * Display names, include/exclude filters, categories and the process-local
 * name cache. Everything here runs on a cache miss only, normally once per
 * function per process, never on every call.
 */
#include "pp.h"

#include <ctype.h>
#include <string.h>

#ifndef ZEND_ACC_FAKE_CLOSURE
/* before 7.2 the engine has no flag for Closure::fromCallable closures (7.1):
 * is_closure() tells them by name instead */
#define PP_NO_FAKE_CLOSURE_FLAG 1
#define ZEND_ACC_FAKE_CLOSURE 0
#endif

/* ---- built-in category rules: PHP extension APIs only, never framework classes ---- */

static const char *builtin_cats[] = {
	"other", "db", "cache", "http", "net", "fs", "regex", "json",
	"serialize", "crypto", "compress", "sleep", "proc",
};

static const struct { uint8_t cat; const char *p; } builtin_rules[] = {
	{1, "pdo::*"}, {1, "pdostatement::*"}, {1, "mysqli*"}, {1, "pg_*"}, {1, "sqlite3*"},
	{1, "mongodb\\driver\\*"}, {1, "oci_*"},
	{1, "swoole\\coroutine\\mysql::*"}, {1, "swoole\\coroutine\\postgresql::*"},
	{2, "redis::*"}, {2, "rediscluster::*"}, {2, "memcached::*"}, {2, "apcu_*"},
	{2, "swoole\\coroutine\\redis::*"},
	{3, "curl_*"}, {3, "swoole\\coroutine\\http\\client::*"}, {3, "swoole\\coroutine\\http2\\client::*"},
	{4, "stream_socket_*"}, {4, "fsockopen"}, {4, "socket_*"}, {4, "stream_select"},
	{4, "gethostbyname*"}, {4, "dns_*"},
	{4, "swoole\\coroutine\\client::*"}, {4, "swoole\\coroutine\\socket::*"},
	{5, "fopen"}, {5, "fread"}, {5, "fwrite"}, {5, "fgets"}, {5, "file"},
	{5, "file_get_contents"}, {5, "file_put_contents"}, {5, "file_exists"}, {5, "is_file"},
	{5, "is_dir"}, {5, "stat"}, {5, "mkdir"}, {5, "unlink"}, {5, "rename"}, {5, "scandir"},
	{5, "glob"}, {5, "realpath"},
	{6, "preg_*"},
	{7, "json_*"},
	{8, "serialize"}, {8, "unserialize"}, {8, "igbinary_*"}, {8, "msgpack_*"}, {8, "var_export"},
	{9, "hash*"}, {9, "openssl_*"}, {9, "sodium_*"}, {9, "password_*"}, {9, "random_bytes"},
	{9, "md5"}, {9, "sha1"}, {9, "crc32"},
	{10, "gz*"}, {10, "zlib_*"},
	{11, "sleep"}, {11, "usleep"}, {11, "time_nanosleep"},
	{11, "swoole\\coroutine::sleep"}, {11, "swoole\\coroutine\\system::sleep"},
	{12, "exec"}, {12, "shell_exec"}, {12, "system"}, {12, "passthru"}, {12, "proc_open"},
	{12, "proc_close"}, {12, "popen"}, {12, "pclose"},
};

/* ---- globs: '*' and '?', case-insensitive (PHP names are) ---- */

bool pp_glob(const char *pat, const char *s, size_t len)
{
	const char *star = NULL;
	size_t i = 0, back = 0;

	while (i < len) {
		char c = (char) tolower((unsigned char) s[i]);
		if (*pat == '*') {
			star = pat++;
			back = i;
		} else if (*pat != '\0' && (*pat == '?' || *pat == c)) {
			pat++;
			i++;
		} else if (star) {
			pat = star + 1;
			i = ++back;
		} else {
			return false;
		}
	}
	while (*pat == '*') {
		pat++;
	}
	return *pat == '\0';
}

static bool glob_any(const pp_globs *g, const char *s, size_t len)
{
	for (uint32_t i = 0; i < g->n; i++) {
		if (pp_glob(g->p[i], s, len)) {
			return true;
		}
	}
	return false;
}

/* copy one trimmed, lowercased item of a list; false if it does not fit */
static bool copy_item(char *dst, const char *src, size_t len)
{
	while (len && isspace((unsigned char) *src)) {
		src++;
		len--;
	}
	while (len && isspace((unsigned char) src[len - 1])) {
		len--;
	}
	if (len == 0 || len >= PP_GLOB_LEN) {
		return false;
	}
	for (size_t i = 0; i < len; i++) {
		dst[i] = (char) tolower((unsigned char) src[i]);
	}
	dst[len] = '\0';
	return true;
}

static int parse_globs(pp_globs *g, const char *list, const char *setting)
{
	g->n = 0;
	const char *p = list;
	while (p && *p) {
		const char *end = strchr(p, ',');
		size_t len = end ? (size_t) (end - p) : strlen(p);
		if (len) {
			if (g->n == PP_MAX_GLOBS || !copy_item(g->p[g->n], p, len)) {
				php_error_docref(NULL, E_WARNING,
					"%s: more than %d patterns or a pattern of %d bytes or more; using the default",
					setting, PP_MAX_GLOBS, PP_GLOB_LEN);
				return FAILURE;
			}
			if (g->p[g->n][0] != '\0') {
				g->n++;
			}
		}
		p = end ? end + 1 : NULL;
	}
	return SUCCESS;
}

static int find_cat(const char *name)
{
	for (uint32_t i = 0; i < pp_cfg.ncats; i++) {
		if (strcmp(pp_cfg.cat_names[i], name) == 0) {
			return (int) i;
		}
	}
	return -1;
}

static bool valid_cat(const char *s, size_t len)
{
	if (len == 0 || len > PP_CAT_LEN) {
		return false;
	}
	for (size_t i = 0; i < len; i++) {
		char c = s[i];
		if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) {
			return false;
		}
	}
	return true;
}

/* "cat:pat,pat;cat2:pat" -> user rules, checked before the built-in ones */
static int parse_categories(const char *spec)
{
	const char *p = spec;
	while (p && *p) {
		const char *end = strchr(p, ';');
		size_t len = end ? (size_t) (end - p) : strlen(p);
		while (len && isspace((unsigned char) *p)) {
			p++;
			len--;
		}
		if (len) {
			const char *colon = memchr(p, ':', len);
			if (!colon) {
				goto bad;
			}
			size_t nlen = (size_t) (colon - p);
			while (nlen && isspace((unsigned char) p[nlen - 1])) {
				nlen--;
			}
			if (!valid_cat(p, nlen)) {
				goto bad;
			}
			char name[PP_CAT_LEN + 1];
			memcpy(name, p, nlen);
			name[nlen] = '\0';
			int cat = find_cat(name);
			if (cat < 0) {
				if (pp_cfg.ncats == PP_MAX_CATS) {
					goto bad;
				}
				cat = (int) pp_cfg.ncats++;
				memcpy(pp_cfg.cat_names[cat], name, nlen + 1);
			}
			const char *q = colon + 1, *qend = p + len;
			while (q < qend) {
				const char *c = memchr(q, ',', (size_t) (qend - q));
				size_t ilen = c ? (size_t) (c - q) : (size_t) (qend - q);
				if (pp_cfg.nrules == PP_MAX_RULES) {
					goto bad;
				}
				if (copy_item(pp_cfg.rules[pp_cfg.nrules].p, q, ilen)) {
					pp_cfg.rules[pp_cfg.nrules++].cat = (uint8_t) cat;
				}
				q = c ? c + 1 : qend;
			}
		}
		p = end ? end + 1 : NULL;
	}
	return SUCCESS;
bad:
	php_error_docref(NULL, E_WARNING,
		"php_prometheus.categories: expected \"name:glob,glob;name:glob\", names [a-z0-9_]{1,16}, "
		"at most %d categories and %d rules; using the built-in categories only",
		PP_MAX_CATS, PP_MAX_RULES);
	return FAILURE;
}

static void builtin_categories(void)
{
	pp_cfg.ncats = sizeof(builtin_cats) / sizeof(builtin_cats[0]);
	for (uint32_t i = 0; i < pp_cfg.ncats; i++) {
		strcpy(pp_cfg.cat_names[i], builtin_cats[i]);
	}
	pp_cfg.nrules = 0;
}

static void builtin_rules_append(void)
{
	for (size_t i = 0; i < sizeof(builtin_rules) / sizeof(builtin_rules[0]); i++) {
		pp_cfg.rules[pp_cfg.nrules].cat = builtin_rules[i].cat;
		strcpy(pp_cfg.rules[pp_cfg.nrules].p, builtin_rules[i].p);
		pp_cfg.nrules++;
	}
}

/* "db,cache,..." -> a bit per category; names must be categories that exist */
static int parse_app_categories(const char *list)
{
	pp_cfg.app_cats = 0;
	const char *p = list;
	while (p && *p) {
		const char *end = strchr(p, ',');
		size_t len = end ? (size_t) (end - p) : strlen(p);
		char name[PP_GLOB_LEN];
		if (len && copy_item(name, p, len)) {
			int cat = find_cat(name);
			if (cat <= 0) {
				php_error_docref(NULL, E_WARNING,
					"php_prometheus.app_categories: \"%s\" is not a category; using \"%s\"",
					name, "db,cache,http,net,fs,proc,sleep");
				return FAILURE;
			}
			pp_cfg.app_cats |= UINT32_C(1) << cat;
		}
		p = end ? end + 1 : NULL;
	}
	return SUCCESS;
}

int pp_names_config(const char *include, const char *exclude, const char *exclude_paths,
	const char *categories, const char *app_categories)
{
	static const char *default_exclude =
		"strlen,count,sizeof,is_*,array_key_exists,in_array,defined,constant,get_class,"
		"spl_object_id,spl_object_hash,func_get_args,method_exists,property_exists,function_exists";

	if (parse_globs(&pp_cfg.include, include, "php_prometheus.include") == FAILURE) {
		pp_cfg.include.n = 0;
	}
	if (parse_globs(&pp_cfg.exclude, exclude, "php_prometheus.exclude") == FAILURE) {
		parse_globs(&pp_cfg.exclude, default_exclude, "php_prometheus.exclude");
	}
	if (parse_globs(&pp_cfg.exclude_paths, exclude_paths, "php_prometheus.exclude_paths") == FAILURE) {
		parse_globs(&pp_cfg.exclude_paths, "*/vendor/*", "php_prometheus.exclude_paths");
	}
	builtin_categories();
	if (parse_categories(categories) == FAILURE) {
		builtin_categories();
	}
	pp_cfg.nuser_rules = pp_cfg.nrules;
	builtin_rules_append();
	if (parse_app_categories(app_categories) == FAILURE) {
		parse_app_categories("db,cache,http,net,fs,proc,sleep");
	}
	return SUCCESS;
}

/* A glob of only wildcards ("*", "*::*") matches every frame: as a dispatcher
 * it makes every function called through a callable an entrypoint (event
 * listeners, container factories, autoloaders). Kept as given, but said once. */
static void warn_match_all(const pp_globs *g, const char *setting)
{
	for (uint32_t i = 0; i < g->n; i++) {
		const char *c = g->p[i];
		bool star = false;
		while (*c == '*' || *c == '?' || *c == ':') {
			star |= *c == '*';
			c++;
		}
		if (*c == '\0' && star) {
			php_error_docref(NULL, E_WARNING,
				"%s: \"%s\" matches every function, so every function called through a callable "
				"counts; name the framework's dispatchers instead (presets: docs/entrypoints.md)",
				setting, g->p[i]);
			return;
		}
	}
}

/* entrypoint_callers, entrypoint_passthrough, entrypoints, entrypoint_label_categories */
int pp_entry_config(const char *callers, const char *passthrough, const char *named, const char *label_cats)
{
	if (parse_globs(&pp_cfg.entry_named, named, "php_prometheus.entrypoints") == FAILURE) {
		pp_cfg.entry_named.n = 0;
	}
	for (uint32_t i = 0; i < pp_cfg.entry_named.n; i++) {
		if (!strcmp(pp_cfg.entry_named.p[i], "*")) {
			php_error_docref(NULL, E_WARNING,
				"php_prometheus.entrypoints: \"*\" makes every function an entrypoint; "
				"name the app's units of work instead, like App\\Command\\*::execute (docs/entrypoints.md)");
			break;
		}
	}
	if (parse_globs(&pp_cfg.entry_callers, callers, "php_prometheus.entrypoint_callers") == FAILURE) {
		pp_cfg.entry_callers.n = 0;
	}
	if (parse_globs(&pp_cfg.entry_passthrough, passthrough, "php_prometheus.entrypoint_passthrough") == FAILURE) {
		pp_cfg.entry_passthrough.n = 0;
	}
	warn_match_all(&pp_cfg.entry_callers, "php_prometheus.entrypoint_callers");
	warn_match_all(&pp_cfg.entry_passthrough, "php_prometheus.entrypoint_passthrough");
	pp_cfg.entrypoints = pp_cfg.entry_callers.n > 0 || pp_cfg.entry_named.n > 0;

	return pp_cat_list(label_cats, "php_prometheus.entrypoint_label_categories", &pp_cfg.entry_label_cats);
}

/* A comma-separated list of category names: a bit per category. An unknown
 * name turns the whole list off and fails; setting is the name to warn with,
 * NULL when the caller words its own warning. */
static int cat_list(const char *list, const char *setting, uint32_t *bits)
{
	*bits = 0;
	const char *p = list;
	while (p && *p) {
		const char *end = strchr(p, ',');
		size_t len = end ? (size_t) (end - p) : strlen(p);
		char name[PP_GLOB_LEN];
		if (len && copy_item(name, p, len)) {
			int cat = find_cat(name);
			if (cat < 0) {
				if (setting) {
					php_error_docref(NULL, E_WARNING, "%s: \"%s\" is not a category; the setting is off", setting, name);
				}
				*bits = 0;
				return FAILURE;
			}
			*bits |= UINT32_C(1) << cat;
		}
		p = end ? end + 1 : NULL;
	}
	return SUCCESS;
}

int pp_cat_list(const char *list, const char *setting, uint32_t *bits)
{
	return cat_list(list, setting, bits);
}

int pp_cat_mask(const char *list, uint32_t *bits)
{
	return cat_list(list, NULL, bits);
}

/* ---- function identity and display names ---- */

static zend_always_inline bool is_closure(const zend_function *f)
{
#ifdef PP_NO_FAKE_CLOSURE_FLAG
	/* a real closure's function is named "{closure}", or "App\{closure}"
	 * inside a namespace; one made by Closure::fromCallable keeps its
	 * method's name, which can't end in a brace, as 7.2+ shows it */
	const zend_string *n = f->common.function_name;
	return f->type == ZEND_USER_FUNCTION
		&& (f->common.fn_flags & ZEND_ACC_CLOSURE)
		&& n && ZSTR_LEN(n) >= 9
		&& !memcmp(ZSTR_VAL(n) + ZSTR_LEN(n) - 9, "{closure}", 9);
#else
	return f->type == ZEND_USER_FUNCTION
		&& (f->common.fn_flags & ZEND_ACC_CLOSURE)
		&& !(f->common.fn_flags & ZEND_ACC_FAKE_CLOSURE);
#endif
}

/*
 * A 64-bit identity built from hashes the engine already keeps on its strings
 * (interned under opcache, so no hashing at all). Content-based, so it stays
 * right across requests even without opcache, where op_arrays are rebuilt.
 */
uint64_t pp_function_key(const zend_function *f)
{
	uint64_t k = UINT64_C(0x9e3779b97f4a7c15);
	if (f->common.function_name) {
		k = pp_mix(k ^ zend_string_hash_val(f->common.function_name));
	}
	if (f->common.scope) {
		k = pp_mix(k ^ zend_string_hash_val(f->common.scope->name) ^ UINT64_C(0x5555));
	}
	if (is_closure(f)) {
		k = pp_mix(k ^ zend_string_hash_val(f->op_array.filename) ^ ((uint64_t) f->op_array.line_start << 32));
	}
	return k | 1;
}

typedef struct {
	char   b[PP_NAME_MAX * 2 + 64];
	size_t n;
} namebuf;

static void put(namebuf *nb, const char *s, size_t len)
{
	size_t room = sizeof(nb->b) - 1 - nb->n;
	if (len > room) {
		len = room;
	}
	memcpy(nb->b + nb->n, s, len);
	nb->n += len;
}

/* keep the most specific end of a long path */
static void put_path(namebuf *nb, const char *s, size_t len)
{
	if (len > 120) {
		put(nb, "...", 3);
		s += len - 117;
		len = 117;
	}
	put(nb, s, len);
}

static void put_uint(namebuf *nb, uint32_t v)
{
	char tmp[12];
	int i = 11;
	tmp[i] = '\0';
	do {
		tmp[--i] = (char) ('0' + v % 10);
		v /= 10;
	} while (v);
	put(nb, tmp + i, (size_t) (11 - i));
}

/* "Parent@anonymous\0/path/file.php:12$0" -> "Parent@anonymous@/path/file.php:12" */
static void put_class(namebuf *nb, const zend_class_entry *ce)
{
	const char *s = ZSTR_VAL(ce->name);
	size_t len = ZSTR_LEN(ce->name);
	if (!(ce->ce_flags & ZEND_ACC_ANON_CLASS)) {
		put(nb, s, len);
		return;
	}
	size_t head = strnlen(s, len);
	put(nb, s, head);
#if PHP_VERSION_ID < 70400
	/* 7.0 to 7.3 name it after the file and an address that differs from
	 * process to process: use the declaration's file and line instead */
	if (ce->type == ZEND_USER_CLASS && ce->info.user.filename) {
		put(nb, "@", 1);
		put_path(nb, ZSTR_VAL(ce->info.user.filename), ZSTR_LEN(ce->info.user.filename));
		put(nb, ":", 1);
		put_uint(nb, ce->info.user.line_start);
		return;
	}
#endif
	if (head < len) {
		const char *loc = s + head + 1;
		size_t llen = len - head - 1;
		const char *dollar = memchr(loc, '$', llen);
		if (dollar) {
			llen = (size_t) (dollar - loc);
		}
		put(nb, "@", 1);
		put_path(nb, loc, llen);
	}
}

static size_t display_name(const zend_function *f, char *out)
{
	namebuf nb;
	nb.n = 0;

	if (is_closure(f)) {
		put(&nb, "{closure}@", 10);
		put_path(&nb, ZSTR_VAL(f->op_array.filename), ZSTR_LEN(f->op_array.filename));
		put(&nb, ":", 1);
		put_uint(&nb, f->op_array.line_start);
	} else {
		if (f->common.scope) {
			put_class(&nb, f->common.scope);
			put(&nb, "::", 2);
		}
		put(&nb, ZSTR_VAL(f->common.function_name), ZSTR_LEN(f->common.function_name));
	}

	if (nb.n <= PP_NAME_MAX) {
		memcpy(out, nb.b, nb.n);
		out[nb.n] = '\0';
		return nb.n;
	}
	/* too long: keep the start and make it unique with a hash of the whole name */
	static const char hex[] = "0123456789abcdef";
	uint64_t h = pp_fnv1a(nb.b, nb.n);
	size_t keep = PP_NAME_MAX - 17;
	memcpy(out, nb.b, keep);
	out[keep] = '~';
	for (int i = 0; i < 16; i++) {
		out[keep + 1 + i] = hex[(h >> (60 - 4 * i)) & 15];
	}
	out[PP_NAME_MAX] = '\0';
	return PP_NAME_MAX;
}

/* the function's category; *user is set when a php_prometheus.categories rule matched */
static uint8_t category_of(const char *name, size_t len, bool *user)
{
	for (uint32_t i = 0; i < pp_cfg.nrules; i++) {
		if (pp_glob(pp_cfg.rules[i].p, name, len)) {
			*user = i < pp_cfg.nuser_rules;
			return pp_cfg.rules[i].cat;
		}
	}
	*user = false;
	return 0;
}

/*
 * functions=app: is this function outside what is observed by default?
 * A built-in is observed when its category is in app_categories (db, cache,
 * http, ...: where application code waits). A user function is outside when
 * the file it is defined in matches exclude_paths (libraries, frameworks), or
 * when it is a constructor and app_constructors is off: usually a few
 * assignments, called once per object, and its time stays in the caller.
 */
static bool outside_app(const zend_function *f, uint8_t cat)
{
	if (f->type != ZEND_USER_FUNCTION) {
		return cat == 0 || !(pp_cfg.app_cats & (UINT32_C(1) << cat));
	}
	if (!pp_cfg.app_constructors && f->common.scope && f->common.function_name
			&& zend_string_equals_literal_ci(f->common.function_name, "__construct")) {
		return true;
	}
	zend_string *file = f->op_array.filename;
	return file && glob_any(&pp_cfg.exclude_paths, ZSTR_VAL(file), ZSTR_LEN(file));
}

size_t pp_display_name(const zend_function *f, char *out)
{
	return display_name(f, out);
}

uint32_t pp_claim_for(const zend_function *f, uint8_t cat, uint16_t kind)
{
	char name[PP_NAME_MAX + 1];
	size_t len = display_name(f, name);
	return pp_shm_claim(name, len, cat, kind);
}

/*
 * The slot of a pair: a function and a second name (the entrypoint it runs in,
 * or the function that called it), named "function<0x1f>second". Remembered in
 * the name cache under key, mixed from the function's key and the second
 * name's identity, so a recycled slot never maps a pair to another's series.
 */
static pp_slot *pair_slot(const zend_function *f, const pp_centry *fe, uint64_t key,
	const char *second, size_t slen, const zend_function *second_fn, uint16_t kind)
{
	pp_centry *c = PPG(cache), *hit = NULL;
	uint32_t mask = PPG(cache_mask);

	for (uint32_t i = 0; i < 16; i++) {
		pp_centry *e = &c[(key + i) & mask];
		if (e->key == key || e->key == 0) {
			hit = e;
			break;
		}
	}
	if (hit && hit->key == key) {
		pp_slot *s = &pp_slots[hit->slot];
		if (hit->slot < PP_FIRST_NAMED
				|| (uint16_t) __atomic_load_n(&s->gen, __ATOMIC_RELAXED) == hit->gen) {
			return s;
		}
	}

	char name[2 * PP_NAME_MAX + 2], fname[PP_NAME_MAX + 1];
	if (second_fn) { /* named only on a cache miss: once per pair per process */
		slen = display_name(second_fn, fname);
		second = fname;
	}
	size_t len = display_name(f, name);
	name[len++] = PP_LABEL_SEP;
	if (slen > PP_NAME_MAX) {
		slen = PP_NAME_MAX;
	}
	memcpy(name + len, second, slen);
	len += slen;
	if (len > PP_NAME_MAX) {
		/* too long: keep the start, unique by a hash of the whole pair */
		static const char hex[] = "0123456789abcdef";
		uint64_t h = pp_fnv1a(name, len);
		len = PP_NAME_MAX - 17;
		name[len++] = '~';
		for (int i = 0; i < 16; i++) {
			name[len++] = hex[(h >> (60 - 4 * i)) & 15];
		}
	}
	uint32_t idx = pp_shm_claim(name, len, fe->cat, kind);
	if (hit) { /* no room in the probe window: claim again next time (slow, still counted right) */
		PPG(cache_used) += hit->key == 0;
		hit->key = key;
		hit->slot = idx;
		hit->cat = fe->cat;
		hit->flags = 0;
		hit->gen = (uint16_t) __atomic_load_n(&pp_slots[idx].gen, __ATOMIC_RELAXED);
		hit->eslot = PP_SLOT_PENDING;
	}
	return &pp_slots[idx];
}

/*
 * The slot of a function inside one entrypoint (entrypoint_label_categories).
 * eslot is the entrypoint's slot, or PP_NO_SLOT outside any entrypoint
 * (entrypoint=""). Keyed by the entrypoint's name hash.
 */
pp_slot *pp_label_slot(const zend_function *f, const pp_centry *fe, uint32_t eslot)
{
	uint64_t eh = eslot == PP_NO_SLOT ? 1 : __atomic_load_n(&pp_slots[eslot].hash, __ATOMIC_RELAXED) | 1;
	uint64_t key = (fe->key ^ (eh * UINT64_C(0xff51afd7ed558ccd))) | 1;
	const char *second = "";
	size_t slen = 0;

	if (eslot == PP_SLOT_PENDING || eslot == PP_NO_SLOT) {
		/* outside any entrypoint: entrypoint="" */
	} else if (eslot == PP_EP_OTHER) {
		second = "other";
		slen = 5;
	} else {
		const pp_slot *es = &pp_slots[eslot];
		second = es->name;
		slen = es->name_len;
	}
	return pair_slot(f, fe, key, second, slen, NULL, PP_KIND_LABELED);
}

/*
 * The slot of a function called by one observed function (caller_categories):
 * caller is the nearest observed frame below the call, NULL when there is
 * none (caller=""). With functions = app that is the app's own code: vendor
 * frames in between are not observed. Keyed by the caller's function key.
 */
pp_slot *pp_caller_slot(const zend_function *f, const pp_centry *fe, const zend_function *caller)
{
	uint64_t ck = caller ? pp_function_key(caller) : 2;
	uint64_t key = (fe->key ^ (ck * UINT64_C(0xc4ceb9fe1a85ec53)) ^ UINT64_C(0x5bd1e9955bd1e995)) | 1;
	return pair_slot(f, fe, key, "", 0, caller, PP_KIND_CALLER);
}

/*
 * Cache miss: build the name, apply the filters, pick the category, find the
 * shared slot, remember the answer for this process.
 *  - excluded (exclude, or functions=app and outside the app's code, unless
 *    include or a user category names it): not observed at all (no handlers,
 *    no time, not a "child")
 *  - outside include, or function_metrics off (except a function of
 *    entrypoint_label_categories, with entrypoints on): observed, counted in
 *    its category's hidden slot, so in the category totals only
 *  - of a category outside function_categories, unless include or a
 *    categories rule names it: the same, so a type's built-ins cost no named
 *    slot and take no top place (a function of entrypoint_label_categories
 *    keeps its entrypoint-labelled slots, as in the case above)
 *  - otherwise: its own named slot, or the hidden slot when the table is full
 */
pp_centry *pp_resolve_slow(const zend_function *f, uint64_t key)
{
	char name[PP_NAME_MAX + 1];
	size_t len = display_name(f, name);
	pp_centry r = {0};
	bool user_rule;

	r.key = key;
	r.eslot = PP_SLOT_PENDING;
	r.cat = category_of(name, len, &user_rule);
	bool included = pp_cfg.include.n && glob_any(&pp_cfg.include, name, len);
	bool labeled = pp_cfg.entrypoints && (pp_cfg.entry_label_cats & (UINT32_C(1) << r.cat));
	if (glob_any(&pp_cfg.exclude, name, len)
			|| (pp_cfg.app_only && !included && !user_rule && outside_app(f, r.cat))) {
		r.flags = PP_CE_EXCLUDED;
		r.slot = r.cat;
	} else if ((pp_cfg.include.n && !included)
			|| (!pp_cfg.function_metrics && !labeled)
			|| (!(pp_cfg.fn_cats & (UINT32_C(1) << r.cat)) && !included && !user_rule && !labeled)) {
		r.slot = r.cat;
	} else {
		r.slot = PP_SLOT_PENDING; /* leaf mode must not spend slots on non-leaves */
	}
	if (pp_cfg.connections && f->type == ZEND_INTERNAL_FUNCTION) {
		r.conn = pp_conn_kind(name, len);
	}
	if (pp_cfg.queries && pp_cfg.clients) {
		r.query = pp_client_kind(name, len, f->type == ZEND_USER_FUNCTION);
	}
	if (pp_cfg.entrypoints) {
		if (glob_any(&pp_cfg.entry_callers, name, len)) {
			r.flags |= PP_CE_DISPATCHER;
		}
		if (pp_cfg.entry_passthrough.n && glob_any(&pp_cfg.entry_passthrough, name, len)) {
			r.flags |= PP_CE_PASSTHROUGH;
		}
		if (pp_cfg.entry_named.n && glob_any(&pp_cfg.entry_named, name, len)) {
			r.flags |= PP_CE_NAMED;
		}
	}

	pp_centry *c = PPG(cache);
	uint32_t mask = PPG(cache_mask);
	for (uint32_t i = 0; i < 16; i++) {
		pp_centry *e = &c[(key + i) & mask];
		if (e->key == 0 || e->key == key) {
			PPG(cache_used) += e->key == 0;
			*e = r;
			return e;
		}
	}
	/* probe window full: answer without caching (slow, but counted as normal) */
	PPG(scratch) = r;
	return &PPG(scratch);
}

#define PP_CACHE_MAX 65536 /* entries, 24 bytes each */

/*
 * The name cache starts at 1024 entries and doubles once half full, up to
 * PP_CACHE_MAX: functions that are not observed (a framework's, a library's)
 * take an entry too, so max_functions says nothing about how many there are.
 * Called only where no caller holds an entry pointer (the start of a call's
 * end), since every entry moves. An entry that finds no room in its probe
 * window is dropped: it is resolved again at its next call.
 */
void pp_cache_grow(void)
{
	uint32_t old = PPG(cache_mask) + 1, size = old * 2;
	if (size > PP_CACHE_MAX) {
		PPG(cache_used) = 0; /* full size: stop checking */
		return;
	}
	pp_centry *c = pecalloc(size, sizeof(pp_centry), 1);
	if (!c) {
		return;
	}
	pp_centry *from = PPG(cache);
	uint32_t used = 0;
	for (uint32_t k = 0; k < old; k++) {
		if (!from[k].key) {
			continue;
		}
		for (uint32_t i = 0; i < 16; i++) {
			pp_centry *e = &c[(from[k].key + i) & (size - 1)];
			if (!e->key) {
				*e = from[k];
				used++;
				break;
			}
		}
	}
	pefree(from, 1);
	PPG(cache) = c;
	PPG(cache_mask) = size - 1;
	PPG(cache_used) = used;
}
