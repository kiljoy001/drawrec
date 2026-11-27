#include "u.h"
#include "lib.h"
#include "dat.h"
#include "fns.h"
#include "error.h"

#include <draw.h>
#include <memdraw.h>
#include <keyboard.h>
#include <cursor.h>
#include "screen.h"

#undef long
#undef ulong

#include <fcntl.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/stat.h>

#define ulong p9_ulong

#include "null.h"
#include "drawrec.h"

Memimage*	gscreen;
ulong		nullflushes;

static char*	snarfbuf;
static char*	ctlpath;

extern char*	geometry;

static struct {
	char*	name;
	Rune	r;
} names[] = {
	{ "enter",	'\n' },
	{ "esc",	Kesc },
	{ "tab",	'\t' },
	{ "backspace",	Kbs },
	{ "del",	Kdel },
	{ "up",		Kup },
	{ "down",	Kdown },
	{ "left",	Kleft },
	{ "right",	Kright },
	{ "home",	Khome },
	{ "end",	Kend },
	{ "pgup",	Kpgup },
	{ "pgdown",	Kpgdown },
	{ "ins",	Kins },
	{ "f1",		KF|1 },
	{ "f2",		KF|2 },
	{ "f3",		KF|3 },
	{ "f4",		KF|4 },
	{ "f5",		KF|5 },
	{ "f6",		KF|6 },
	{ "f7",		KF|7 },
	{ "f8",		KF|8 },
	{ "f9",		KF|9 },
	{ "f10",	KF|10 },
	{ "f11",	KF|11 },
	{ "f12",	KF|12 },
	{ "shift",	Kshift },
	{ "ctl",	Kctl },
	{ "alt",	Kalt },
	{ "space",	' ' },
};

static int
digit(int c)
{
	return c >= '0' && c <= '9';
}

/*
 * Parse WxH, with an optional leading '='.  Any geometry offsets
 * following the height are ignored.
 */
static int
nullgeom(char *s, int *wp, int *hp)
{
	char *p;
	ulong w, h;

	p = s;
	if(*p == '=')
		p++;
	if(!digit((uchar)*p))
		return 0;
	w = strtoul(p, &p, 10);
	if(*p != 'x' && *p != 'X')
		return 0;
	p++;
	if(!digit((uchar)*p))
		return 0;
	h = strtoul(p, &p, 10);
	if(w == 0 || h == 0)
		return 0;
	*wp = w;
	*hp = h;
	return 1;
}

static int
numb(char *s, ulong *v)
{
	char *e;

	if(*s == '\0' || *s == '-')
		return 0;
	*v = strtoul(s, &e, 0);
	return *e == '\0';
}

static void
nullkey(Rune r)
{
	kbdkey(r, 1);
	kbdkey(r, 0);
}

/*
 * "sync" reply for the harness: flush the recorder, then atomically write
 * "sync FLUSHES BYTES" to DRAWNULL_CTL.sync.  The byte count is the log
 * size after the flush, so a waiter can see that recording caught up.
 */
static void
nullsync(void)
{
	char *path, *tmp, *rec, line[128];
	struct stat st;
	long long bytes;
	int fd, len, n;

	if(ctlpath == nil)
		return;
	len = strlen(ctlpath);
	path = malloc(len+6);
	tmp = malloc(len+10);
	if(path == nil || tmp == nil){
		free(path);
		free(tmp);
		return;
	}
	snprint(path, len+6, "%s.sync", ctlpath);
	snprint(tmp, len+10, "%s.sync.tmp", ctlpath);

	qlock(&drawlock);
	drawrecflush();
	bytes = 0;
	rec = getenv("DRAWREC");
	if(rec != nil && stat(rec, &st) == 0)
		bytes = (long long)st.st_size;
	n = snprint(line, sizeof line, "sync %d %lld\n", (int)nullflushes, bytes);
	qunlock(&drawlock);

	fd = open(tmp, O_WRONLY|O_CREAT|O_TRUNC, 0666);
	if(fd < 0)
		goto out;
	if(write(fd, line, n) != n){
		close(fd);
		remove(tmp);
		goto out;
	}
	close(fd);
	if(rename(tmp, path) < 0)
		remove(tmp);
out:
	free(path);
	free(tmp);
}

static void
nullctl(char *line)
{
	char *f[5];
	int i, n, w, h;
	ulong v, x, y, b;
	Rune r;

	n = tokenize(line, f, nelem(f));
	if(n == 0)
		return;

	if(strcmp(f[0], "mouse") == 0){
		if(n != 4
		|| !numb(f[1], &x) || x > 0x7fffffff
		|| !numb(f[2], &y) || y > 0x7fffffff
		|| !numb(f[3], &b)){
			fprint(2, "null: usage: mouse X Y BUTTONS\n");
			return;
		}
		absmousetrack(x, y, b, ticks());
		return;
	}
	if(strcmp(f[0], "key") == 0){
		if(n != 2){
			fprint(2, "null: usage: key RUNE\n");
			return;
		}
		if(strlen(f[1]) > 1 && digit((uchar)f[1][0])){
			if(!numb(f[1], &v) || v > Runemax){
				fprint(2, "null: bad key %s\n", f[1]);
				return;
			}
			r = v;
		}else if(chartorune(&r, f[1]) <= 0){
			fprint(2, "null: bad key %s\n", f[1]);
			return;
		}
		nullkey(r);
		return;
	}
	if(strcmp(f[0], "keyname") == 0){
		if(n != 2){
			fprint(2, "null: usage: keyname NAME\n");
			return;
		}
		for(i=0; i<nelem(names); i++)
			if(strcmp(f[1], names[i].name) == 0){
				nullkey(names[i].r);
				return;
			}
		fprint(2, "null: unknown key name %s\n", f[1]);
		return;
	}
	if(strcmp(f[0], "resize") == 0){
		if(n != 3 || !numb(f[1], &v) || v == 0 || v > 0x7fffffff){
			fprint(2, "null: usage: resize W H\n");
			return;
		}
		w = v;
		if(!numb(f[2], &v) || v == 0 || v > 0x7fffffff){
			fprint(2, "null: usage: resize W H\n");
			return;
		}
		h = v;
		screenresize(Rect(0, 0, w, h));
		return;
	}
	if(strcmp(f[0], "shot") == 0){
		if(n != 2){
			fprint(2, "null: usage: shot PATH\n");
			return;
		}
		if(nullshot(f[1]) < 0)
			fprint(2, "null: shot %s failed\n", f[1]);
		return;
	}
	if(strcmp(f[0], "mark") == 0){
		if(n != 2){
			fprint(2, "null: usage: mark LABEL\n");
			return;
		}
		qlock(&drawlock);
		drawrecmark(f[1]);
		qunlock(&drawlock);
		return;
	}
	if(strcmp(f[0], "sync") == 0){
		nullsync();
		return;
	}
	if(strcmp(f[0], "quit") == 0){
		qlock(&drawlock);
		drawrecclose();
		exit(0);
		return;
	}

	fprint(2, "null: unknown command %s\n", f[0]);
}

static void
nullctlproc(void *v)
{
	char *path;
	char buf[1024], line[1024];
	int fd, i, n, len, over;

	path = v;
	if(mkfifo(path, 0600) < 0 && errno != EEXIST){
		fprint(2, "null: mkfifo %s: %s\n", path, strerror(errno));
		return;
	}
	if((fd = open(path, O_RDWR)) < 0){
		fprint(2, "null: open %s: %s\n", path, strerror(errno));
		return;
	}
	len = 0;
	over = 0;
	for(;;){
		if((n = read(fd, buf, sizeof buf)) < 0){
			if(errno == EINTR)
				continue;
			fprint(2, "null: read %s: %s\n", path, strerror(errno));
			break;
		}
		if(n == 0)
			continue;
		for(i=0; i<n; i++){
			if(buf[i] == '\n'){
				if(!over){
					line[len] = '\0';
					nullctl(line);
				}
				len = 0;
				over = 0;
			}else if(!over){
				if(len < (int)sizeof line - 1)
					line[len++] = buf[i];
				else
					over = 1;
			}
		}
	}
	close(fd);
}

void
screensize(Rectangle r, ulong chan)
{
	Memimage *m;

	m = allocmemimage(r, chan);
	if(m == nil)
		return;
	if(gscreen != nil)
		freememimage(gscreen);	/* devdraw holds its own ref to the data */
	gscreen = m;
	gscreen->clipr = ZR;	/* term.c's resizeproc sets clipr, then redraws */
}

void
screeninit(void)
{
	Rectangle r;
	char *s;
	ulong chan, c;
	int w, h;

	memimageinit();

	r = Rect(0, 0, 1024, 768);
	if((s = getenv("DRAWNULL_SIZE")) != nil && nullgeom(s, &w, &h))
		r = Rect(0, 0, w, h);
	if(geometry != nil && nullgeom(geometry, &w, &h))
		r = Rect(0, 0, w, h);

	chan = XRGB32;
	if((s = getenv("DRAWNULL_CHAN")) != nil){
		if((c = strtochan(s)) != 0)
			chan = c;
		else
			fprint(2, "null: bad DRAWNULL_CHAN %s\n", s);
	}

	screensize(r, chan);
	if(gscreen == nil)
		panic("screensize failed");
	gscreen->clipr = r;

	if((s = getenv("DRAWNULL_CTL")) != nil){
		ctlpath = strdup(s);
		kproc("nullctl", nullctlproc, strdup(s));
	}

	qlock(&drawlock);
	terminit();
	flushmemscreen(gscreen->clipr);
	qunlock(&drawlock);
}

Memdata*
attachscreen(Rectangle *r, ulong *chan, int *depth, int *width, int *softscreen)
{
	*r = gscreen->clipr;
	*chan = gscreen->chan;
	*depth = gscreen->depth;
	*width = gscreen->width;
	*softscreen = 1;

	gscreen->data->ref++;
	return gscreen->data;
}

void
flushmemscreen(Rectangle r)
{
	USED(r);
	nullflushes++;
}

void
getcolor(ulong i, ulong *r, ulong *g, ulong *b)
{
	ulong v;

	v = cmap2rgb(i);
	*r = (v>>16)&0xFF;
	*g = (v>>8)&0xFF;
	*b = v&0xFF;
}

void
setcolor(ulong i, ulong r, ulong g, ulong b)
{
	USED(i);
	USED(r);
	USED(g);
	USED(b);
}

char*
clipread(void)
{
	if(snarfbuf)
		return strdup(snarfbuf);
	return nil;
}

int
clipwrite(char *buf)
{
	if(snarfbuf)
		free(snarfbuf);
	snarfbuf = strdup(buf);
	return 0;
}

void
guimain(void)
{
	cpubody();
}

void
mouseset(Point p)
{
	USED(p);
}

void
setcursor(void)
{
}

void
titlewrite(char *buf)
{
	USED(buf);
}

/*
 * Write the screen as a binary PPM (P6).  RGB24 is stored b,g,r
 * in memory, so swap the red and blue bytes before writing.
 */
static int
nullpixels(uchar **bufp, Rectangle *rp, int w, int h)	/* drawlock held */
{
	Memimage *m;
	Rectangle r, cr;
	uchar *buf, *p;
	int n;

	if(gscreen == nil)
		return -1;
	r = gscreen->clipr;
	if(badrect(r) || Dx(r) <= 0 || Dy(r) <= 0)
		return -1;
	if(w <= 0 || h <= 0){
		w = Dx(r);
		h = Dy(r);
	}
	if(w < Dx(r) || h < Dy(r))
		return -1;
	cr = Rect(0, 0, w, h);
	n = w*h*3;
	m = allocmemimage(cr, RGB24);
	buf = nil;
	if(m != nil){
		memfillcolor(m, 0x000000FF);
		memimagedraw(m, Rect(0, 0, Dx(r), Dy(r)), gscreen, r.min, nil, ZP, S);
		if((buf = malloc(n)) != nil)
			n = unloadmemimage(m, m->r, buf, n);
		freememimage(m);
	}
	if(buf == nil || n != w*h*3){
		free(buf);
		return -1;
	}
	for(p=buf; p<buf+n; p+=3){
		uchar t;

		t = p[0];
		p[0] = p[2];
		p[2] = t;
	}
	*bufp = buf;
	*rp = cr;
	return n;
}

static int
nullwriteppm(int fd, uchar *buf, Rectangle r, int n)
{
	char hdr[64];
	int hlen;

	hlen = snprint(hdr, sizeof hdr, "P6\n%d %d\n255\n", Dx(r), Dy(r));
	if(write(fd, hdr, hlen) != hlen || write(fd, buf, n) != n)
		return -1;
	return 0;
}

static int
nullppmf(int fd, int w, int h)
{
	uchar *buf;
	Rectangle r;
	int n, rv;

	buf = nil;
	qlock(&drawlock);
	n = nullpixels(&buf, &r, w, h);
	if(n < 0)
		rv = -1;
	else
		rv = nullwriteppm(fd, buf, r, n);
	qunlock(&drawlock);
	free(buf);
	return rv;
}

int
nullppm(int fd)
{
	return nullppmf(fd, 0, 0);
}

int
nullppmsize(int fd, int w, int h)
{
	return nullppmf(fd, w, h);
}

int
nullshot(char *path)
{
	uchar *buf;
	Rectangle r;
	char *tmp;
	int fd, n, rv;

	tmp = malloc(strlen(path)+5);
	if(tmp == nil)
		return -1;
	strcpy(tmp, path);
	strcat(tmp, ".tmp");
	fd = open(tmp, O_WRONLY|O_CREAT|O_TRUNC, 0666);
	if(fd < 0){
		free(tmp);
		return -1;
	}

	buf = nil;
	qlock(&drawlock);
	drawrecmark(path);
	n = nullpixels(&buf, &r, 0, 0);
	if(n < 0)
		rv = -1;
	else
		rv = nullwriteppm(fd, buf, r, n);
	qunlock(&drawlock);
	free(buf);
	close(fd);
	if(rv < 0){
		remove(tmp);
		free(tmp);
		return -1;
	}
	if(rename(tmp, path) < 0){
		remove(tmp);
		free(tmp);
		return -1;
	}
	free(tmp);
	return 0;
}
