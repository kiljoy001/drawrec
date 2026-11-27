/*
 * drawreplay: replay a drawrec log through drawterm's own devdraw.
 *
 * The log is applied to the same kernel devices, memdraw and memlayer
 * code that produced it: screen resizes use screensize/deletescreenimage/
 * resetscreenimage as term.c's resizeproc does, 'P' records are loaded
 * with loadmemimage, and client records are written to /dev/draw as the
 * live program wrote them.  Frames come from gui-null's nullppm, the
 * same code that wrote the live screenshots.
 *
 * Before the kernel touches the screen, DRAWNULL_SIZE and DRAWNULL_CHAN
 * are set from the log header and DRAWREC/DRAWNULL_CTL are removed, so
 * replay neither records nor listens to a control FIFO.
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

/* gui-null refers to these; the replayer has no cpubody of its own */
char *geometry;
void
cpubody(void)
{
}

typedef struct Rec Rec;
struct Rec
{
	int	type;
	ulong	id;
	uvlong	t;
	uint	len;
	uchar	*data;
};

typedef struct Reclog Reclog;
struct Reclog
{
	Rectangle	r;
	Rectangle	clipr;
	ulong		chan;
	Rec		*rec;
	int		nrec;
};

typedef struct Client Client;
struct Client
{
	int	ctl;
	int	data;
	int	cmap;
	int	cid;
};

static Reclog	logdat;
static Client	*clients;
static int	nclients;

static int	verbose;
static char	*markdir;
static int	markmode;
static int	framemode;
static int	ratemode;
static int	stillmode;
static int	canvas;
static int	canvasw, canvash;
static double	fps = 30;
static double	start;
static double	end;
static double	stillt;
static uvlong	startns, endns;
static char	*out = "-";
static int	nemit;
static ulong	lastflush;
static int	writeerrors;
static int	sawS;

static void
usage(void)
{
	fprintf(stderr, "usage: %s [-v] [-c] [-m DIR] [-f] [-r FPS] [-s START] [-e END] [-t T] [-o OUT] LOG\n", argv0);
	exit(2);
}

static void
fatal(char *msg)
{
	char err[ERRMAX];

	err[0] = 0;
	errstr(err, sizeof err);
	fprintf(stderr, "drawreplay: %s%s%s\n", msg, err[0] ? ": " : "", err);
	fflush(stderr);
	exit(1);
}

static void
badlog(char *msg)
{
	fprintf(stderr, "drawreplay: bad log: %s\n", msg);
	exit(1);
}

static ulong
le32(uchar *p)
{
	return (ulong)p[0] | (ulong)p[1]<<8 | (ulong)p[2]<<16 | (ulong)p[3]<<24;
}

static uvlong
le64(uchar *p)
{
	uvlong v;
	int i;

	v = 0;
	for(i=7; i>=0; i--)
		v = v<<8 | p[i];
	return v;
}

static Rectangle
getrect(uchar *p)
{
	Rectangle r;

	r.min.x = le32(p+0);
	r.min.y = le32(p+4);
	r.max.x = le32(p+8);
	r.max.y = le32(p+12);
	return r;
}

static uvlong
secs2ns(double s)
{
	if(s <= 0)
		return 0;
	return (uvlong)(s*1e9 + 0.5);
}

static uchar*
loadfile(char *path, long *np)
{
	FILE *f;
	uchar *p;
	long n;

	if((f = fopen(path, "rb")) == nil){
		fprintf(stderr, "drawreplay: %s: %s\n", path, strerror(errno));
		exit(1);
	}
	if(fseek(f, 0, SEEK_END) != 0 || (n = ftell(f)) < 0 || fseek(f, 0, SEEK_SET) != 0){
		fprintf(stderr, "drawreplay: %s: seek failed\n", path);
		exit(1);
	}
	p = malloc(n+1);
	if(p == nil || (n > 0 && fread(p, 1, n, f) != n)){
		fprintf(stderr, "drawreplay: %s: read failed\n", path);
		exit(1);
	}
	fclose(f);
	*np = n;
	return p;
}

static void
parselog(uchar *p, long n)
{
	Rec *r;
	long pos;
	uint hlen, len;
	int i;
	ulong maxid;

	if(n < 16 || memcmp(p, "DRAWREC\n", 8) != 0)
		badlog("bad magic");
	if(le32(p+8) != 1)
		badlog("unsupported version");
	hlen = le32(p+12);
	if(hlen < 44)
		badlog("short header");
	if(16+(long)hlen > n)
		badlog("truncated header");
	logdat.r = getrect(p+16+8);
	logdat.clipr = getrect(p+16+24);
	logdat.chan = le32(p+16+40);

	logdat.rec = malloc((n/20+1)*sizeof(Rec));
	if(logdat.rec == nil)
		badlog("out of memory");

	pos = 16+(long)hlen;
	logdat.nrec = 0;
	while(pos < n){
		if(n-pos < 20)
			badlog("trailing bytes");
		len = le32(p+pos);
		if(len > n-pos-20)
			badlog("truncated record");
		r = &logdat.rec[logdat.nrec++];
		r->type = p[pos+4];
		r->id = le32(p+pos+8);
		r->t = le64(p+pos+12);
		r->len = len;
		r->data = p+pos+20;
		pos += 20+(long)len;
	}

	maxid = 0;
	for(i=0; i<logdat.nrec; i++){
		r = &logdat.rec[i];
		switch(r->type){
		case 'S':
		case 'P':
		case 'N':
		case 'X':
		case 'D':
		case 'C':
		case 'K':
		case 'M':
			break;
		default:
			badlog("unknown record type");
		}
		if(r->id > maxid)
			maxid = r->id;
	}
	if(maxid > 1<<20)
		badlog("client id too large");
	nclients = maxid+1;
	clients = malloc(nclients*sizeof(Client));
	if(clients == nil)
		badlog("out of memory");
	for(i=0; i<nclients; i++){
		clients[i].ctl = -1;
		clients[i].data = -1;
		clients[i].cmap = -1;
		clients[i].cid = -1;
	}
}

static void
boot(void)
{
	extern ulong kerndate;

	eve = "drawreplay";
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

/*
 * The first attach to #i runs screeninit and initscreenimage, making
 * the screen and its name exactly as the live session's first client
 * did.  That client is not in the log, so close it and stop the
 * console from drawing on the replay screen.
 */
static void
screenup(void)
{
	int fd;

	if((fd = open("/dev/draw/new", ORDWR)) < 0)
		fatal("open /dev/draw/new");
	close(fd);
	screenputs = 0;
}

static void
canvassize(void)
{
	Rectangle r;
	int i;

	canvasw = Dx(logdat.r);
	canvash = Dy(logdat.r);
	for(i=0; i<logdat.nrec; i++){
		if(logdat.rec[i].type != 'S' || logdat.rec[i].len < 16)
			continue;
		r = getrect(logdat.rec[i].data);
		if(Dx(r) > canvasw)
			canvasw = Dx(r);
		if(Dy(r) > canvash)
			canvash = Dy(r);
	}
}

static int
emitppm(int fd)
{
	if(canvas)
		return nullppmsize(fd, canvasw, canvash);
	return nullppm(fd);
}

static void
writeppmfile(char *path)
{
	FILE *f;

	if((f = fopen(path, "wb")) == nil){
		fprintf(stderr, "drawreplay: %s: %s\n", path, strerror(errno));
		exit(1);
	}
	if(emitppm(fileno(f)) < 0){
		fclose(f);
		fatal("nullppm");
	}
	fclose(f);
}

static void
emitframe(double t)
{
	char path[1024];

	if(verbose)
		fprintf(stderr, "frame %d t=%.6f\n", nemit, t);
	if(strcmp(out, "-") == 0){
		if(emitppm(1) < 0)
			fatal("write frame");
	}else{
		snprint(path, sizeof path, out, nemit);
		writeppmfile(path);
	}
	nemit++;
}

static void
markframe(char *label)
{
	char path[1024], base[256];
	char *s;
	int n;

	s = strrchr(label, '/');
	s = s ? s+1 : label;
	n = strlen(s);
	if(n >= 4 && strcmp(s+n-4, ".ppm") == 0)
		snprint(base, sizeof base, "%s", s);
	else
		snprint(base, sizeof base, "%s.ppm", s);
	snprint(path, sizeof path, "%s/%s", markdir, base);
	writeppmfile(path);
	nemit++;
}

static void
applyS(Rec *r)
{
	Rectangle nr, nc;
	ulong chan;

	if(r->len != 36)
		badlog("bad S record");
	nr = getrect(r->data);
	nc = getrect(r->data+16);
	chan = le32(r->data+32);
	if(!sawS){
		sawS = 1;
		if(!eqrect(nr, gscreen->r) || chan != gscreen->chan)
			fprintf(stderr, "drawreplay: warning: first S is %dx%d chan 0x%08x, screen is %dx%d chan 0x%08x\n",
				Dx(nr), Dy(nr), (unsigned)chan,
				Dx(gscreen->r), Dy(gscreen->r), (unsigned)gscreen->chan);
		return;
	}
	qlock(&drawlock);
	screensize(nr, chan);
	if(gscreen != nil){
		gscreen->clipr = nc;
		deletescreenimage();
		resetscreenimage();
	}
	qunlock(&drawlock);
}

static void
applyP(Rec *r)
{
	Rectangle rr;
	int n, got;

	if(r->len < 16)
		badlog("bad P record");
	rr = getrect(r->data);
	n = r->len-16;
	if(n <= 0)
		return;
	qlock(&drawlock);
	if(gscreen == nil || !rectinrect(rr, gscreen->r)){
		qunlock(&drawlock);
		badlog("P rectangle outside the screen");
	}
	got = loadmemimage(gscreen, rr, r->data+16, n);
	qunlock(&drawlock);
	if(got != n)
		badlog("P image load failed");
}

static void
applyN(Rec *r)
{
	Client *c;
	char info[200], path[64];
	int n, cid;

	if(r->id >= (ulong)nclients)
		badlog("client id out of range");
	c = &clients[r->id];
	if(c->ctl >= 0)
		badlog("duplicate N");
	if((c->ctl = open("/dev/draw/new", ORDWR)) < 0)
		fatal("open /dev/draw/new");
	n = read(c->ctl, info, sizeof info - 1);
	if(n <= 0)
		fatal("read draw ctl");
	info[n] = 0;
	if(sscanf(info, "%d", &cid) != 1)
		badlog("cannot parse draw ctl");
	c->cid = cid;
	snprint(path, sizeof path, "/dev/draw/%d/data", cid);
	if((c->data = open(path, ORDWR)) < 0)
		fatal("open draw data");
}

static void
applyX(Rec *r)
{
	Client *c;

	if(r->id >= (ulong)nclients)
		badlog("client id out of range");
	c = &clients[r->id];
	if(c->ctl < 0)
		badlog("X for a client that is not open");
	if(c->data >= 0){
		close(c->data);
		c->data = -1;
	}
	if(c->ctl >= 0){
		close(c->ctl);
		c->ctl = -1;
	}
	if(c->cmap >= 0){
		close(c->cmap);
		c->cmap = -1;
	}
}

static void
applyD(Rec *r)
{
	Client *c;
	long n;

	if(r->id >= (ulong)nclients)
		badlog("client id out of range");
	c = &clients[r->id];
	if(c->data < 0)
		badlog("D for a client that is not open");
	n = write(c->data, r->data, r->len);
	if(n != r->len){
		writeerrors++;
		if(verbose)
			fprintf(stderr, "write error: D client %u len %u\n",
				(unsigned)r->id, (unsigned)r->len);
	}
}

static void
applyC(Rec *r)
{
	Client *c;
	long n;

	if(r->len != 4)
		badlog("bad C record");
	if(r->id >= (ulong)nclients)
		badlog("client id out of range");
	c = &clients[r->id];
	if(c->ctl < 0)
		badlog("C for a client that is not open");
	n = write(c->ctl, r->data, 4);
	if(n != 4){
		writeerrors++;
		if(verbose)
			fprintf(stderr, "write error: C client %u\n", (unsigned)r->id);
	}
}

static void
applyK(Rec *r)
{
	Client *c;
	char path[64];
	long n;

	if(r->id >= (ulong)nclients)
		badlog("client id out of range");
	c = &clients[r->id];
	if(c->ctl < 0)
		badlog("K for a client that is not open");
	if(c->cmap < 0){
		snprint(path, sizeof path, "/dev/draw/%d/colormap", c->cid);
		if((c->cmap = open(path, OWRITE)) < 0)
			fatal("open draw colormap");
	}
	n = write(c->cmap, r->data, r->len);
	if(n != r->len){
		writeerrors++;
		if(verbose)
			fprintf(stderr, "write error: K client %u len %u\n",
				(unsigned)r->id, (unsigned)r->len);
	}
}

static void
apply(int i, Rec *r)
{
	double t;

	t = r->t/1e9;
	if(verbose)
		fprintf(stderr, "record %d: %c client %u len %u t=%.6f\n",
			i, r->type, (unsigned)r->id, (unsigned)r->len, t);
	switch(r->type){
	case 'S':
		applyS(r);
		break;
	case 'P':
		applyP(r);
		break;
	case 'N':
		applyN(r);
		break;
	case 'X':
		applyX(r);
		break;
	case 'D':
		applyD(r);
		break;
	case 'C':
		applyC(r);
		break;
	case 'K':
		applyK(r);
		break;
	case 'M':
		if(markmode && r->len > 0){
			char label[256];

			if(r->len >= sizeof label)
				badlog("mark label too long");
			memmove(label, r->data, r->len);
			label[r->len] = 0;
			if(r->t >= startns && r->t <= endns)
				markframe(label);
		}
		break;
	}
}

static int
hasintfmt(char *s)
{
	char *p;

	for(p=s; *p; p++)
		if(*p == '%'){
			if(p[1] == '%'){
				p++;
				continue;
			}
			while(*++p){
				if(*p == 'd')
					return 1;
				if(*p != '-' && *p != '+' && *p != ' ' && *p != '#'
				&& *p != '.' && (*p < '0' || *p > '9'))
					break;
			}
		}
	return 0;
}

static int
numarg(double *v, char *s)
{
	char *e;

	*v = strtod(s, &e);
	return e != s && *e == '\0';
}

int
main(int argc, char **argv)
{
	uchar *data;
	char size[64], chans[64];
	char *logpath;
	long n;
	int i, endgiven;
	double t, nextframe;
	uvlong stillns, nextns;

	argv0 = argv[0];
	logpath = nil;
	endgiven = 0;

	for(i=1; i<argc; i++){
		if(strcmp(argv[i], "-v") == 0)
			verbose = 1;
		else if(strcmp(argv[i], "-c") == 0)
			canvas = 1;
		else if(strcmp(argv[i], "-m") == 0){
			if(++i >= argc)
				usage();
			markdir = argv[i];
			markmode = 1;
		}else if(strcmp(argv[i], "-f") == 0){
			/* the default when no -m/-r/-t is given */
		}else if(strcmp(argv[i], "-r") == 0){
			if(++i >= argc || !numarg(&fps, argv[i]) || fps <= 0)
				usage();
			ratemode = 1;
		}else if(strcmp(argv[i], "-s") == 0){
			if(++i >= argc || !numarg(&start, argv[i]))
				usage();
		}else if(strcmp(argv[i], "-e") == 0){
			if(++i >= argc || !numarg(&end, argv[i]))
				usage();
			endgiven = 1;
		}else if(strcmp(argv[i], "-t") == 0){
			if(++i >= argc || !numarg(&stillt, argv[i]))
				usage();
			stillmode = 1;
		}else if(strcmp(argv[i], "-o") == 0){
			if(++i >= argc)
				usage();
			out = argv[i];
		}else if(argv[i][0] == '-'){
			usage();
		}else{
			if(logpath != nil)
				usage();
			logpath = argv[i];
		}
	}
	if(logpath == nil)
		usage();

	if(!stillmode && !markmode && !ratemode)
		framemode = 1;
	if((framemode || ratemode) && strcmp(out, "-") != 0 && !hasintfmt(out)){
		fprintf(stderr, "drawreplay: -o needs a %%d pattern\n");
		return 2;
	}

	data = loadfile(logpath, &n);
	parselog(data, n);

	if(logdat.nrec == 0 && endgiven == 0)
		end = 0;
	else if(endgiven == 0)
		end = (double)logdat.rec[logdat.nrec-1].t/1e9;

	if(canvas)
		canvassize();
	startns = secs2ns(start);
	endns = secs2ns(end);
	stillns = secs2ns(stillt);

	snprint(size, sizeof size, "%dx%d", Dx(logdat.r), Dy(logdat.r));
	if(chantostr(chans, logdat.chan) == nil){
		fprintf(stderr, "drawreplay: bad channel in header\n");
		return 1;
	}
	setenv("DRAWNULL_SIZE", size, 1);
	setenv("DRAWNULL_CHAN", chans, 1);
	unsetenv("DRAWREC");
	unsetenv("DRAWNULL_CTL");
	if(verbose)
		fprintf(stderr, "drawreplay: %s: %s %s, %d records\n", logpath, size, chans, logdat.nrec);

	boot();
	screenup();
	lastflush = nullflushes;

	nextframe = start;
	for(i=0; i<logdat.nrec; i++){
		Rec *r = &logdat.rec[i];

		t = (double)r->t/1e9;
		if(stillmode && r->t > stillns)
			break;
		if(ratemode){
			for(;;){
				nextns = secs2ns(nextframe);
				if(nextns >= r->t || nextns > endns)
					break;
				emitframe(nextframe);
				nextframe += 1.0/fps;
			}
		}
		apply(i, r);
		if(framemode && nullflushes != lastflush){
			lastflush = nullflushes;
			if(r->t >= startns && r->t <= endns)
				emitframe(t);
		}
	}
	if(ratemode){
		for(;;){
			nextns = secs2ns(nextframe);
			if(nextns > endns)
				break;
			emitframe(nextframe);
			nextframe += 1.0/fps;
		}
	}
	if(stillmode){
		if(verbose)
			fprintf(stderr, "still at t=%.6f\n", stillt);
		if(strcmp(out, "-") == 0){
			if(emitppm(1) < 0)
				fatal("write still");
		}else
			writeppmfile(out);
	}

	if(verbose)
		fprintf(stderr, "drawreplay: %d records, %d frames, %d write errors\n",
			logdat.nrec, nemit, writeerrors);
	return 0;
}
