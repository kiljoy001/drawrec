/*
 * drawclient: a local /dev/draw client used to test drawrec.
 *
 * It boots drawterm's kernel the way main.c does, then speaks the draw
 * protocol through the kernel's own syscalls.  In the default scripted
 * mode it draws a few scenes, prints on the console, takes screenshots,
 * resizes the screen once and attaches the new screen by name.  In
 * interactive mode (-i) it draws at the mouse and types keys until the
 * harness quits it through gui-null's control FIFO.
 */

#include "u.h"
#include "lib.h"
#include "kern/dat.h"
#include "kern/fns.h"
#include "user.h"

#include <draw.h>
#include <memdraw.h>
#include "kern/screen.h"

#include "../gui-null/null.h"

char *argv0;

/*
 * gui-null's screeninit() reads the -g geometry global, and guimain()
 * calls cpubody(); drawclient never uses either, but linking gui-null
 * (for nullshot) requires the symbols.
 */
char *geometry;
void
cpubody(void)
{
}

enum {
	Cblack,
	Cred,
	Cgreen,
	Cblue,
	Cwhite,
	Cgrey,
	Cyellow,
	Cmagenta,
	Ncol,

	Maskid = 20,
	Checkid = 21,
	Fontid = 30,
	Screenid = 50,
	Winid = 51,
	Newscr = 1,

	Maxmsg = 8192,
};

static int	colid[Ncol] = { 10, 11, 12, 13, 14, 15, 16, 17 };
static ulong	colval[Ncol] = {
	0x000000FF, 0xFF0000FF, 0x00FF00FF, 0x0000FFFF,
	0xFFFFFFFF, 0x808080FF, 0xFFFF00FF, 0xFF00FFFF,
};

static int	ctlfd = -1;
static int	datafd = -1;
static FILE*	sentf;
static char*	shotdir;
static int	nshot;

static int	clientid;
static Rectangle scr;
static ulong	scrchan;

static int	fontheight = 16;
static int	fontascent = 8;

static int	mousefd = -1;
static int	kbdfd = -1;
static int	curx, cury;
static int	stepms = 20;
static int	drawid;			/* interactive drawing target */
static char	wname[64];		/* current screen name in interactive mode */

static void
usage(void)
{
	fprintf(stderr, "usage: %s [-i] [-d shotdir] [-w sentfile] [-s ms]\n", argv0);
	exit(2);
}

static void
fatal(char *msg)
{
	char err[ERRMAX];

	err[0] = 0;
	errstr(err, sizeof err);
	fprintf(stderr, "drawclient: %s%s%s\n", msg, err[0] ? ": " : "", err);
	fflush(stderr);
	exit(1);
}

/*
 * Message builders.  A draw message has little-endian integers;
 * BPLONG/BPSHORT from draw.h write them that way.
 */
static uchar*
putlong(uchar *p, long v)
{
	BPLONG(p, v);
	return p+4;
}

static uchar*
putshort(uchar *p, int v)
{
	BPSHORT(p, v);
	return p+2;
}

static uchar*
putrect(uchar *p, Rectangle r)
{
	p = putlong(p, r.min.x);
	p = putlong(p, r.min.y);
	p = putlong(p, r.max.x);
	p = putlong(p, r.max.y);
	return p;
}

static uchar*
putpoint(uchar *p, Point q)
{
	p = putlong(p, q.x);
	p = putlong(p, q.y);
	return p;
}

static void
bsend(uchar *b, int n)
{
	uchar h[4];

	if(write(datafd, b, n) != n)
		fatal("write draw data");
	if(sentf != nil){
		BPLONG(h, n);
		if(fwrite(h, 1, 4, sentf) != 4 || fwrite(b, 1, n, sentf) != n)
			fatal("write sent file");
	}
}

static void
balloc(int id, int scrnid, int refresh, ulong chan, int repl, Rectangle r, ulong value)
{
	uchar b[64], *p;

	p = b;
	*p++ = 'b';
	p = putlong(p, id);
	p = putlong(p, scrnid);
	*p++ = refresh;
	p = putlong(p, chan);
	*p++ = repl;
	p = putrect(p, r);
	p = putrect(p, r);
	p = putlong(p, value);
	bsend(b, p-b);
}

static void
bdraw(int dst, int src, int mask, Rectangle r, Point sp, Point mp)
{
	uchar b[64], *p;

	p = b;
	*p++ = 'd';
	p = putlong(p, dst);
	p = putlong(p, src);
	p = putlong(p, mask);
	p = putrect(p, r);
	p = putpoint(p, sp);
	p = putpoint(p, mp);
	bsend(b, p-b);
}

static void
bline(int dst, Point p0, Point p1, int thickness, int colour)
{
	uchar b[64], *p;

	p = b;
	*p++ = 'L';
	p = putlong(p, dst);
	p = putpoint(p, p0);
	p = putpoint(p, p1);
	p = putlong(p, Endsquare);
	p = putlong(p, Endsquare);
	p = putlong(p, thickness);
	p = putlong(p, colid[colour]);
	p = putpoint(p, ZP);
	bsend(b, p-b);
}

static void
bellipse(int dst, Point c, int a, int bb, int thickness, int colour)
{
	uchar b[64], *p;

	p = b;
	*p++ = 'e';
	p = putlong(p, dst);
	p = putlong(p, colid[colour]);
	p = putpoint(p, c);
	p = putlong(p, a);
	p = putlong(p, bb);
	p = putlong(p, thickness);
	p = putpoint(p, ZP);
	p = putlong(p, 0);	/* no arc angles */
	p = putlong(p, 0);
	bsend(b, p-b);
}

static void
btext(int dst, Point p, Rectangle clipr, int colour, char *s)
{
	uchar b[512], *q;
	int i, n;

	n = strlen(s);
	if(n > 200)
		n = 200;
	q = b;
	*q++ = 's';
	q = putlong(q, dst);
	q = putlong(q, colid[colour]);
	q = putlong(q, Fontid);
	q = putpoint(q, p);
	q = putrect(q, clipr);
	q = putpoint(q, ZP);
	q = putshort(q, n);
	for(i=0; i<n; i++)
		q = putshort(q, (uchar)s[i]);
	bsend(b, q-b);
}

static void
bstring(int dst, Point p, int colour, char *s)
{
	btext(dst, p, scr, colour, s);
}

static void
battach(int id, char *name)
{
	uchar b[128], *p;
	int j;

	j = strlen(name);
	if(j > 100)
		fatal("screen name too long");
	p = b;
	*p++ = 'n';
	p = putlong(p, id);
	*p++ = j;
	memmove(p, name, j);
	p += j;
	bsend(b, p-b);
}

static void
bflush(void)
{
	uchar b[1];

	b[0] = 'v';
	bsend(b, 1);
}

static void
bscreen(int id, int imageid, int fillid, int public)
{
	uchar b[32], *p;

	p = b;
	*p++ = 'A';
	p = putlong(p, id);
	p = putlong(p, imageid);
	p = putlong(p, fillid);
	*p++ = public;
	bsend(b, p-b);
}

static void
borigin(int id, Point log, Point sc)
{
	uchar b[32], *p;

	p = b;
	*p++ = 'o';
	p = putlong(p, id);
	p = putpoint(p, log);
	p = putpoint(p, sc);
	bsend(b, p-b);
}

static void
btop(int id)
{
	uchar b[16], *p;

	p = b;
	*p++ = 't';
	*p++ = 1;
	p = putshort(p, 1);
	p = putlong(p, id);
	bsend(b, p-b);
}

/*
 * Read the 144-byte info line from the client's ctl file.  Reads also
 * tell us the client id and the current screen geometry.
 */
static void
getinfo(void)
{
	char buf[200], chans[16];
	int n, cid, iid, repl, x0, y0, x1, y1, cx0, cy0, cx1, cy1;

	n = read(ctlfd, buf, sizeof buf - 1);
	if(n <= 0)
		fatal("read draw ctl");
	buf[n] = 0;
	if(sscanf(buf, "%d %d %15s %d %d %d %d %d %d %d %d %d",
		&cid, &iid, chans, &repl,
		&x0, &y0, &x1, &y1, &cx0, &cy0, &cx1, &cy1) != 12)
		fatal("parse draw ctl");
	clientid = cid;
	scr = Rect(x0, y0, x1, y1);
	if((scrchan = strtochan(chans)) == 0)
		scrchan = XRGB32;
}

static void
opendraw(void)
{
	char path[64];

	if((ctlfd = open("/dev/draw/new", ORDWR)) < 0)
		fatal("open /dev/draw/new");
	getinfo();
	snprint(path, sizeof path, "/dev/draw/%d/data", clientid);
	if((datafd = open(path, OWRITE)) < 0)
		fatal("open draw data");
}

static int
readwinname(char *buf, int n)
{
	int fd, m;

	if((fd = open("/dev/winname", OREAD)) < 0)
		return -1;
	m = read(fd, buf, n-1);
	close(fd);
	if(m < 0)
		return -1;
	buf[m] = 0;
	return 0;
}

static void
fillrect(int dst, int colour, Rectangle r)
{
	if(Dx(r) <= 0 || Dy(r) <= 0)
		return;
	bdraw(dst, colid[colour], Maskid, r, ZP, ZP);
}

static void
borderrect(int dst, int colour, Rectangle r, int t)
{
	fillrect(dst, Cblack, r);
	fillrect(dst, colour, insetrect(r, t));
}

static void
shot(void)
{
	char path[512];

	nshot++;
	snprint(path, sizeof path, "%s/shot-%02d.ppm", shotdir, nshot);
	if(nullshot(path) < 0)
		fatal("nullshot");
}

static void
bcclip(int id, int repl)
{
	uchar b[32], *p;

	p = b;
	*p++ = 'c';
	p = putlong(p, id);
	*p++ = repl;
	p = putrect(p, Rect(-0x3FFFFFF, -0x3FFFFFF, 0x3FFFFFF, 0x3FFFFFF));
	bsend(b, p-b);
}

static void
colours(void)
{
	int i;

	for(i=0; i<Ncol; i++){
		balloc(colid[i], 0, Refbackup, XRGB32, 1, Rect(0,0,1,1), colval[i]);
		bcclip(colid[i], 1);
	}
	balloc(Maskid, 0, Refbackup, GREY1, 1, Rect(0,0,1,1), 0xFFFFFFFF);
	bcclip(Maskid, 1);
}

static void
loadcheck(void)
{
	uchar pat[8] = { 0xAA, 0x55, 0xAA, 0x55, 0xAA, 0x55, 0xAA, 0x55 };
	uchar b[64], *p;
	Rectangle r;

	r = Rect(0, 0, 8, 8);
	balloc(Checkid, 0, Refbackup, GREY1, 1, r, 0);
	bcclip(Checkid, 1);
	p = b;
	*p++ = 'y';
	p = putlong(p, Checkid);
	p = putrect(p, r);
	memmove(p, pat, sizeof pat);
	p += sizeof pat;
	bsend(b, p-b);
}

static void
loadchars(Fontchar *fc, int n)
{
	uchar b[64], *p;
	Rectangle r;
	int i;

	for(i=0; i<n; i++){
		r = Rect(fc[i].x, fc[i].top, fc[i+1].x, fc[i].bottom);
		p = b;
		*p++ = 'l';
		p = putlong(p, Fontid);
		p = putlong(p, Fontid);
		p = putshort(p, i);
		p = putrect(p, r);
		p = putpoint(p, r.min);
		*p++ = fc[i].left;
		*p++ = fc[i].width;
		bsend(b, p-b);
	}
}

static void
loadfont(void)
{
	uchar *raw, *p0, *img, *hdr, *fcp, *p;
	int i, ld, n, nimg, depth;
	Rectangle r;
	Fontchar *fc;
	ulong chan;
	uchar b[Maxmsg];

	raw = malloc(sizeofdefont+4);
	if(raw == nil)
		fatal("font allocation");
	p0 = raw;
	while((uintptr)p0 & 3)
		p0++;
	memmove(p0, defontdata, sizeofdefont);

	ld = atoi((char*)p0);
	r = Rect(atoi((char*)p0+12), atoi((char*)p0+24),
		atoi((char*)p0+36), atoi((char*)p0+48));
	img = p0+60;
	chan = drawld2chan[ld];
	depth = chantodepth(chan);
	nimg = Dy(r)*wordsperline(r, depth)*4;
	hdr = img + nimg;
	n = atoi((char*)hdr);
	fontheight = atoi((char*)hdr+12);
	fontascent = atoi((char*)hdr+24);
	fcp = hdr+36;
	if(n <= 0 || n > 4096)
		fatal("bad default font");

	fc = malloc((n+1)*sizeof(Fontchar));
	if(fc == nil)
		fatal("font char allocation");
	for(i=0; i<=n; i++){
		fc[i].x = fcp[0]|fcp[1]<<8;
		fc[i].top = fcp[2];
		fc[i].bottom = fcp[3];
		fc[i].left = fcp[4];
		fc[i].width = fcp[5];
		fcp += 6;
	}

	balloc(Fontid, 0, Refbackup, chan, 0, r, 0);
	p = b;
	*p++ = 'y';
	p = putlong(p, Fontid);
	p = putrect(p, r);
	memmove(p, img, nimg);
	p += nimg;
	bsend(b, p-b);

	p = b;
	*p++ = 'i';
	p = putlong(p, Fontid);
	p = putlong(p, n);
	*p++ = fontascent;
	bsend(b, p-b);

	loadchars(fc, n);
	free(fc);
	free(raw);
}

static void
animatebox(void)
{
	Point prev;
	int i, x, y, w, h;

	w = 60;
	h = 45;
	y = scr.min.y+230;
	prev = Pt(scr.min.x+20, y);
	for(i=0; i<40; i++){
		x = scr.min.x+20 + (Dx(scr)-40-w)*i/39;
		fillrect(0, Cwhite, Rect(prev.x, prev.y, prev.x+w, prev.y+h));
		fillrect(0, Cred, Rect(x, y, x+w, y+h));
		bflush();
		osmsleep(stepms);
		prev = Pt(x, y);
	}
	fillrect(0, Cwhite, Rect(prev.x, prev.y, prev.x+w, prev.y+h));
	bflush();
}

static void
scene1(void)
{
	fillrect(0, Cwhite, scr);
	animatebox();
	borderrect(0, Cred, Rect(scr.min.x+40, scr.min.y+40,
		scr.min.x+300, scr.min.y+200), 3);
	borderrect(0, Cgreen, Rect(scr.min.x+340, scr.min.y+40,
		scr.min.x+600, scr.min.y+200), 3);
	bline(0, Pt(scr.min.x+40, scr.min.y+240), Pt(scr.min.x+300, scr.min.y+360), 3, Cblue);
	bellipse(0, Pt(scr.min.x+450, scr.min.y+300), 110, 70, 3, Cyellow);
	bstring(0, Pt(scr.min.x+40, scr.min.y+420), Cblack, "scene 1: rects, line, ellipse");
	print("drawclient: scene 1\n");
	bflush();
	osmsleep(stepms);
	shot();
}

static void
scene2(void)
{
	Point np;
	Rectangle wr;
	int i;

	fillrect(0, Cwhite, scr);
	bdraw(0, colid[Cgreen], Checkid, Rect(scr.min.x+330, scr.min.y+240,
		scr.min.x+610, scr.min.y+440), ZP, ZP);

	/* a public screen whose image is the real screen, then a window */
	bscreen(Screenid, 0, colid[Cblue], 1);
	wr = Rect(scr.min.x+80, scr.min.y+260, scr.min.x+360, scr.min.y+420);
	balloc(Winid, Screenid, Refbackup, scrchan, 0, wr, colval[Cyellow]);
	borderrect(Winid, Cblue, wr, 4);
	for(i=0; i<25; i++){
		np = Pt(wr.min.x+8*(i+1), wr.min.y+2*(i+1));
		borigin(Winid, wr.min, np);
		btop(Winid);
		bflush();
		osmsleep(stepms);
	}

	bstring(0, Pt(scr.min.x+40, scr.min.y+455), Cblack,
		"scene 2: mask, window, default font");
	print("drawclient: scene 2\n");
	bflush();
	osmsleep(stepms);
	shot();
}

static void
scene3(void)
{
	fillrect(Newscr, Cwhite, scr);
	borderrect(Newscr, Cmagenta, Rect(scr.min.x+50, scr.min.y+50,
		scr.min.x+350, scr.min.y+220), 4);
	bline(Newscr, Pt(scr.min.x+60, scr.min.y+300), Pt(scr.min.x+700, scr.min.y+420), 4, Cblue);
	bellipse(Newscr, Pt(scr.min.x+550, scr.min.y+150), 120, 90, 4, Cgreen);
	bstring(Newscr, Pt(scr.min.x+40, scr.min.y+470), Cblack,
		"scene 3: after resize to 800x500");
	print("drawclient: scene 3 after resize\n");
	bflush();
	osmsleep(stepms);
	shot();
}

static void
waitresize(char *old)
{
	char name[64];
	int i;

	for(i=0; i<500; i++){
		if(readwinname(name, sizeof name) == 0 && strcmp(name, old) != 0){
			battach(Newscr, name);
			getinfo();
			return;
		}
		osmsleep(10);
	}
	fatal("timeout waiting for resize");
}

static void
drawbox(int x, int y, int b)
{
	if(b & 1)
		fillrect(drawid, Cred, Rect(x-5, y-5, x+6, y+6));
	else if(b & 2)
		fillrect(drawid, Cgreen, Rect(x-5, y-5, x+6, y+6));
	else if(b & 4)
		fillrect(drawid, Cblue, Rect(x-5, y-5, x+6, y+6));
	else
		fillrect(drawid, Cblack, Rect(x-5, y-5, x+6, y+6));
	bflush();
}

static void
mouseproc(void *v)
{
	char buf[64], *p;
	int n, x, y, b;

	USED(v);
	for(;;){
		n = read(mousefd, buf, sizeof buf - 1);
		if(n <= 0){
			osmsleep(100);
			continue;
		}
		buf[n] = 0;
		if(buf[0] != 'm')
			continue;
		x = strtol(buf+1, &p, 10);
		y = strtol(p, &p, 10);
		b = strtol(p, &p, 10);
		drawbox(x, y, b);
	}
}

static void
drawrune(Rune r)
{
	Rectangle cell;
	char s[2];

	if(r == '\n' || r == '\r'){
		curx = scr.min.x+20;
		cury += fontheight;
		if(cury >= scr.max.y)
			cury = scr.min.y+20+fontascent;
		return;
	}
	if(r == 0x08 || r == 0x7f){
		if(curx > scr.min.x+20)
			curx -= 8;
		cell = Rect(curx, cury-fontascent, curx+8, cury-fontascent+fontheight);
		fillrect(drawid, Cwhite, cell);
		bflush();
		return;
	}
	if(r > 255)
		return;
	s[0] = r;
	s[1] = 0;
	cell = Rect(curx, cury-fontascent, curx+8, cury-fontascent+fontheight);
	fillrect(drawid, Cwhite, cell);
	bstring(drawid, Pt(curx, cury), Cblack, s);
	curx += 8;
	if(curx > scr.max.x-20){
		curx = scr.min.x+20;
		cury += fontheight;
		if(cury >= scr.max.y)
			cury = scr.min.y+20+fontascent;
	}
	bflush();
}

static void
kbdproc(void *v)
{
	char c[UTFmax];
	Rune r;
	int n, nc;

	USED(v);
	nc = 0;
	for(;;){
		n = read(kbdfd, c+nc, 1);
		if(n <= 0){
			osmsleep(100);
			continue;
		}
		nc++;
		if(fullrune(c, nc)){
			chartorune(&r, c);
			nc = 0;
			drawrune(r);
		}
		if(nc >= UTFmax)
			nc = 0;
	}
}

static void
watchresize(void *v)
{
	char name[64];
	int id;

	USED(v);
	id = 2;
	for(;;){
		osmsleep(50);
		if(readwinname(name, sizeof name) < 0)
			continue;
		if(strcmp(name, wname) == 0)
			continue;
		battach(id, name);
		getinfo();
		drawid = id;
		id++;
		snprint(wname, sizeof wname, "%s", name);
		curx = scr.min.x+20;
		cury = scr.min.y+20+fontascent;
	}
}

static void
interactmain(void)
{
	int consctl;

	snprint(wname, sizeof wname, "%s", "");
	if(readwinname(wname, sizeof wname) < 0)
		wname[0] = 0;
	drawid = 0;
	fillrect(drawid, Cwhite, scr);
	bflush();
	curx = scr.min.x+20;
	cury = scr.min.y+20+fontascent;
	print("drawclient: interactive, waiting for input\n");
	if((mousefd = open("/dev/mouse", OREAD)) < 0)
		fatal("open /dev/mouse");
	if((consctl = open("/dev/consctl", OWRITE)) < 0)
		fatal("open /dev/consctl");
	if(write(consctl, "rawon", 5) != 5)
		fatal("consctl rawon");
	/* keep consctl open: closing the last one turns raw mode off */
	kbdfd = 0;	/* /dev/cons; drawterm has no /dev/kbd */
	kproc("mouse", mouseproc, nil);
	kproc("kbd", kbdproc, nil);
	kproc("resize", watchresize, nil);
	for(;;)
		osmsleep(1000);
}

static void
boot(void)
{
	extern ulong kerndate;

	eve = "drawclient";
	kerndate = seconds();
	osinit();
	procinit0();
	printinit();
	chandevreset();
	chandevinit();
	quotefmtinstall();

	if(bind("#c", "/dev", MBEFORE) < 0)
		fatal("bind #c");
	if(bind("#e", "/env", MREPL|MCREATE) < 0)
		fatal("bind #e");
	if(bind("#U", "/root", MREPL) < 0)
		fatal("bind #U");
	if(bind("#i", "/dev", MBEFORE) < 0)
		fatal("bind #i");
	if(bind("#m", "/dev", MBEFORE) < 0)
		fatal("bind #m");

	if(open("/dev/cons", OREAD) != 0)
		fatal("open /dev/cons for read");
	if(open("/dev/cons", OWRITE) != 1)
		fatal("open /dev/cons for write");
	if(open("/dev/cons", OWRITE) != 2)
		fatal("open /dev/cons for write");
}

int
main(int argc, char **argv)
{
	char oldname[64];
	int i, interact;

	argv0 = argv[0];
	interact = 0;
	for(i=1; i<argc; i++){
		if(strcmp(argv[i], "-i") == 0)
			interact = 1;
		else if(strcmp(argv[i], "-d") == 0){
			if(++i >= argc)
				usage();
			shotdir = argv[i];
		}else if(strcmp(argv[i], "-w") == 0){
			if(++i >= argc)
				usage();
			if((sentf = fopen(argv[i], "wb")) == nil){
				fprintf(stderr, "drawclient: cannot create %s\n", argv[i]);
				return 1;
			}
		}else if(strcmp(argv[i], "-s") == 0){
			if(++i >= argc)
				usage();
			stepms = strtol(argv[i], nil, 0);
			if(stepms < 0)
				usage();
		}else
			usage();
	}
	if(shotdir == nil)
		shotdir = ".";

	boot();
	opendraw();
	colours();
	loadcheck();
	loadfont();

	if(interact){
		interactmain();
		return 0;
	}

	if(readwinname(oldname, sizeof oldname) < 0)
		fatal("read /dev/winname");

	scene1();
	scene2();
	bflush();
	osmsleep(stepms);

	screenresize(Rect(0, 0, 800, 500));
	waitresize(oldname);

	scene3();
	bflush();
	osmsleep(stepms);

	close(datafd);
	datafd = -1;
	close(ctlfd);
	ctlfd = -1;

	shot();		/* final state, after the client was freed */

	if(sentf != nil){
		fflush(sentf);
		fclose(sentf);
		sentf = nil;
	}
	return 0;
}
