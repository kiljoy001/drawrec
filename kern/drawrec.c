/*
 * drawrec: append every change to the screen's memory to a log.
 *
 * Every entry point here is called with drawlock held (devdraw's dlock is
 * qlock(&drawlock); term.c holds it too), so the module needs no lock of
 * its own.  drawrecclose is also registered with atexit, where the process
 * is already ending.
 *
 * The format is all integers little-endian; see doc/format.md.
 */

#include "u.h"

#include <stdio.h>
#include <time.h>

#include "lib.h"
#include "dat.h"
#include "fns.h"
#include "error.h"

#include <draw.h>
#include <memdraw.h>
#include "drawrec.h"

#undef atexit	/* host atexit: exit(3) runs it; lib.h's maps it to libatexit */

enum{
	Recversion = 1,
	Rechlen = 8+16+16+4,	/* wall ns, r, clipr, chan */
	Rechdr = 20,		/* len, type, pad[3], client, t */
};

static FILE*	recf;
static char*	recpath;
static char*	recbuf;
static int	recenabled = -1;
static int	recerr;
static int	recdone;	/* opened and closed, or failed; never reopen */
static uvlong	rect0;		/* CLOCK_MONOTONIC at start, ns */

static void
put32(uchar *p, ulong v)
{
	p[0] = v;
	p[1] = v>>8;
	p[2] = v>>16;
	p[3] = v>>24;
}

static void
put64(uchar *p, uvlong v)
{
	int i;

	for(i=0; i<8; i++)
		p[i] = v>>(8*i);
}

static uvlong
nowmono(void)
{
	struct timespec ts;

	if(clock_gettime(CLOCK_MONOTONIC, &ts) < 0)
		return 0;
	return (uvlong)ts.tv_sec*1000000000ULL + ts.tv_nsec;
}

static void
recfail(void)
{
	if(recerr)
		return;
	recerr = 1;
	recdone = 1;
	fprint(2, "drawrec: write error, recording stopped\n");
	if(recf != nil){
		fclose(recf);
		recf = nil;
	}
	free(recbuf);
	recbuf = nil;
}

static int
recinit(void)
{
	char *p;

	if(recenabled >= 0)
		return recenabled;
	recenabled = 0;
	if((p = getenv("DRAWREC")) != nil && *p != '\0'){
		recpath = strdup(p);
		recenabled = 1;
	}
	return recenabled;
}

static int
recopen(Memimage *m)
{
	struct timespec ts;
	uchar hdr[16], p[Rechlen];
	uvlong wall;

	if(recf != nil || recerr || recdone)
		return recf != nil;
	if(m == nil || !recinit())
		return 0;
	if((recf = fopen(recpath, "wb")) == nil){
		fprint(2, "drawrec: cannot open %s\n", recpath);
		recenabled = 0;
		recdone = 1;
		return 0;
	}
	if((recbuf = malloc(1<<20)) != nil)
		setvbuf(recf, recbuf, _IOFBF, 1<<20);

	if(clock_gettime(CLOCK_REALTIME, &ts) == 0)
		wall = (uvlong)ts.tv_sec*1000000000ULL + ts.tv_nsec;
	else
		wall = 0;
	rect0 = nowmono();

	memmove(hdr, "DRAWREC\n", 8);
	put32(hdr+8, Recversion);
	put32(hdr+12, Rechlen);
	put64(p+0, wall);
	put32(p+8, (ulong)m->r.min.x);
	put32(p+12, (ulong)m->r.min.y);
	put32(p+16, (ulong)m->r.max.x);
	put32(p+20, (ulong)m->r.max.y);
	put32(p+24, (ulong)m->clipr.min.x);
	put32(p+28, (ulong)m->clipr.min.y);
	put32(p+32, (ulong)m->clipr.max.x);
	put32(p+36, (ulong)m->clipr.max.y);
	put32(p+40, m->chan);

	if(fwrite(hdr, 1, sizeof hdr, recf) != sizeof hdr
	|| fwrite(p, 1, sizeof p, recf) != sizeof p){
		recfail();
		return 0;
	}
	atexit(drawrecclose);
	return 1;
}

static void
recwrite(int type, int id, void *a, long n)
{
	uchar h[Rechdr];
	uvlong t;

	if(recf == nil || recerr)
		return;
	t = nowmono();
	t = t < rect0 ? 0 : t - rect0;
	put32(h+0, n);
	h[4] = type;
	h[5] = 0;
	h[6] = 0;
	h[7] = 0;
	put32(h+8, id);
	put64(h+12, t);
	if(fwrite(h, 1, sizeof h, recf) != sizeof h
	|| (n > 0 && fwrite(a, 1, n, recf) != n))
		recfail();
}

int
drawrecon(void)
{
	recinit();
	return recf != nil && !recerr;
}

void
drawrecscreen(Memimage *m)
{
	uchar p[36];

	if(m == nil || !recopen(m))
		return;
	put32(p+0, (ulong)m->r.min.x);
	put32(p+4, (ulong)m->r.min.y);
	put32(p+8, (ulong)m->r.max.x);
	put32(p+12, (ulong)m->r.max.y);
	put32(p+16, (ulong)m->clipr.min.x);
	put32(p+20, (ulong)m->clipr.min.y);
	put32(p+24, (ulong)m->clipr.max.x);
	put32(p+28, (ulong)m->clipr.max.y);
	put32(p+32, m->chan);
	recwrite('S', 0, p, sizeof p);
}

void
drawrecpixels(Memimage *m, Rectangle r)
{
	uchar *p;
	int n;

	if(m == nil || !recopen(m))
		return;
	if(rectclip(&r, m->r) == 0)
		return;
	if(Dx(r) <= 0 || Dy(r) <= 0)
		return;
	n = bytesperline(r, m->depth)*Dy(r);
	if(n <= 0 || (p = malloc(16+n)) == nil)
		return;
	put32(p+0, (ulong)r.min.x);
	put32(p+4, (ulong)r.min.y);
	put32(p+8, (ulong)r.max.x);
	put32(p+12, (ulong)r.max.y);
	if(unloadmemimage(m, r, p+16, n) != n){
		free(p);
		return;
	}
	recwrite('P', 0, p, 16+n);
	free(p);
}

void
drawrecclient(int type, int id)
{
	recwrite(type, id, nil, 0);
}

void
drawrecwrite(int type, int id, void *a, long n)
{
	recwrite(type, id, a, n);
}

void
drawrecmark(char *label)
{
	if(recf == nil || recerr || label == nil)
		return;
	recwrite('M', 0, label, strlen(label));
	if(recf != nil && fflush(recf) != 0)
		recfail();
}

/*
 * Flush buffered records so a watcher can see them.  Called under drawlock
 * like every other entry point; cheap no-op when not recording.
 */
void
drawrecflush(void)
{
	if(recf == nil || recerr)
		return;
	if(fflush(recf) != 0)
		recfail();
}

void
drawrecclose(void)
{
	if(recf == nil)
		return;
	if(fflush(recf) != 0){
		recerr = 1;
		fprint(2, "drawrec: write error, recording stopped\n");
	}
	fclose(recf);
	recf = nil;
	free(recbuf);
	recbuf = nil;
	recdone = 1;
}
