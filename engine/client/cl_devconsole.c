/*
Developer console over a localhost socket, for driving the game from tools (see tools/fte-mcp).

Only compiled into builds made with -DFTE_DEVCONSOLE (the "FTE-Forked Dev" app). Normal and release builds don't contain any of this.
It only ever listens on 127.0.0.1, so nothing on the network can reach it. It runs commands exactly as if they were typed at the console.

Protocol: one request per line, "<id> <verb> <args>\n". Each reply is "<id> <status> <length>\n" followed by exactly <length> bytes.
	run <commands>	add the commands to the console buffer, wait until it has run them (wait commands included), reply with everything printed meanwhile.
	frames <n>		reply after n more frames have been drawn, with anything printed meanwhile.
	info			reply with key=value lines: paths, map, connection state (active/loading/disconnected), renderer, view, frame time.
status is "ok", or "err" (with a message as the payload).
*/

#if defined(FTE_DEVCONSOLE) && !defined(_WIN32)

#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>

static cvar_t devcon_port = CVARD("devcon_port", "27999", "Dev builds only: the localhost port the developer console (used by fte-mcp) listens on. 0 turns it off.");

static struct
{
	int listensock;
	int listenport;
	int sock;
	char in[65536];
	size_t inlen;

	enum {DC_IDLE, DC_RUN, DC_FRAMES} state;
	char id[64];
	int frames;		//frames left to wait (DC_FRAMES), or frames waited so far (DC_RUN)
	double started;

	char *out;		//output captured while a request runs
	size_t outlen, outmax;
	qboolean capturing;
} devcon = {-1, 0, -1};

//called for everything printed to the console (from Con_Log).
void DevCon_Capture(const char *s)
{
	size_t l;
	if (!devcon.capturing || !s)
		return;
	l = strlen(s);
	if (devcon.outlen + l + 1 > devcon.outmax)
	{
		size_t nmax = max(devcon.outmax*2, devcon.outlen + l + 4096);
		if (nmax > 4*1024*1024)
			return;	//enough is enough
		devcon.out = BZ_Realloc(devcon.out, nmax);
		devcon.outmax = nmax;
	}
	memcpy(devcon.out+devcon.outlen, s, l);
	devcon.outlen += l;
	devcon.out[devcon.outlen] = 0;
}

static void DevCon_Close(void)
{
	if (devcon.sock >= 0)
		close(devcon.sock);
	devcon.sock = -1;
	devcon.inlen = 0;
	devcon.state = DC_IDLE;
	devcon.capturing = false;
}

static void DevCon_Send(const void *data, size_t len)
{
	const char *d = data;
	while (len && devcon.sock >= 0)
	{
		ssize_t r = send(devcon.sock, d, len, 0);
		if (r > 0)
		{
			d += r;
			len -= r;
		}
		else if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR))
		{	//the tool isn't reading fast enough. wait for it, replies are small.
			fd_set w;
			struct timeval tv = {1, 0};
			FD_ZERO(&w);
			FD_SET(devcon.sock, &w);
			if (select(devcon.sock+1, NULL, &w, NULL, &tv) <= 0)
			{
				DevCon_Close();
				return;
			}
		}
		else
		{
			DevCon_Close();
			return;
		}
	}
}

static void DevCon_Reply(const char *status, const char *payload, size_t len)
{
	char head[128];
	Q_snprintfz(head, sizeof(head), "%s %s %u\n", devcon.id, status, (unsigned)len);	//(returns 'truncated', not a length)
	DevCon_Send(head, strlen(head));
	if (len)
		DevCon_Send(payload, len);
}

static void DevCon_Finish(void)
{
	devcon.capturing = false;
	DevCon_Reply("ok", devcon.out?devcon.out:"", devcon.outlen);
	devcon.outlen = 0;
	devcon.state = DC_IDLE;
}

static void DevCon_StartCapture(void)
{
	devcon.outlen = 0;
	if (devcon.out)
		*devcon.out = 0;
	devcon.capturing = true;
	devcon.started = Sys_DoubleTime();
}

static void DevCon_Info(void)
{
	char buf[8192];
	extern cvar_t vid_renderer;
	char path[MAX_OSPATH];
	size_t l = 0;
#define DEVCON_LINE(...) do { Q_snprintfz(buf+l, sizeof(buf)-l, __VA_ARGS__); l += strlen(buf+l); } while(0)	//(Q_snprintfz returns "truncated", not a length)
	DEVCON_LINE( "basedir=%s\n", com_gamepath);
	DEVCON_LINE( "homedir=%s\n", com_homepath);
	DEVCON_LINE( "bindir=%s\n", host_parms.binarydir?host_parms.binarydir:"");
	if (FS_SystemPath("", FS_GAMEONLY, path, sizeof(path)))
		DEVCON_LINE( "gamedir=%s\n", path);
	if (FS_SystemPath("", FS_BASEGAMEONLY, path, sizeof(path)))
		DEVCON_LINE( "basegamedir=%s\n", path);
	DEVCON_LINE( "map=%s\n", cl.worldmodel?cl.worldmodel->name:"");
	DEVCON_LINE( "state=%s\n", (cls.state == ca_active && !cl.stillloading)?"active":(cls.state >= ca_connected)?"loading":"disconnected");
	DEVCON_LINE( "renderer=%s\n", vid_renderer.string);
	DEVCON_LINE( "vieworg=%g %g %g\n", r_refdef.vieworg[0], r_refdef.vieworg[1], r_refdef.vieworg[2]);
	DEVCON_LINE( "viewangles=%g %g %g\n", r_refdef.viewangles[0], r_refdef.viewangles[1], r_refdef.viewangles[2]);
	DEVCON_LINE( "frametime=%g\n", host_frametime);
	DEVCON_LINE( "realtime=%g\n", realtime);
	DevCon_Reply("ok", buf, l);
#undef DEVCON_LINE
}

static void DevCon_Request(char *line)
{
	char *verb, *args;

	//<id> <verb> <args>
	while (*line == ' ')
		line++;
	verb = strchr(line, ' ');
	if (!verb)
		return;
	*verb++ = 0;
	Q_strncpyz(devcon.id, line, sizeof(devcon.id));
	args = strchr(verb, ' ');
	if (args)
		*args++ = 0;
	else
		args = "";

	if (!strcmp(verb, "run"))
	{
		DevCon_StartCapture();
		Cbuf_AddText(args, RESTRICT_LOCAL);
		Cbuf_AddText("\n", RESTRICT_LOCAL);
		devcon.frames = 0;
		devcon.state = DC_RUN;
	}
	else if (!strcmp(verb, "frames"))
	{
		DevCon_StartCapture();
		devcon.frames = bound(1, atoi(args), 100000);
		devcon.state = DC_FRAMES;
	}
	else if (!strcmp(verb, "info"))
		DevCon_Info();
	else
	{
		const char *msg = "unknown request (use run, frames or info)";
		DevCon_Reply("err", msg, strlen(msg));
	}
}

static void DevCon_Listen(void)
{
	struct sockaddr_in a;
	int one = 1;
	int port = devcon_port.ival;

	if (devcon.listensock >= 0 && devcon.listenport == port)
		return;
	if (devcon.listensock >= 0)
		close(devcon.listensock);
	devcon.listensock = -1;
	devcon.listenport = port;
	if (port <= 0 || port > 65535)
		return;

	devcon.listensock = socket(AF_INET, SOCK_STREAM, 0);
	if (devcon.listensock < 0)
		return;
	setsockopt(devcon.listensock, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
	memset(&a, 0, sizeof(a));
	a.sin_family = AF_INET;
	a.sin_port = htons(port);
	a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);	//this machine only, never the network.
	if (bind(devcon.listensock, (struct sockaddr*)&a, sizeof(a)) < 0 || listen(devcon.listensock, 1) < 0)
	{
		Con_Printf("devcon: couldn't listen on 127.0.0.1:%i\n", port);
		close(devcon.listensock);
		devcon.listensock = -1;
		return;
	}
	fcntl(devcon.listensock, F_SETFL, fcntl(devcon.listensock, F_GETFL) | O_NONBLOCK);
	Con_Printf("devcon: developer console listening on 127.0.0.1:%i\n", port);
}

//once per frame, from Host_Frame.
void DevCon_Frame(void)
{
	static qboolean registered;
	if (!registered)
	{
		registered = true;
		Cvar_Register(&devcon_port, "Developer");
	}

	DevCon_Listen();
	if (devcon.listensock < 0)
		return;

	if (devcon.sock < 0)
	{
		int s = accept(devcon.listensock, NULL, NULL);
		if (s < 0)
			return;
		fcntl(s, F_SETFL, fcntl(s, F_GETFL) | O_NONBLOCK);
#ifdef SO_NOSIGPIPE
		{
			int one = 1;
			setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
		}
#endif
		devcon.sock = s;
		devcon.inlen = 0;
		devcon.state = DC_IDLE;
	}

	//finish whatever's in progress
	if (devcon.state == DC_RUN)
	{	//the commands ran during the previous frame. done once the buffer has no more (eg: waits), or after a minute regardless.
		devcon.frames++;
		if (devcon.frames >= 1 && (Cbuf_IsEmpty(RESTRICT_LOCAL) || Sys_DoubleTime() - devcon.started > 60))
			DevCon_Finish();
		else
			return;
	}
	else if (devcon.state == DC_FRAMES)
	{
		if (--devcon.frames > 0)
			return;
		DevCon_Finish();
	}
	if (devcon.sock < 0)
		return;

	//read more
	for (;;)
	{
		ssize_t r = recv(devcon.sock, devcon.in+devcon.inlen, sizeof(devcon.in)-1-devcon.inlen, 0);
		if (r > 0)
			devcon.inlen += r;
		else if (r == 0)
		{	//closed
			DevCon_Close();
			return;
		}
		else
		{
			if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)
				DevCon_Close();
			break;
		}
		if (devcon.inlen >= sizeof(devcon.in)-1)
		{	//a line that long isn't from fte-mcp.
			DevCon_Close();
			return;
		}
	}

	//one request at a time: start the next complete line.
	if (devcon.state == DC_IDLE && devcon.sock >= 0)
	{
		char *nl;
		devcon.in[devcon.inlen] = 0;
		nl = strchr(devcon.in, '\n');
		if (nl)
		{
			size_t used = nl+1 - devcon.in;
			*nl = 0;
			if (nl > devcon.in && nl[-1] == '\r')
				nl[-1] = 0;
			DevCon_Request(devcon.in);
			memmove(devcon.in, devcon.in+used, devcon.inlen-used);
			devcon.inlen -= used;
		}
	}
}

#endif
