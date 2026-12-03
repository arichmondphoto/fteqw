//macOS tls provider, using Apple's Security framework (Secure Transport).
//wraps an existing tcp vfsfile_t, the same way the gnutls and sspi providers do, so https downloads (eg: the
//updates/packages manager) work without bundling gnutls/openssl. client only: no server certs, no dtls.
//certificates are checked against the system trust store, including the hostname.
//note: Secure Transport is deprecated (but still present) and tops out at TLS 1.2. Network.framework would give
//TLS 1.3, but it wants to own the socket, which doesn't fit FTE's 'wrap a stream' model.

#if defined(__APPLE__)
//keep AssertMacros.h's short names (check, require, verify...) out of the engine's namespace.
#define __ASSERT_MACROS_DEFINE_VERSIONS_WITHOUT_UNDERSCORES 0
#include <Security/Security.h>
#include <Security/SecureTransport.h>
#endif

#include "quakedef.h"

#ifdef HAVE_APPLETLS
#include "netinc.h"

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"

typedef struct
{
	vfsfile_t funcs;
	vfsfile_t *stream;		//the underlying tcp stream.
	SSLContextRef ctx;
	qboolean handshaking;
	int streamerror;		//last error the underlying stream gave us (VFS_ERROR_*), so we can report it.
	char host[256];
} appletls_t;

static OSStatus AppleTLS_ReadFunc(SSLConnectionRef connection, void *data, size_t *datalength)
{
	appletls_t *f = (appletls_t*)connection;
	size_t want = *datalength;
	int r = VFS_READ(f->stream, data, want);
	if (r > 0)
	{
		*datalength = r;
		return ((size_t)r < want)?errSSLWouldBlock:noErr;
	}
	*datalength = 0;
	if (r == VFS_ERROR_TRYLATER)
		return errSSLWouldBlock;
	f->streamerror = r;
	if (r == VFS_ERROR_EOF)
		return errSSLClosedNoNotify;
	return errSSLClosedAbort;
}
static OSStatus AppleTLS_WriteFunc(SSLConnectionRef connection, const void *data, size_t *datalength)
{
	appletls_t *f = (appletls_t*)connection;
	size_t want = *datalength;
	int r = VFS_WRITE(f->stream, data, want);
	if (r > 0)
	{
		*datalength = r;
		return ((size_t)r < want)?errSSLWouldBlock:noErr;
	}
	*datalength = 0;
	if (r == VFS_ERROR_TRYLATER)
		return errSSLWouldBlock;
	f->streamerror = r;
	if (r == VFS_ERROR_EOF)
		return errSSLClosedNoNotify;
	return errSSLClosedAbort;
}

//map a Secure Transport failure to the engine's error codes.
static int AppleTLS_Error(appletls_t *f, OSStatus st, const char *what)
{
	switch(st)
	{
	case errSSLClosedGraceful:
	case errSSLClosedNoNotify:
		return VFS_ERROR_EOF;
	case errSSLHostNameMismatch:
		Con_Printf("%s: certificate name mismatch\n", f->host);
		return VFS_ERROR_WRONGCERT;
	case errSSLXCertChainInvalid:
	case errSSLBadCert:
	case errSSLUnknownRootCert:
	case errSSLNoRootCert:
	case errSSLCertExpired:
	case errSSLCertNotYetValid:
	case errSSLPeerCertUnknown:
	case errSSLPeerCertExpired:
	case errSSLPeerCertRevoked:
	case errSSLPeerUnknownCA:
		Con_Printf("%s: certificate not trusted (%i)\n", f->host, (int)st);
		return VFS_ERROR_UNTRUSTED;
	case errSSLClosedAbort:
		if (f->streamerror < 0)
			return f->streamerror;	//the tcp stream failed (refused, timed out, etc). report that instead.
		//fallthrough
	default:
		Con_DPrintf("%s: TLS %s failed (%i)\n", f->host, what, (int)st);
		return VFS_ERROR_UNSPECIFIED;
	}
}

//returns >0 once connected, 0 to try again later, or a VFS_ERROR_*.
static int AppleTLS_Handshake(appletls_t *f)
{
	OSStatus st = SSLHandshake(f->ctx);
	if (st == noErr)
	{
		f->handshaking = false;
		return 1;
	}
	if (st == errSSLWouldBlock)
		return 0;
	return AppleTLS_Error(f, st, "handshake");
}

static int QDECL AppleTLS_ReadBytes(struct vfsfile_s *vf, void *buffer, int bytestoread)
{
	appletls_t *f = (appletls_t*)vf;
	size_t done = 0;
	OSStatus st;
	if (f->handshaking)
	{
		int r = AppleTLS_Handshake(f);
		if (r <= 0)
			return r;
	}
	if (bytestoread <= 0)
		return 0;
	st = SSLRead(f->ctx, buffer, bytestoread, &done);
	if (done > 0)
		return done;	//(even with errSSLWouldBlock or a close: hand over what we got first)
	if (st == noErr || st == errSSLWouldBlock)
		return 0;
	return AppleTLS_Error(f, st, "read");
}
static int QDECL AppleTLS_WriteBytes(struct vfsfile_s *vf, const void *buffer, int bytestowrite)
{
	appletls_t *f = (appletls_t*)vf;
	size_t done = 0;
	OSStatus st;
	if (f->handshaking)
	{
		int r = AppleTLS_Handshake(f);
		if (r <= 0)
			return r;
	}
	if (bytestowrite <= 0)
		return 0;
	//secure transport keeps anything it couldn't send yet, and counts it as written.
	st = SSLWrite(f->ctx, buffer, bytestowrite, &done);
	if (done > 0)
		return done;
	if (st == noErr || st == errSSLWouldBlock)
		return 0;
	return AppleTLS_Error(f, st, "write");
}
static void QDECL AppleTLS_Flush(struct vfsfile_s *vf)
{
	appletls_t *f = (appletls_t*)vf;
	size_t done;
	if (!f->handshaking)
		SSLWrite(f->ctx, NULL, 0, &done);	//pushes out anything still buffered.
}
static qboolean QDECL AppleTLS_Seek(struct vfsfile_s *vf, qofs_t pos)
{
	return false;
}
static qofs_t QDECL AppleTLS_Tell(struct vfsfile_s *vf)
{
	return 0;
}
static qofs_t QDECL AppleTLS_GetLen(struct vfsfile_s *vf)
{
	return 0;
}
static qboolean QDECL AppleTLS_Close(struct vfsfile_s *vf)
{
	appletls_t *f = (appletls_t*)vf;
	if (f->ctx)
	{
		if (!f->handshaking)
			SSLClose(f->ctx);
		CFRelease(f->ctx);
	}
	if (f->stream)
		VFS_CLOSE(f->stream);
	Z_Free(f);
	return true;
}

static vfsfile_t *AppleTLS_OpenStream(const char *hostname, vfsfile_t *source, qboolean isserver)
{
	appletls_t *f;
	if (!source || isserver)
		return NULL;	//client only (serving would need a certificate identity from the keychain).

	f = Z_Malloc(sizeof(*f));
	f->funcs.ReadBytes = AppleTLS_ReadBytes;
	f->funcs.WriteBytes = AppleTLS_WriteBytes;
	f->funcs.Flush = AppleTLS_Flush;
	f->funcs.Seek = AppleTLS_Seek;
	f->funcs.Tell = AppleTLS_Tell;
	f->funcs.GetLen = AppleTLS_GetLen;
	f->funcs.Close = AppleTLS_Close;
	f->funcs.seekstyle = SS_UNSEEKABLE;
	Q_strncpyz(f->host, (hostname && *hostname)?hostname:"<HOST>", sizeof(f->host));
	f->handshaking = true;

	f->ctx = SSLCreateContext(kCFAllocatorDefault, kSSLClientSide, kSSLStreamType);
	if (!f->ctx ||
		SSLSetIOFuncs(f->ctx, AppleTLS_ReadFunc, AppleTLS_WriteFunc) != noErr ||
		SSLSetConnection(f->ctx, f) != noErr ||
		SSLSetProtocolVersionMin(f->ctx, kTLSProtocol12) != noErr ||
		(hostname && *hostname && SSLSetPeerDomainName(f->ctx, hostname, strlen(hostname)) != noErr))	//enables hostname checking + SNI.
	{
		Con_Printf("%s: couldn't set up TLS\n", f->host);
		f->stream = NULL;	//caller still owns it on failure.
		AppleTLS_Close(&f->funcs);
		return NULL;
	}
	f->stream = source;
	return &f->funcs;
}

ftecrypto_t crypto_appletls =
{
	"AppleTLS",
	AppleTLS_OpenStream,
	NULL,	//GetChannelBinding
	NULL,	//DTLS_InitClient
	NULL,	//DTLS_InitServer
	NULL,	//VerifyHash
	NULL,	//GenerateSignature
};

#pragma clang diagnostic pop
#endif
