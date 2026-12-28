/*
fte-mcp: an MCP (Model Context Protocol) server for driving FTE-Forked's dev build.

It speaks MCP over stdio (newline-delimited JSON-RPC 2.0) and talks to the game's developer console,
which only exists in dev builds (-DFTE_DEVCONSOLE) and only listens on 127.0.0.1 (default port 27999, cvar devcon_port).

Build: cc -O2 -o fte-mcp fte-mcp.c
Run:   fte-mcp [--port 27999]    (normally started by an MCP client such as the Claude desktop app)

No dependencies. On macOS, screenshots are shrunk with the system's sips tool before being returned.
*/

#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <ctype.h>
#include <errno.h>
#include <unistd.h>
#include <time.h>
#include <signal.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>

#define FTEMCP_VERSION "1.0"

static int gameport = 27999;
static int gamesock = -1;
static unsigned reqid;

/* ---------- small string builder ---------- */
typedef struct { char *d; size_t len, max; } str_t;
static void s_grow(str_t *s, size_t extra)
{
	if (s->len + extra + 1 > s->max)
	{
		size_t n = s->max ? s->max*2 : 1024;
		while (n < s->len + extra + 1) n *= 2;
		s->d = realloc(s->d, n);
		s->max = n;
	}
}
static void s_addn(str_t *s, const char *t, size_t n) { s_grow(s, n); memcpy(s->d+s->len, t, n); s->len += n; s->d[s->len] = 0; }
static void s_add(str_t *s, const char *t) { s_addn(s, t, strlen(t)); }
static void s_printf(str_t *s, const char *fmt, ...)
{
	va_list a; int n;
	va_start(a, fmt); n = vsnprintf(NULL, 0, fmt, a); va_end(a);
	s_grow(s, n);
	va_start(a, fmt); vsnprintf(s->d+s->len, n+1, fmt, a); va_end(a);
	s->len += n;
}
static void s_json(str_t *s, const char *t, size_t n)	/* a JSON string literal */
{
	size_t i;
	s_add(s, "\"");
	for (i = 0; i < n; i++)
	{
		unsigned char c = t[i];
		switch (c)
		{
		case '"': s_add(s, "\\\""); break;
		case '\\': s_add(s, "\\\\"); break;
		case '\n': s_add(s, "\\n"); break;
		case '\r': s_add(s, "\\r"); break;
		case '\t': s_add(s, "\\t"); break;
		default:
			if (c < 0x20) s_printf(s, "\\u%04x", c);
			else s_addn(s, (char*)&c, 1);	/* utf-8 passes through. (quake's high-bit chars may not be valid utf-8; see clean_text) */
		}
	}
	s_add(s, "\"");
}

/* quake text can contain colour codes and 'red' high-bit characters. make it plain, valid text. */
static char *clean_text(const char *in, size_t n)
{
	char *o = malloc(n+1), *p = o;
	size_t i;
	for (i = 0; i < n; i++)
	{
		unsigned char c = in[i];
		if (c == '^' && i+1 < n)
		{	/* ^0-^9 colours, ^m, ^& etc */
			unsigned char d = in[i+1];
			if (isdigit(d) || d=='a' || d=='b' || d=='d' || d=='h' || d=='m' || d=='s' || d=='r' || d=='[' || d==']') { i++; continue; }
			if (d == '&' && i+3 < n) { i += 3; continue; }
			if (d == 'x' && i+4 < n) { i += 4; continue; }
		}
		if (c == 0x1b && i+1 < n && in[i+1] == '[')
		{	/* ansi escape (terminal colours) */
			i += 2;
			while (i < n && !isalpha((unsigned char)in[i])) i++;
			continue;
		}
		if (c >= 0x80) c &= 0x7f;	/* quake's red text: same letters, top bit set. (real utf-8 from the engine is rare in console output) */
		if (c < 0x20 && c != '\n' && c != '\t') continue;
		*p++ = c;
	}
	*p = 0;
	return o;
}

/* ---------- minimal JSON parser ---------- */
enum { J_NULL, J_BOOL, J_NUM, J_STR, J_ARR, J_OBJ };
typedef struct json_s
{
	int type;
	double num;
	char *str;			/* J_STR value, or the key when inside an object */
	char *key;
	struct json_s *child, *next;
} json_t;

static const char *j_ws(const char *p) { while (*p && isspace((unsigned char)*p)) p++; return p; }
static json_t *j_new(int t) { json_t *j = calloc(1, sizeof(*j)); j->type = t; return j; }
static void j_free(json_t *j) { while (j) { json_t *n = j->next; j_free(j->child); free(j->str); free(j->key); free(j); j = n; } }

static const char *j_parse_str(const char *p, char **out)
{
	str_t s = {0};
	if (*p != '"') return NULL;
	p++;
	while (*p && *p != '"')
	{
		if (*p == '\\')
		{
			p++;
			switch (*p)
			{
			case 'n': s_add(&s, "\n"); break;
			case 'r': s_add(&s, "\r"); break;
			case 't': s_add(&s, "\t"); break;
			case 'b': s_add(&s, "\b"); break;
			case 'f': s_add(&s, "\f"); break;
			case 'u':
				{
					unsigned cp = 0; int i;
					for (i = 1; i <= 4; i++) { char h = p[i]; cp <<= 4; cp |= isdigit((unsigned char)h) ? h-'0' : (tolower((unsigned char)h)-'a'+10); }
					p += 4;
					if (cp >= 0xd800 && cp < 0xdc00 && p[1] == '\\' && p[2] == 'u')
					{	/* surrogate pair */
						unsigned lo = 0;
						for (i = 3; i <= 6; i++) { char h = p[i]; lo <<= 4; lo |= isdigit((unsigned char)h) ? h-'0' : (tolower((unsigned char)h)-'a'+10); }
						cp = 0x10000 + ((cp-0xd800)<<10) + (lo-0xdc00);
						p += 6;
					}
					{
						char b[4]; size_t n;
						if (cp < 0x80) { b[0] = cp; n = 1; }
						else if (cp < 0x800) { b[0] = 0xc0|(cp>>6); b[1] = 0x80|(cp&63); n = 2; }
						else if (cp < 0x10000) { b[0] = 0xe0|(cp>>12); b[1] = 0x80|((cp>>6)&63); b[2] = 0x80|(cp&63); n = 3; }
						else { b[0] = 0xf0|(cp>>18); b[1] = 0x80|((cp>>12)&63); b[2] = 0x80|((cp>>6)&63); b[3] = 0x80|(cp&63); n = 4; }
						s_addn(&s, b, n);
					}
				}
				break;
			default:
				if (!*p) { free(s.d); return NULL; }
				s_addn(&s, p, 1);
			}
			p++;
		}
		else
			s_addn(&s, p++, 1);
	}
	if (*p != '"') { free(s.d); return NULL; }
	*out = s.d ? s.d : strdup("");
	return p+1;
}

static const char *j_parse(const char *p, json_t **out, int depth)
{
	json_t *j;
	p = j_ws(p);
	if (depth > 64) return NULL;
	if (*p == '{' || *p == '[')
	{
		char close = (*p == '{') ? '}' : ']';
		json_t **tail;
		j = j_new(*p == '{' ? J_OBJ : J_ARR);
		tail = &j->child;
		p = j_ws(p+1);
		if (*p == close) { *out = j; return p+1; }
		for (;;)
		{
			char *key = NULL;
			json_t *v;
			p = j_ws(p);
			if (j->type == J_OBJ)
			{
				p = j_parse_str(p, &key);
				if (!p) { j_free(j); return NULL; }
				p = j_ws(p);
				if (*p != ':') { free(key); j_free(j); return NULL; }
				p++;
			}
			p = j_parse(p, &v, depth+1);
			if (!p) { free(key); j_free(j); return NULL; }
			v->key = key;
			*tail = v; tail = &v->next;
			p = j_ws(p);
			if (*p == ',') { p++; continue; }
			if (*p == close) { *out = j; return p+1; }
			j_free(j);
			return NULL;
		}
	}
	if (*p == '"')
	{
		j = j_new(J_STR);
		p = j_parse_str(p, &j->str);
		if (!p) { j_free(j); return NULL; }
		*out = j;
		return p;
	}
	if (!strncmp(p, "true", 4)) { j = j_new(J_BOOL); j->num = 1; *out = j; return p+4; }
	if (!strncmp(p, "false", 5)) { j = j_new(J_BOOL); *out = j; return p+5; }
	if (!strncmp(p, "null", 4)) { *out = j_new(J_NULL); return p+4; }
	if (*p == '-' || isdigit((unsigned char)*p))
	{
		char *e;
		j = j_new(J_NUM);
		j->num = strtod(p, &e);
		*out = j;
		return e;
	}
	return NULL;
}
static json_t *j_get(json_t *obj, const char *key)
{
	json_t *c;
	if (!obj || obj->type != J_OBJ) return NULL;
	for (c = obj->child; c; c = c->next)
		if (c->key && !strcmp(c->key, key)) return c;
	return NULL;
}
static const char *j_str(json_t *obj, const char *key) { json_t *v = j_get(obj, key); return (v && v->type == J_STR) ? v->str : NULL; }
static int j_has_num(json_t *obj, const char *key, double *out) { json_t *v = j_get(obj, key); if (v && v->type == J_NUM) { *out = v->num; return 1; } return 0; }
static int j_bool(json_t *obj, const char *key, int def) { json_t *v = j_get(obj, key); return (v && v->type == J_BOOL) ? (int)v->num : def; }

/* the request's id, written back as-is */
static void j_write(str_t *s, json_t *j)
{
	json_t *c;
	if (!j) { s_add(s, "null"); return; }
	switch (j->type)
	{
	case J_NULL: s_add(s, "null"); break;
	case J_BOOL: s_add(s, j->num ? "true" : "false"); break;
	case J_NUM: s_printf(s, "%.17g", j->num); break;
	case J_STR: s_json(s, j->str, strlen(j->str)); break;
	case J_ARR: s_add(s, "["); for (c = j->child; c; c = c->next) { j_write(s, c); if (c->next) s_add(s, ","); } s_add(s, "]"); break;
	case J_OBJ: s_add(s, "{"); for (c = j->child; c; c = c->next) { s_json(s, c->key, strlen(c->key)); s_add(s, ":"); j_write(s, c); if (c->next) s_add(s, ","); } s_add(s, "}"); break;
	}
}

/* ---------- the game connection ---------- */
static void game_close(void) { if (gamesock >= 0) close(gamesock); gamesock = -1; }
static int game_connect(str_t *err)
{
	struct sockaddr_in a;
	if (gamesock >= 0) return 1;
	gamesock = socket(AF_INET, SOCK_STREAM, 0);
	memset(&a, 0, sizeof(a));
	a.sin_family = AF_INET;
	a.sin_port = htons(gameport);
	a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	if (connect(gamesock, (struct sockaddr*)&a, sizeof(a)) < 0)
	{
		s_printf(err, "Can't reach the game on 127.0.0.1:%d (%s). Start FTE-Forked Dev and load into the game (its developer console starts with it), or check devcon_port.", gameport, strerror(errno));
		game_close();
		return 0;
	}
#ifdef SO_NOSIGPIPE
	{ int one = 1; setsockopt(gamesock, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one)); }
#endif
	{ int one = 1; setsockopt(gamesock, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one)); }
	return 1;
}
static int game_recv_exact(char *buf, size_t n, int timeout_s)
{
	size_t got = 0;
	struct timeval tv = {timeout_s, 0};
	setsockopt(gamesock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
	while (got < n)
	{
		ssize_t r = recv(gamesock, buf+got, n-got, 0);
		if (r <= 0) return 0;
		got += r;
	}
	return 1;
}
/* one request: "<id> <verb> <args>". returns 1 if the game answered ok; the payload (or an error) goes to out. */
static int game_request(const char *verb, const char *args, str_t *out, int timeout_s)
{
	str_t line = {0};
	char head[128];
	size_t hl = 0;
	unsigned id = ++reqid;
	int ok;
	unsigned len;
	char gotid[64], status[16];

	if (!game_connect(out)) return 0;
	s_printf(&line, "%u %s %s\n", id, verb, args ? args : "");
	{	/* no newlines inside a request: the game reads one line per request. */
		size_t i;
		for (i = 0; i+1 < line.len; i++) if (line.d[i] == '\n' || line.d[i] == '\r') line.d[i] = ';';
	}
	if (send(gamesock, line.d, line.len, 0) != (ssize_t)line.len)
	{
		free(line.d);
		game_close();
		if (!game_connect(out)) return 0;	/* the game may have restarted: try once more on a fresh connection */
		line.len = 0; line.d = NULL; line.max = 0;
		s_printf(&line, "%u %s %s\n", id, verb, args ? args : "");
		if (send(gamesock, line.d, line.len, 0) != (ssize_t)line.len)
		{
			free(line.d);
			s_add(out, "Lost the connection to the game.");
			game_close();
			return 0;
		}
	}
	free(line.d);

	/* header line */
	for (;;)
	{
		if (hl+1 >= sizeof(head) || !game_recv_exact(head+hl, 1, timeout_s))
		{
			s_printf(out, "No answer from the game within %d seconds (it may be loading, paused in a menu with the game minimised, or stuck).", timeout_s);
			game_close();	/* the reply may still arrive later; a fresh connection keeps things in step */
			return 0;
		}
		if (head[hl] == '\n') break;
		hl++;
	}
	head[hl] = 0;
	if (sscanf(head, "%63s %15s %u", gotid, status, &len) != 3)
	{
		s_add(out, "Garbled answer from the game.");
		game_close();
		return 0;
	}
	{
		char *body = malloc(len+1);
		if (!game_recv_exact(body, len, timeout_s)) { free(body); s_add(out, "The game's answer was cut short."); game_close(); return 0; }
		body[len] = 0;
		{
			char *c = clean_text(body, len);
			s_add(out, c);
			free(c);
		}
		free(body);
	}
	ok = !strcmp(status, "ok");
	return ok;
}

/* key=value from the info request */
static int info_value(const char *info, const char *key, char *out, size_t outsize)
{
	size_t kl = strlen(key);
	const char *p = info;
	while (p && *p)
	{
		const char *e = strchr(p, '\n');
		size_t ll = e ? (size_t)(e-p) : strlen(p);
		if (ll > kl && !strncmp(p, key, kl) && p[kl] == '=')
		{
			size_t vl = ll-kl-1;
			if (vl >= outsize) vl = outsize-1;
			memcpy(out, p+kl+1, vl);
			out[vl] = 0;
			return 1;
		}
		p = e ? e+1 : NULL;
	}
	return 0;
}

/* ---------- base64 ---------- */
static void b64(str_t *s, const unsigned char *d, size_t n)
{
	static const char t[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	size_t i;
	s_grow(s, (n+2)/3*4);
	for (i = 0; i+2 < n; i += 3)
	{
		unsigned v = (d[i]<<16)|(d[i+1]<<8)|d[i+2];
		char o[4] = {t[v>>18], t[(v>>12)&63], t[(v>>6)&63], t[v&63]};
		s_addn(s, o, 4);
	}
	if (i < n)
	{
		unsigned v = d[i]<<16 | (i+1 < n ? d[i+1]<<8 : 0);
		char o[4] = {t[v>>18], t[(v>>12)&63], i+1 < n ? t[(v>>6)&63] : '=', '='};
		s_addn(s, o, 4);
	}
}
static unsigned char *read_file(const char *path, size_t *len)
{
	FILE *f = fopen(path, "rb");
	unsigned char *d;
	long l;
	if (!f) return NULL;
	fseek(f, 0, SEEK_END); l = ftell(f); fseek(f, 0, SEEK_SET);
	if (l <= 0) { fclose(f); return NULL; }
	d = malloc(l);
	if (fread(d, 1, l, f) != (size_t)l) { free(d); fclose(f); return NULL; }
	fclose(f);
	*len = l;
	return d;
}
static int file_exists(const char *p) { struct stat st; return !stat(p, &st); }

/* ---------- tools ---------- */
typedef struct { str_t text; str_t image; const char *mime; int iserror; } result_t;

static void tool_console(json_t *args, result_t *r)
{
	const char *cmd = j_str(args, "command");
	double t = 60;
	if (!cmd || !*cmd) { s_add(&r->text, "command is required"); r->iserror = 1; return; }
	j_has_num(args, "timeout", &t);
	if (!game_request("run", cmd, &r->text, (int)t)) r->iserror = 1;
	else if (!r->text.len) s_add(&r->text, "(no output)");
}
static void tool_cvar(json_t *args, result_t *r)
{
	const char *name = j_str(args, "name");
	const char *value = j_str(args, "value");
	str_t cmd = {0};
	if (!name || !*name || strpbrk(name, " ;\"\n")) { s_add(&r->text, "name is required (a single cvar name)"); r->iserror = 1; return; }
	if (value)
	{
		const char *p;
		s_printf(&cmd, "%s \"", name);
		for (p = value; *p; p++) if (*p != '"' && *p != '\n' && *p != '\r') s_addn(&cmd, p, 1);
		s_printf(&cmd, "\"; %s", name);	/* set it, then show the result */
	}
	else
		s_add(&cmd, name);
	if (!game_request("run", cmd.d, &r->text, 30)) r->iserror = 1;
	free(cmd.d);
}
static void tool_info(json_t *args, result_t *r)
{
	(void)args;
	if (!game_request("info", "", &r->text, 30)) r->iserror = 1;
}
static void tool_wait(json_t *args, result_t *r)
{
	double n = 1;
	char a[32];
	j_has_num(args, "frames", &n);
	if (n < 1) n = 1;
	snprintf(a, sizeof(a), "%d", (int)n);
	if (!game_request("frames", a, &r->text, 120)) r->iserror = 1;
	else if (!r->text.len) s_printf(&r->text, "waited %d frames", (int)n);
}
static void tool_load_map(json_t *args, result_t *r)
{
	const char *map = j_str(args, "map");
	str_t cmd = {0}, info = {0};
	char cur[256], want[256];
	time_t start;
	if (!map || !*map || strpbrk(map, " ;\"\n")) { s_add(&r->text, "map is required (eg: dm2)"); r->iserror = 1; return; }
	s_printf(&cmd, "map %s", map);
	if (!game_request("run", cmd.d, &r->text, 120)) { r->iserror = 1; free(cmd.d); return; }
	free(cmd.d);
	snprintf(want, sizeof(want), "maps/%s.bsp", map);
	start = time(NULL);
	for (;;)
	{	/* wait for the map to be in place and a few frames drawn */
		str_t w = {0};
		game_request("frames", "10", &w, 120);
		free(w.d);
		info.len = 0;
		if (game_request("info", "", &info, 30) && info_value(info.d, "map", cur, sizeof(cur)) && !strcmp(cur, want))
		{
			char state[32];
			if (!info_value(info.d, "state", state, sizeof(state)) || !strcmp(state, "active"))
			{
				str_t w2 = {0};
				game_request("frames", "5", &w2, 60);	/* let the first frames settle */
				free(w2.d);
				s_printf(&r->text, "%sloaded %s", r->text.len ? "\n" : "", map);
				break;
			}
		}
		if (time(NULL) - start > 120)
		{
			s_printf(&r->text, "\n(the map didn't finish loading within 2 minutes)");
			r->iserror = 1;
			break;
		}
	}
	free(info.d);
}
static void tool_setpos(json_t *args, result_t *r)
{
	const char *pos = j_str(args, "position");
	str_t cmd = {0};
	const char *p;
	if (!pos || !*pos) { s_add(&r->text, "position is required: \"x y z pitch yaw roll\" (as printed by r_fog_lit_debug 3's setpos line)"); r->iserror = 1; return; }
	for (p = pos; *p; p++) if (!(isdigit((unsigned char)*p) || *p == '-' || *p == '.' || *p == ' ' || *p == 'e' || *p == '+')) { s_add(&r->text, "position must be numbers only"); r->iserror = 1; return; }
	/* setpos places the player's origin: a view position is 22 units (the eye height) above it. */
	if (j_bool(args, "is_view_position", 0))
	{
		double v[6] = {0};
		int n = sscanf(pos, "%lf %lf %lf %lf %lf %lf", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]);
		if (n < 3) { s_add(&r->text, "position needs at least x y z"); r->iserror = 1; return; }
		v[2] -= 22;
		s_printf(&cmd, "setpos %g %g %g", v[0], v[1], v[2]);
		if (n >= 6) s_printf(&cmd, " %g %g %g", v[3], v[4], v[5]);
	}
	else
		s_printf(&cmd, "setpos %s", pos);
	s_add(&cmd, "; wait; wait");
	if (!game_request("run", cmd.d, &r->text, 30)) r->iserror = 1;
	else if (!r->text.len) s_add(&r->text, "ok");
	free(cmd.d);
}

static void tool_screenshot(json_t *args, result_t *r)
{
	static unsigned shotnum;
	double maxw = 1280;
	int keep = j_bool(args, "keep", 0);
	str_t out = {0}, info = {0}, cmd = {0};
	char name[64], path[4096], home[2048], base[2048];
	const char *w, *e;
	unsigned char *data;
	size_t len = 0;

	j_has_num(args, "max_width", &maxw);
	if (maxw < 64) maxw = 64;
	snprintf(name, sizeof(name), "mcp_%ld_%u", (long)time(NULL), ++shotnum);
	s_printf(&cmd, "screenshot %s", name);
	if (!game_request("run", cmd.d, &out, 60)) { s_add(&r->text, out.d ? out.d : "screenshot failed"); r->iserror = 1; goto done; }

	/* "Wrote $basedir/fte/screenshots/mcp_....png" */
	w = out.d ? strstr(out.d, "Wrote ") : NULL;
	if (!w) { s_printf(&r->text, "The game didn't report writing a screenshot:\n%s", out.d ? out.d : ""); r->iserror = 1; goto done; }
	w += 6;
	e = strchr(w, '\n');
	if (!e) e = w+strlen(w);
	game_request("info", "", &info, 30);
	if (!info_value(info.d ? info.d : "", "basedir", base, sizeof(base))) *base = 0;
	if (!info_value(info.d ? info.d : "", "homedir", home, sizeof(home))) *home = 0;
	{
		char shown[4096];
		size_t sl = (size_t)(e-w);
		if (sl >= sizeof(shown)) sl = sizeof(shown)-1;
		memcpy(shown, w, sl); shown[sl] = 0;
		while (sl && isspace((unsigned char)shown[sl-1])) shown[--sl] = 0;
		if (!strncmp(shown, "$basedir/", 9)) snprintf(path, sizeof(path), "%s%s%s", base, (*base && base[strlen(base)-1] == '/') ? "" : "/", shown+9);
		else if (!strncmp(shown, "$homedir/", 9)) snprintf(path, sizeof(path), "%s%s%s", home, (*home && home[strlen(home)-1] == '/') ? "" : "/", shown+9);
		else snprintf(path, sizeof(path), "%s", shown);
	}
	if (!file_exists(path))
	{
		str_t ww = {0};
		game_request("frames", "2", &ww, 30);	/* written at the end of a frame: give it a moment */
		free(ww.d);
	}
	if (!file_exists(path)) { s_printf(&r->text, "The screenshot was reported but isn't at %s", path); r->iserror = 1; goto done; }

	if (!strchr(path, '\''))
	{	/* shrink it to a jpeg small enough to send, with macOS's own sips tool, or whichever of these a linux machine has. */
		static const char *shrinkers[] =
		{
#ifdef __APPLE__
			"/usr/bin/sips -Z %d -s format jpeg -s formatOptions 85 '%s' --out '%s' >/dev/null 2>&1",
#else
			"ffmpeg -nostdin -y -loglevel error -i '%2$s' -vf 'scale=min(%1$d\\,iw):-2' -frames:v 1 -q:v 3 '%3$s' >/dev/null 2>&1",
			"magick '%2$s' -resize '%1$dx>' -quality 85 '%3$s' >/dev/null 2>&1",
			"convert '%2$s' -resize '%1$dx>' -quality 85 '%3$s' >/dev/null 2>&1",
#endif
		};
		char small[4200], sh[9000];
		size_t i;
		snprintf(small, sizeof(small), "%s.mcp.jpg", path);
		for (i = 0; i < sizeof(shrinkers)/sizeof(shrinkers[0]) && !r->image.len; i++)
		{
			snprintf(sh, sizeof(sh), shrinkers[i], (int)maxw, path, small);
			if (system(sh) == 0 && (data = read_file(small, &len)))
			{
				b64(&r->image, data, len);
				r->mime = "image/jpeg";
				free(data);
			}
			unlink(small);
		}
	}
	if (!r->image.len)
	{	/* no luck. send it as it is, if it isn't huge. */
		data = read_file(path, &len);
		if (data && len < 4*1024*1024)
		{
			b64(&r->image, data, len);
			r->mime = (strstr(path, ".jpg") || strstr(path, ".jpeg")) ? "image/jpeg" : "image/png";
		}
		else if (data)
			s_printf(&r->text, "The screenshot is too large to send (%lu bytes). ", (unsigned long)len);
		else
			s_printf(&r->text, "Couldn't read the screenshot at %s. ", path);
		free(data);
	}
	if (keep)
		s_printf(&r->text, "Saved at %s", path);
	else
		unlink(path);
done:
	free(out.d); free(info.d); free(cmd.d);
}

typedef struct
{
	const char *name;
	const char *desc;
	const char *schema;
	void (*fn)(json_t *args, result_t *r);
} tool_t;
static const tool_t tools[] =
{
	{"console", "Run console commands in the running FTE-Forked Dev game, exactly as if typed at its console (several can be separated by ';'). Waits until they've all run, including any 'wait' commands, and returns everything they printed.",
		"{\"type\":\"object\",\"properties\":{\"command\":{\"type\":\"string\",\"description\":\"Console command(s), eg: r_fog_lit 1; r_fog_lit_strength\"},\"timeout\":{\"type\":\"number\",\"description\":\"Seconds to wait for them to finish (default 60)\"}},\"required\":[\"command\"]}", tool_console},
	{"cvar", "Read a cvar (console variable), or set it and read it back.",
		"{\"type\":\"object\",\"properties\":{\"name\":{\"type\":\"string\"},\"value\":{\"type\":\"string\",\"description\":\"Leave out to just read it\"}},\"required\":[\"name\"]}", tool_cvar},
	{"info", "Status of the running game: its folders, loaded map, renderer, view position and angles, and frame time.",
		"{\"type\":\"object\",\"properties\":{}}", tool_info},
	{"load_map", "Load a map (eg: dm2, e1m1) and wait until it's loaded and drawing.",
		"{\"type\":\"object\",\"properties\":{\"map\":{\"type\":\"string\"}},\"required\":[\"map\"]}", tool_load_map},
	{"setpos", "Move the player: \"x y z pitch yaw roll\". setpos places the player's origin; set is_view_position if the numbers are a view (eye) position, such as r_fog_lit_debug 3 prints, so 22 units are taken off z.",
		"{\"type\":\"object\",\"properties\":{\"position\":{\"type\":\"string\"},\"is_view_position\":{\"type\":\"boolean\"}},\"required\":[\"position\"]}", tool_setpos},
	{"wait_frames", "Wait until the game has drawn this many more frames, eg: to let lit fog's smoothing settle.",
		"{\"type\":\"object\",\"properties\":{\"frames\":{\"type\":\"number\"}},\"required\":[\"frames\"]}", tool_wait},
	{"screenshot", "Take a screenshot of the game and return it as an image (shrunk to max_width, default 1280). The file is deleted afterwards unless keep is set.",
		"{\"type\":\"object\",\"properties\":{\"max_width\":{\"type\":\"number\"},\"keep\":{\"type\":\"boolean\"}}}", tool_screenshot},
};

/* ---------- MCP ---------- */
static void send_msg(str_t *s)
{
	fwrite(s->d, 1, s->len, stdout);
	fputc('\n', stdout);
	fflush(stdout);
}
static void reply_result(json_t *id, const char *resultjson)
{
	str_t s = {0};
	s_add(&s, "{\"jsonrpc\":\"2.0\",\"id\":");
	j_write(&s, id);
	s_add(&s, ",\"result\":");
	s_add(&s, resultjson);
	s_add(&s, "}");
	send_msg(&s);
	free(s.d);
}
static void reply_error(json_t *id, int code, const char *msg)
{
	str_t s = {0};
	s_add(&s, "{\"jsonrpc\":\"2.0\",\"id\":");
	j_write(&s, id);
	s_printf(&s, ",\"error\":{\"code\":%d,\"message\":", code);
	s_json(&s, msg, strlen(msg));
	s_add(&s, "}}");
	send_msg(&s);
	free(s.d);
}

static void handle(json_t *msg)
{
	const char *method = j_str(msg, "method");
	json_t *id = j_get(msg, "id");
	json_t *params = j_get(msg, "params");
	str_t s = {0};

	if (!method)
		return;	/* a response to something we never sent */
	if (!id)
		return;	/* notifications (initialized, cancelled...) need no reply */

	if (!strcmp(method, "initialize"))
	{
		const char *ver = j_str(params, "protocolVersion");
		s_add(&s, "{\"protocolVersion\":");
		ver = ver ? ver : "2025-06-18";
		s_json(&s, ver, strlen(ver));
		s_add(&s, ",\"capabilities\":{\"tools\":{}},\"serverInfo\":{\"name\":\"fte-mcp\",\"version\":\"" FTEMCP_VERSION "\"},"
			"\"instructions\":\"Drives the running FTE-Forked Dev game (a Quake engine) through its localhost developer console. "
			"The game must be running. Use load_map and setpos to get somewhere, console/cvar to change settings, wait_frames to let things settle, and screenshot to look.\"}");
		reply_result(id, s.d);
	}
	else if (!strcmp(method, "ping"))
		reply_result(id, "{}");
	else if (!strcmp(method, "tools/list"))
	{
		size_t i;
		s_add(&s, "{\"tools\":[");
		for (i = 0; i < sizeof(tools)/sizeof(tools[0]); i++)
		{
			if (i) s_add(&s, ",");
			s_add(&s, "{\"name\":");
			s_json(&s, tools[i].name, strlen(tools[i].name));
			s_add(&s, ",\"description\":");
			s_json(&s, tools[i].desc, strlen(tools[i].desc));
			s_add(&s, ",\"inputSchema\":");
			s_add(&s, tools[i].schema);
			s_add(&s, "}");
		}
		s_add(&s, "]}");
		reply_result(id, s.d);
	}
	else if (!strcmp(method, "tools/call"))
	{
		const char *name = j_str(params, "name");
		json_t *args = j_get(params, "arguments");
		size_t i;
		for (i = 0; i < sizeof(tools)/sizeof(tools[0]); i++)
			if (name && !strcmp(name, tools[i].name))
				break;
		if (i == sizeof(tools)/sizeof(tools[0]))
		{
			reply_error(id, -32602, "unknown tool");
			return;
		}
		{
			result_t r = {{0}, {0}, NULL, 0};
			int first = 1;
			tools[i].fn(args, &r);
			s_add(&s, "{\"content\":[");
			if (r.image.len)
			{
				s_add(&s, "{\"type\":\"image\",\"mimeType\":\"");
				s_add(&s, r.mime);
				s_add(&s, "\",\"data\":\"");
				s_addn(&s, r.image.d, r.image.len);
				s_add(&s, "\"}");
				first = 0;
			}
			if (r.text.len || first)
			{
				if (!first) s_add(&s, ",");
				s_add(&s, "{\"type\":\"text\",\"text\":");
				s_json(&s, r.text.d ? r.text.d : "", r.text.len);
				s_add(&s, "}");
			}
			s_printf(&s, "],\"isError\":%s}", r.iserror ? "true" : "false");
			reply_result(id, s.d);
			free(r.text.d);
			free(r.image.d);
		}
	}
	else
		reply_error(id, -32601, "method not found");
	free(s.d);
}

int main(int argc, char **argv)
{
	str_t line = {0};
	int c, i;
	for (i = 1; i < argc; i++)
	{
		if (!strcmp(argv[i], "--port") && i+1 < argc)
			gameport = atoi(argv[++i]);
		else if (!strcmp(argv[i], "--version"))
		{
			printf("fte-mcp " FTEMCP_VERSION "\n");
			return 0;
		}
		else
		{
			fprintf(stderr, "usage: fte-mcp [--port 27999]\n");
			return 1;
		}
	}
	signal(SIGPIPE, SIG_IGN);	/* a game that quits mid-reply shouldn't take us with it */

	while ((c = getchar()) != EOF)
	{
		if (c != '\n')
		{
			char ch = c;
			s_addn(&line, &ch, 1);
			continue;
		}
		if (line.len)
		{
			json_t *msg = NULL;
			const char *end = j_parse(line.d, &msg, 0);
			if (!end || !msg || msg->type != J_OBJ)
				reply_error(NULL, -32700, "parse error");
			else
				handle(msg);
			j_free(msg);
		}
		line.len = 0;
	}
	game_close();
	return 0;
}
