#!/usr/bin/env python3
"""Builds the manual's settings and commands pages from the engine's source, so they always match the code.

usage: tools/manual/make_index.py <output folder>      (eg: a clone of the wiki, github.com/arichmondphoto/fteqw.wiki.git)
       tools/manual/make_index.py --missing            (lists settings that still have no description)

Settings are read from their cvar_t declarations, and grouped by where they're registered.
FTE-Forked's own starting values come from the 'startup' preset in engine/client/m_options.c.
"""
import collections, glob, os, re, sys

ENGINE = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'engine')
FOLDERS = ('client', 'common', 'gl', 'vk', 'server')
SKIP = re.compile(r'gl_vidnt|gl_vidmacos|gl_vidcocoa|gl_vidrpi|gl_viddroid|gl_vidweb|snd_droid|snd_sblaster|snd_xaudio|snd_directx|sys_droid|sys_morphos|sv_sys_win|cl_plugin')

# argument order of each CVAR* macro (common/cvar.h)
def macro_args(macro):
	args = ['name', 'value']
	for c, a in (('A', 'alt'), ('F', 'flags'), ('C', 'callback'), ('D', 'desc')):
		if c in macro[4:]:
			args.append(a)
	return args

# page file name, title, intro
PAGES = (
	('Settings-Graphics', 'Graphics settings', 'Rendering, lighting, fog, textures, water and effects.'),
	('Settings-Screen', 'Screen, view and HUD settings', 'Resolution, the view, the console, the HUD and menus.'),
	('Settings-Controls', 'Control settings', 'Mouse, movement and gamepads.'),
	('Settings-Sound', 'Sound settings', 'Sound, music and voice chat.'),
	('Settings-Online', 'Playing online settings', 'Connecting, your player, downloads and chat.'),
	('Settings-Server', 'Game and server settings', 'Game rules and hosting, for your own single-player games as well as servers.'),
	('Settings-Other', 'Other settings', 'Files, saving, logging and mods.'),
)
# which page each registration group goes on. the first match wins.
RULES = (
	(r'server browser|^console$|console (controls|variables)|scoreboard|status bar|screen options|video|^view|menu ', 'Settings-Screen'),
	(r'server|physics|^progs|^sql|mvd|access controls', 'Settings-Server'),
	(r'sound|voice|media|audio', 'Settings-Sound'),
	(r'input|joystick', 'Settings-Controls'),
	(r'graphical|renderer|bloom|skies|realtime|particle|item effects|temporary entity|terrain|blacklist|clutter|map cvar', 'Settings-Graphics'),
	(r'network|client|teamplay|demo playback|ignoring|authentication|protocol|spectator', 'Settings-Online'),
)
# by name, for groups that are too mixed
NAMES = (
	(r'^r_tracker_', 'Settings-Screen'), (r'^(r_|gl_|mod_)', 'Settings-Graphics'), (r'^(pr_csqc|cl_csqc|cl_nocsqc)', 'Settings-Other'),
	(r'^(cl_(forward|back|side|up|yaw|pitch|move|angle)speed|sensitivity|m_(pitch|yaw|forward|side)$|lookspring|lookstrafe|cl_run)', 'Settings-Controls'),
	(r'^(s_|snd_|music_)', 'Settings-Sound'), (r'^(cl_sbar|cl_hudswap|show_|scr_|con_|crosshair|cl_gun|cl_maxfps|cl_idlefps|vid_)', 'Settings-Screen'),
	(r'^cfg_', 'Settings-Other'),
)
# settings that are declared in a list rather than one by one
LISTS = (
	(r'^joy', 'Joystick variables', None),
	(r'^v[2-5]_', 'View variables', None),
	(r'^sv_motd', 'server control variables', None),
	(r'^log_', 'Console logging', None),
	(r'^net_\w*master\d', 'networking', 'A server list to get servers from for the server browser. Blank uses the built-in ones.'),
	(r'^(tp_|loc_name_|cl_(fake|enemyskin|teamskin|parse|triggers)|enemycolor|teamcolor)', 'Teamplay', None),
)

# settings that the game makes as it runs, so the code has no declaration to read. (page, name, default, description)
EXTRA = [
	('Settings-Screen', 'hud_miniscores_show', '1', 'Show the small list of scores beside the status bar in deathmatch.'),
	('Settings-Screen', 'hud_tracking_show', '1', 'Show who you are following, as a spectator.'),
	('Settings-Screen', 'vidx_grabkeyboard', '0', 'Keep keys such as Alt+Tab for the game. Linux with X11 and OpenGL only.'),
	('Settings-Screen', 'x11_allow_wmfullscreen', '1', 'Ask the desktop for fullscreen the normal way. Set to 0 if that goes wrong. Linux with X11 only.'),
	('Settings-Screen', 'x11_allow_vmode', '1', 'Allow the older way of changing the screen\'s resolution. Linux with X11 only.'),
	('Settings-Screen', 'x11_allow_xrandr', '1', 'Allow the newer way of changing the screen\'s resolution. Linux with X11 only.'),
	('Settings-Controls', 'x11_allow_xi2', '1', 'Use raw mouse movement. Linux with X11 only.'),
	('Settings-Controls', 'x11_allow_xim', '1', 'Allow typing accents and other languages. Linux with X11 only.'),
	('Settings-Graphics', 'gl_streambuffer', '1', 'OpenGL only. Send models, particles and 2D graphics to the graphics card through buffers that stay open, which is faster. Needs OpenGL 4.4, or a driver with ARB_buffer_storage. 0 uses the older way. Needs `vid_reload`.'),
	('Settings-Graphics', 'r_glsl_pcf', '5', 'How soft the edges of realtime shadows are. Higher takes more samples.'),
	('Settings-Sound', 'music_playlist_list0', '', 'The tracks in the first playlist. Playlists 0 to 5 each have one. See music_playlist_index.'),
	('Settings-Sound', 'music_playlist_sampleposition0', '-1', 'Where the first playlist carries on from. -1 always starts again. Playlists 0 to 5 each have one.'),
	('Settings-Server', 'addon0', '', 'Extra game code to load alongside the mod\'s own. There are 16, from addon0 to addon15.'),
]

def strip_comments(t):
	out = []; i = 0
	while i < len(t):
		c = t[i]
		if c == '"':
			j = i + 1
			while j < len(t) and t[j] != '"' and t[j] != '\n':
				j += 2 if t[j] == '\\' else 1
			out.append(t[i:j+1]); i = j + 1
		elif t.startswith('//', i):
			i = t.find('\n', i); i = len(t) if i < 0 else i
		elif t.startswith('/*', i):
			j = t.find('*/', i); i = len(t) if j < 0 else j + 2
		else:
			out.append(c); i += 1
	return ''.join(out)

def split_args(t, i):
	"""t[i] is just after an opening bracket. returns the arguments, and where they end."""
	args = ['']; depth = 1
	while i < len(t):
		c = t[i]
		if c in '"\'':
			j = i + 1
			while t[j] != c:
				j += 2 if t[j] == '\\' else 1
			args[-1] += t[i:j+1]; i = j + 1; continue
		if c in '([{': depth += 1
		if c in ')]}':
			depth -= 1
			if not depth: return [a.strip() for a in args], i
		if c == ',' and depth == 1: args.append('')
		else: args[-1] += c
		i += 1
	return [a.strip() for a in args], i

DEFINES = {}
def text(a):
	"""a C string expression as plain text, or None"""
	m = re.match(r'IFMINIMAL\s*\(', a)
	if m: return text(split_args(a, m.end())[0][1])
	if a in ('NULL', '0', ''): return None
	out = ''; i = 0
	while i < len(a):
		if a[i] == '"':
			j = i + 1
			while a[j] != '"': j += 2 if a[j] == '\\' else 1
			out += a[i+1:j]; i = j + 1
		elif a[i].isalpha() or a[i] == '_':
			m = re.match(r'\w+(\s*\([^()]*\))?', a[i:]); w = re.match(r'\w+', m[0])[0]
			if w in ('localtext', 'STRINGIFY'):
				inner = m[0][m[0].index('(')+1:-1]
				out += (text(inner) or '') if w == 'localtext' else DEFINES.get(inner.strip(), inner).strip('"')
			elif w in DEFINES and DEFINES[w] != a: out += text(DEFINES[w]) or ''
			i += len(m[0])
		else: i += 1
	return re.sub(r'\\(x[0-9a-fA-F]+|.)', lambda m: {'n': '\n', 't': ' ', '"': '"', '\\': '\\'}.get(m[1], ''), out)

def clean(d):
	d = re.sub(r'\^(\[|\]|[0-9a-zA-Z]|&..|x...)', '', d.replace('^^', '\0')).replace('\0', '^')
	return d.strip()

def cell(d):
	d = clean(d).replace('|', '&#124;').replace('<', '&lt;').replace('*', '\\*')
	return re.sub(r'\s*\n\s*', '<br>', d)

def read():
	files = {}
	for f in FOLDERS:
		for p in sorted(glob.glob(os.path.join(ENGINE, f, '*.[ch]'))):
			if not SKIP.search(os.path.basename(p)):
				files[f + '/' + os.path.basename(p)] = strip_comments(open(p, encoding='latin1').read().replace('\r', '').replace('\\\n', ' '))
	for f in files:	#leave out what's only for the browser version, which has defaults of its own
		files[f] = re.sub(r'^#ifdef FTE_TARGET_WEB\b[^\n]*\n(?:(?!#)[^\n]*\n)*#else', '#ifndef FTE_TARGET_WEB', files[f], flags=re.M)
	for t in files.values():
		for m in re.finditer(r'^[ \t]*#[ \t]*define[ \t]+(\w+)[ \t]+(.+)$', t, re.M):
			if re.match(r'(\(const char \*\)\s*)?"', m[2].lstrip()) or re.match(r'\d+\s*$', m[2]): DEFINES.setdefault(m[1], re.sub(r'^\(const char \*\)\s*', '', m[2].strip()))
		for m in re.finditer(r'\bchar\s*\*?\s*(\w+)\s*(?:\[\])?\s*=\s*("[^"\n]*")\s*;', t): DEFINES.setdefault(m[1], m[2])
	cvars, byvar, groups = {}, collections.defaultdict(list), {}
	for f, t in files.items():
		for m in re.finditer(r'\bcvar_t\s+(\w+)\s*(?:\[\w*\])?\s*=\s*\{?\s*(?:#ifdef[^\n]*\n\s*)?(CVAR[A-Z]*)\s*\(', t):
			args, end = split_args(t, m.end())
			a = dict(zip(macro_args(m[2]), args)); name = text(a['name'])
			if not name: continue
			new = {'name': name, 'value': text(a['value']) or '', 'alt': text(a.get('alt', '')), 'flags': a.get('flags', ''), 'desc': text(a.get('desc', '')), 'file': f, 'var': m[1]}
			old = cvars.get(name.lower())
			if not old: cvars[name.lower()] = new
			elif not old['desc'] and new['desc']: old['desc'] = new['desc']
			byvar[m[1]].append(name.lower())
		for m in re.finditer(r'\b(CVAR[A-Z]*|TP_CVARA?C?)\s*\(\s*("?\w+"?)\s*,', t):
			n = m[2].strip('"'); fam = next((x for x in LISTS if re.search(x[0], n)), None)
			if not fam or n.lower() in groups or (m[1].startswith('CVAR') and m[2][0] != '"'): continue
			args, _ = split_args(t, t.index('(', m.start()) + 1)
			if len(args) < 2 or '#' in m[2]: continue
			a = dict(zip(macro_args(m[1]), args)) if m[1].startswith('CVAR') else {'value': args[1], 'desc': args[-1]}
			if n.lower() in cvars and cvars[n.lower()]['var']: continue
			cvars[n.lower()] = {'name': n, 'value': text(a['value']) or '', 'alt': text(a.get('alt', '')), 'flags': a.get('flags', ''), 'desc': text(a.get('desc', '')) or fam[2], 'file': f, 'var': None}
			groups[n.lower()] = fam[1]
	for f, t in files.items():
		for m in re.finditer(r'\bCvar_Register\s*\(\s*&\s*(\w+)[^,]*,', t):
			g = text(split_args(t, m.end())[0][0])
			for n in byvar.get(m[1], ()):
				if n not in groups or cvars[n]['file'] == f: groups[n] = g or ''
	for n, c in cvars.items(): c['group'] = groups.get(n)
	# the ones plugins make
	for p in sorted(glob.glob(os.path.join(ENGINE, '..', 'plugins', 'models', '*.c'))):
		t = strip_comments(open(p, encoding='latin1').read().replace('\r', ''))
		for m in re.finditer(r'->GetNVFDG\s*\(', t):
			a, _ = split_args(t, m.end()); n = text(a[0])
			if n and n.lower() not in cvars: cvars[n.lower()] = {'name': n, 'value': text(a[1]) or '', 'alt': None, 'flags': a[2], 'desc': text(a[3]), 'file': 'plugins', 'var': None, 'group': text(a[4]) or ''}
	for c in cvars.values():
		c['value'] = c['value'].replace('PORT_DEFAULTSERVER', '27500').replace('PORT_ICEBROKER', '27950')
	cvars['qws_platform']['value'] = 'depends on your system'
	for page, n, v, d in EXTRA:
		cvars.setdefault(n, {'name': n, 'value': v, 'alt': None, 'flags': '', 'desc': d, 'file': 'made as the game runs', 'var': None, 'group': page, 'page': page})
	# FTE-Forked's own starting values
	t = files['client/m_options.c']
	def sets(s): return dict((k.lower(), v.strip('"')) for k, v in re.findall(r'\bset (\w+) ((?:"[^"]*")|\S+)', text(s) or ''))
	i = t.index('"startup"'); args, _ = split_args(t, t.rindex('{', 0, i) + 1)
	common = sets(re.sub(r'\bPLATFORM_STARTUP\b', '', args[3]))
	plat = [sets(m) for m in re.findall(r'#define PLATFORM_STARTUP(.*)', t)]	#mac, then the others
	for n, v in common.items():
		if n in cvars: cvars[n]['value'] = v
	for n in {**plat[0], **plat[1]}:
		if n not in cvars: continue
		mac, other = (p.get(n, cvars[n]['value']) for p in plat)	#one that isn't set there keeps its usual default
		cvars[n]['value'] = mac if mac == other else (mac, other)
	cmds = {}
	for f, t in files.items():
		for m in re.finditer(r'\bCmd_AddCommand(A?D?)\s*\(', t):
			args, _ = split_args(t, m.end()); name = text(args[0])
			if not name or args[0][0] != '"' or not re.match(r'^[\w+\-]+$', name): continue
			d = text(args[-1]) if m[1].endswith('D') else None
			if d or name.lower() not in cmds: cmds[name.lower()] = (name, d, f)
	return cvars, cmds

def page_for(c):
	if 'page' in c: return c['page']
	for test, rules in ((c['name'].lower(), NAMES), (c['group'].lower() or 'other', RULES)):
		for p, page in rules:
			if re.search(p, test): return page
	return 'Settings-Other'

NOTE = '> Made from the game\'s code by `tools/manual/make_index.py`. Edits here are lost when it\'s next run.\n'
def default(v):
	q = lambda x: '`%s`' % x if x else 'blank'
	return '%s on Mac, %s elsewhere' % (q(v[0]), q(v[1])) if isinstance(v, tuple) else q(v)
def restart(c):
	if 'VIDEOLATCH' in c['flags']: return ' *(Needs `vid_restart`.)*'
	if 'RENDERERLATCH' in c['flags']: return ' *(Needs `vid_reload`.)*'
	if 'CVAR_CHEAT' in c['flags']: return ' *(Cheat.)*'
	return ''

def main():
	cvars, cmds = read()
	used = {n: c for n, c in cvars.items() if c['group'] is not None}
	missing = [c for c in used.values() if not c['desc']]
	if sys.argv[1:] == ['--missing']:
		for c in sorted(missing, key=lambda c: (page_for(c), c['name'])): print(page_for(c), c['name'], repr(c['value']), c['file'], c['group'], sep='\t')
		return
	out = sys.argv[1]; pages = collections.defaultdict(list)
	for c in used.values(): pages[page_for(c)].append(c)
	for name, title, intro in PAGES:
		l = ['# ' + title, '', intro, '', '| Setting | Default | What it does |', '|---|---|---|']
		for c in sorted(pages[name], key=lambda c: c['name'].lower()):
			also = ' *(Also called `%s`.)*' % c['alt'] if c['alt'] else ''
			l.append('| `%s` | %s | %s%s%s |' % (c['name'], default(c['value']), cell(c['desc']) if c['desc'] else '—', also, restart(c)))
		open(os.path.join(out, name + '.md'), 'w').write('\n'.join(l + ['', NOTE]))
	l = ['# Settings index', '', 'Every setting (also called a cvar) in the game: %d of them.' % len(used), '', '| Page | Settings | What\'s there |', '|---|---|---|']
	l += ['| [%s](%s) | %d | %s |' % (t, n, len(pages[n]), i) for n, t, i in PAGES]
	l += ['', '**To look one up in the game**, type its name in the console to see its value and default, or `apropos word` to search names and descriptions.', '',
		'**To change one**, type its name and a value, such as `fov 100`. To make sure it\'s saved, use `seta fov 100`. See [Console and controls](Console-and-Controls).', '', NOTE]
	open(os.path.join(out, 'Settings-Index.md'), 'w').write('\n'.join(l))
	l = ['# Commands', '', 'Commands you can type in the console or bind to a key. The common ones are on [Console and controls](Console-and-Controls).', '', '| Command | What it does |', '|---|---|']
	l += ['| `%s` | %s |' % (n, cell(d)) for n, d, f in sorted(cmds.values(), key=lambda c: c[0].lower()) if d]
	l += ['', '## Without a description', '', ', '.join('`%s`' % n for n, d, f in sorted(cmds.values(), key=lambda c: c[0].lower()) if not d), '', NOTE]
	open(os.path.join(out, 'Commands.md'), 'w').write('\n'.join(l))
	print('%d settings, %d without a description. %d commands, %d without.' % (len(used), len(missing), len(cmds), sum(not c[1] for c in cmds.values())))
	return cvars

if __name__ == '__main__':
	main()
