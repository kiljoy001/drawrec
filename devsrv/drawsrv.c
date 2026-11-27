/*
 * drawsrv: a headless drawrec terminal served over 9P2000.
 *
 * The server boots drawterm's kernel (gui-null provides the screen), then
 * exports a fixed tree over TCP:
 *
 *	/		synthetic directory, exactly the entries below
 *	draw		#i/draw (walks below it pass through to the kernel)
 *	winname		#i/winname
 *	mouse		#m/mouse
 *	cursor		#m/cursor
 *	mousectl	#m/mousectl
 *	cons		#c/cons
 *	consctl		#c/consctl
 *	snarf		#c/snarf
 *	kbd		#b/kbd
 *	label		in-memory window label
 *
 * Nothing else is reachable: fid paths are a table entry plus a sequence of
 * names below it, and the kernel path is always one of the '#' paths above
 * with those names appended.  No path ever starts with '/' and no device
 * outside the table is used.
 *
 * There is no authentication.  Tauth fails with "no authentication required"
 * so 9front's mount -n works.  dp9ik authentication and a narrower export are
 * future work; until then run this server only while a test runs, and only on
 * a test address: whoever can reach it gets a screen, mouse and keyboard.
 *
 * 9P2000 message encoding uses drawterm's convM2S/convS2M; host sockets use
 * devsrv/net.c (plain host C, so its bind/close are the host's).
 */

#include "u.h"
#include "lib.h"
#include "kern/dat.h"
#include "kern/fns.h"
#include "error.h"
#include "user.h"

#include <draw.h>
#include <memdraw.h>
#include "kern/screen.h"
#include "net.h"

char *argv0;

/* gui-null refers to these; drawsrv has no cpubody of its own */
char *geometry;
void
cpubody(void)
{
}

/* 9P Fcall has fields named iounit and stat; user.h maps both to syscalls */
#undef iounit
#undef stat

enum {
	Maxmsize	= 64*1024 + IOHDRSZ,
	Maxdepth	= 32,
	Rootpath	= 0x80000000,
};

typedef struct Entry Entry;
struct Entry
{
	char	*name;
	char	*path;		/* kernel '#' path; nil for label */
	int	dir;
	int	present;
	ulong	mode;
};

static Entry table[] = {
	{ "draw",	"#i/draw",	1, 0, DMDIR|0555 },
	{ "winname",	"#i/winname",	0, 0, 0444 },
	{ "mouse",	"#m/mouse",	0, 0, 0666 },
	{ "cursor",	"#m/cursor",	0, 0, 0666 },
	{ "mousectl",	"#m/mousectl",	0, 0, 0222 },
	{ "cons",	"#c/cons",	0, 0, 0660 },
	{ "consctl",	"#c/consctl",	0, 0, 0220 },
	{ "snarf",	"#c/snarf",	0, 0, 0666 },
	{ "kbd",	"#b/kbd",	0, 0, 0444 },
	{ "label",	nil,		0, 0, 0666 },
};

typedef struct Fid Fid;
struct Fid
{
	uint	fid;
	Entry	*ent;			/* nil for the synthetic root */
	int	nname;
	char	*name[Maxdepth];
	Qid	qid;
	int	open;
	int	fd;
	int	mode;
	vlong	diroff;
	int	ref;
	int	removed;
	Fid	*next;
};

typedef struct Req Req;
struct Req
{
	ushort	tag;
	int	cancelled;
	Req	*next;
};

typedef struct Conn Conn;
struct Conn
{
	int	fd;
	uint	msize;
	int	ref;
	QLock	wlock;
	QLock	fidlock;
	QLock	reqlock;
	Fid	*fids;
	Req	*reqs;
};

static int	verbose;
static int	trace;	/* DRAWSRV_TRACE set: print every 9P message */
static Qid	rootqid = { Rootpath, 0, QTDIR };
static uchar	*rootlisting;
static int	rootlen;
static int	rootn;
static int	rootoff[nelem(table)];
static int	rootsz[nelem(table)];
static char	label[256];
static int	labellen;

static void	fatal(char*);
static void	rerror(Conn*, Fcall*, char*);
static void	sendfcall(Conn*, Fcall*);

static void
fatal(char *msg)
{
	char err[ERRMAX];

	err[0] = 0;
	errstr(err, sizeof err);
	fprintf(stderr, "drawsrv: %s%s%s\n", msg, err[0] ? ": " : "", err);
	fflush(stderr);
	exit(1);
}

static void
usage(void)
{
	fprintf(stderr, "usage: %s -a HOST:PORT [-A] [-1] [-v]\n", argv0);
	exit(2);
}

static int
entryindex(Entry *e)
{
	return e - table;
}

static Qid
entryqid(Entry *e)
{
	Qid q;

	q.path = Rootpath + 1 + entryindex(e);
	q.vers = 0;
	q.type = e->dir ? QTDIR : QTFILE;
	return q;
}

static void
synthdir(Entry *e, Dir *d)
{
	memset(d, 0, sizeof *d);
	if(e == nil){
		d->qid = rootqid;
		d->mode = DMDIR|0555;
		d->name = "/";
	}else{
		d->qid = entryqid(e);
		d->mode = e->mode;
		d->name = e->name;
	}
	d->uid = d->gid = d->muid = "drawsrv";
}

static int
kpath(char *buf, int n, Entry *e, int nname, char **name)
{
	int i, m;

	if(e == nil || e->path == nil)
		return -1;
	m = snprint(buf, n, "%s", e->path);
	if(m >= n)
		return -1;
	for(i=0; i<nname; i++){
		m += snprint(buf+m, n-m, "/%s", name[i]);
		if(m >= n)
			return -1;
	}
	return 0;
}

static Entry*
lookup(char *name)
{
	int i;

	for(i=0; i<nelem(table); i++)
		if(table[i].present && strcmp(table[i].name, name) == 0)
			return &table[i];
	return nil;
}

static Fid*
fidget(Conn *c, uint id)
{
	Fid *f;

	qlock(&c->fidlock);
	for(f=c->fids; f!=nil; f=f->next)
		if(f->fid == id)
			break;
	if(f != nil)
		f->ref++;
	qunlock(&c->fidlock);
	return f;
}

static int
findexists(Conn *c, uint id)
{
	Fid *f;
	int found;

	found = 0;
	qlock(&c->fidlock);
	for(f=c->fids; f!=nil; f=f->next)
		if(f->fid == id){
			found = 1;
			break;
		}
	qunlock(&c->fidlock);
	return found;
}

static void
connref(Conn *c)
{
	qlock(&c->fidlock);
	c->ref++;
	qunlock(&c->fidlock);
}

static void
connput(Conn *c)
{
	int r;

	qlock(&c->fidlock);
	r = --c->ref;
	qunlock(&c->fidlock);
	if(r == 0)
		free(c);
}

static void
fidfree(Fid *f)
{
	int i;

	for(i=0; i<f->nname; i++)
		free(f->name[i]);
	free(f);
}

static void
fidput(Conn *c, Fid *f)
{
	int fd, freed;

	fd = -1;
	freed = 0;
	qlock(&c->fidlock);
	if(--f->ref == 0 && f->removed){
		fd = f->fd;
		f->fd = -1;
		freed = 1;
	}
	qunlock(&c->fidlock);
	if(fd >= 0)
		sysclose(fd);
	if(freed)
		fidfree(f);
}

static Fid*
fidnew(Conn *c, uint id, Entry *ent, int nname, char **name, Qid q)
{
	Fid *f;
	int i;

	f = mallocz(sizeof *f, 1);
	if(f == nil)
		return nil;
	f->fid = id;
	f->ent = ent;
	f->qid = q;
	f->nname = nname;
	for(i=0; i<nname; i++)
		f->name[i] = strdup(name[i]);
	f->fd = -1;
	f->ref = 1;
	f->next = c->fids;
	c->fids = f;
	return f;
}

/* caller holds fidlock */
static void
fidunlink(Conn *c, Fid *f)
{
	Fid **l;

	for(l=&c->fids; *l!=nil; l=&(*l)->next)
		if(*l == f){
			*l = f->next;
			f->next = nil;
			break;
		}
	f->removed = 1;
}

static void
connclunk(Conn *c)
{
	Fid *f, *list, *next;

	qlock(&c->fidlock);
	list = c->fids;
	c->fids = nil;
	for(f=list; f!=nil; f=f->next)
		f->removed = 1;
	qunlock(&c->fidlock);

	for(f=list; f!=nil; f=next){
		next = f->next;
		f->next = nil;
		if(--f->ref == 0){
			if(f->fd >= 0)
				sysclose(f->fd);
			f->fd = -1;
			fidfree(f);
		}
	}
}

static void
tracef(char *dir, Fcall *f)
{
	char *s;

	if((s = smprint("%F", f)) == nil)
		return;
	fprintf(stderr, "%s %s\n", dir, s);
	free(s);
}

static void
sendfcall(Conn *c, Fcall *f)
{
	uchar *p;
	uint n;

	p = malloc(c->msize);
	if(p == nil)
		return;
	n = convS2M(f, p, c->msize);
	if(trace)
		tracef("->", f);
	if(n > 0){
		qlock(&c->wlock);
		netsend(c->fd, p, n);
		qunlock(&c->wlock);
	}
	free(p);
}

static void
rerror(Conn *c, Fcall *req, char *msg)
{
	Fcall r;

	memset(&r, 0, sizeof r);
	r.type = Rerror;
	r.tag = req->tag;
	r.ename = msg;
	sendfcall(c, &r);
}

static void
rflush(Conn *c, Fcall *req)
{
	Fcall r;

	memset(&r, 0, sizeof r);
	r.type = Rflush;
	r.tag = req->tag;
	sendfcall(c, &r);
}

static int
pathqid(Entry *ent, int nname, char **name, Qid *q)
{
	Dir *d;
	char path[512];

	if(ent == nil){
		*q = rootqid;
		return 0;
	}
	if(nname == 0){
		*q = entryqid(ent);
		return 0;
	}
	if(kpath(path, sizeof path, ent, nname, name) < 0)
		return -1;
	if((d = dirstat(path)) == nil)
		return -1;
	*q = d->qid;
	free(d);
	return 0;
}

/*
 * Walk one 9P message's names from f.  The result is computed on a copy;
 * only a fully successful walk updates the fid.  On failure *nqid is the
 * number of leading components that did succeed, for a partial Rwalk.
 */
static char*
dowalk(Fid *f, char **wname, int nwname, Qid *wqid, int *nqid, Entry **rent, int *rnname, char **rnm, Qid *rqid)
{
	Entry *ent, *e;
	char *nm[Maxdepth];
	Qid q;
	int i, nname;

	ent = f->ent;
	nname = f->nname;
	for(i=0; i<nname; i++)
		nm[i] = f->name[i];
	if(nwname > MAXWELEM)
		return "too many walk elements";

	*nqid = 0;
	for(i=0; i<nwname; i++){
		char *w = wname[i];

		if(w[0] == 0 || strchr(w, '/') != nil)
			return "invalid name";
		if(strcmp(w, ".") == 0){
			if(pathqid(ent, nname, nm, &q) < 0)
				return "no such file";
			wqid[(*nqid)++] = q;
			continue;
		}
		if(strcmp(w, "..") == 0){
			if(ent == nil)
				return "walk above root";
			if(nname > 0)
				nname--;
			else
				ent = nil;
			if(pathqid(ent, nname, nm, &q) < 0)
				return "no such file";
			wqid[(*nqid)++] = q;
			continue;
		}
		if(ent == nil){
			e = lookup(w);
			if(e == nil)
				return "no such file";
			ent = e;
			nname = 0;
			wqid[(*nqid)++] = entryqid(e);
			continue;
		}
		if(!ent->dir)
			return "not a directory";
		if(nname >= Maxdepth)
			return "path too deep";
		nm[nname++] = w;
		if(pathqid(ent, nname, nm, &q) < 0)
			return "no such file";
		wqid[(*nqid)++] = q;
	}
	if(pathqid(ent, nname, nm, &q) < 0)
		return "no such file";
	*rent = ent;
	*rnname = nname;
	*rqid = q;
	for(i=0; i<nname; i++)
		rnm[i] = nm[i];
	return nil;
}

static void
xattach(Conn *c, Fcall *f)
{
	Fid *nf;
	Fcall r;

	if(findexists(c, f->fid)){
		rerror(c, f, "drawsrv: fid in use");
		return;
	}
	qlock(&c->fidlock);
	nf = fidnew(c, f->fid, nil, 0, nil, rootqid);
	qunlock(&c->fidlock);
	if(nf == nil){
		rerror(c, f, "drawsrv: out of memory");
		return;
	}
	memset(&r, 0, sizeof r);
	r.type = Rattach;
	r.tag = f->tag;
	r.qid = rootqid;
	sendfcall(c, &r);
	if(verbose)
		fprintf(stderr, "drawsrv: attach fid %u\n", (unsigned)f->fid);
}

static void
xwalk(Conn *c, Fcall *f)
{
	Fid *of, *nf;
	Fcall r;
	Entry *ent;
	Qid q, wqid[MAXWELEM];
	char *err, *nm[Maxdepth];
	int nqid, nname, i;

	nqid = 0;
	of = fidget(c, f->fid);
	if(of == nil){
		rerror(c, f, "drawsrv: unknown fid");
		return;
	}
	err = dowalk(of, f->wname, f->nwname, wqid, &nqid, &ent, &nname, nm, &q);
	if(err != nil){
		if(nqid == 0){
			/* failure of the first element */
			fidput(c, of);
			rerror(c, f, err);
			return;
		}
		/* partial walk: report the successful prefix, no newfid */
		fidput(c, of);
		memset(&r, 0, sizeof r);
		r.type = Rwalk;
		r.tag = f->tag;
		r.nwqid = nqid;
		for(i=0; i<nqid; i++)
			r.wqid[i] = wqid[i];
		sendfcall(c, &r);
		return;
	}
	if(f->newfid != f->fid && findexists(c, f->newfid)){
		fidput(c, of);
		rerror(c, f, "drawsrv: fid in use");
		return;
	}
	if(f->newfid == f->fid && of->open){
		fidput(c, of);
		rerror(c, f, "drawsrv: cannot walk an open fid");
		return;
	}

	qlock(&c->fidlock);
	if(f->newfid == f->fid){
		for(i=0; i<of->nname; i++)
			free(of->name[i]);
		of->ent = ent;
		of->nname = nname;
		for(i=0; i<nname; i++)
			of->name[i] = strdup(nm[i]);
		of->qid = q;
		nf = of;
	}else{
		nf = fidnew(c, f->newfid, ent, nname, nm, q);
	}
	qunlock(&c->fidlock);
	if(nf == nil){
		fidput(c, of);
		rerror(c, f, "drawsrv: out of memory");
		return;
	}
	fidput(c, of);

	memset(&r, 0, sizeof r);
	r.type = Rwalk;
	r.tag = f->tag;
	r.nwqid = nqid;
	for(i=0; i<nqid; i++)
		r.wqid[i] = wqid[i];
	sendfcall(c, &r);
}

static void
xopen(Conn *c, Fcall *f)
{
	Fid *fi;
	Fcall r;
	int fd;
	Dir *dp;
	char err[ERRMAX];
	char path[512];

	fi = fidget(c, f->fid);
	if(fi == nil){
		rerror(c, f, "drawsrv: unknown fid");
		return;
	}
	if(fi->open){
		fidput(c, fi);
		rerror(c, f, "drawsrv: fid already open");
		return;
	}
	if(fi->ent == nil){
		if(f->mode != OREAD){
			fidput(c, fi);
			rerror(c, f, "drawsrv: directory is read-only");
			return;
		}
		fi->open = 1;
		fi->mode = f->mode;
	}else if(fi->ent->path == nil){
		if(f->mode & OTRUNC)
			labellen = 0;
		fi->open = 1;
		fi->mode = f->mode;
	}else{
		if((fi->qid.type & QTDIR) && f->mode != OREAD){
			fidput(c, fi);
			rerror(c, f, "drawsrv: directory is read-only");
			return;
		}
		if(kpath(path, sizeof path, fi->ent, fi->nname, fi->name) < 0){
			fidput(c, fi);
			rerror(c, f, "drawsrv: bad path");
			return;
		}
		fd = sysopen(path, f->mode);
		if(fd < 0){
			errstr(err, sizeof err);
			fidput(c, fi);
			rerror(c, f, err);
			return;
		}
		fi->fd = fd;
		fi->open = 1;
		fi->mode = f->mode;
		fi->diroff = 0;
		/* opening draw/new turns the kernel chan into the new
		 * connection's ctl file, so its qid changes */
		dp = dirfstat(fd);
		if(dp != nil){
			fi->qid = dp->qid;
			free(dp);
		}
	}
	memset(&r, 0, sizeof r);
	r.type = Ropen;
	r.tag = f->tag;
	r.qid = fi->qid;
	r.iounit = c->msize - IOHDRSZ;
	fidput(c, fi);
	sendfcall(c, &r);
}

static int
rootread(uchar *buf, int count, vlong off)
{
	int i, n;

	if(off == rootlen)
		return 0;
	if(off < 0)
		return -1;
	for(i=0; i<rootn; i++)
		if(rootoff[i] == off)
			break;
	if(i == rootn)
		return -1;
	n = 0;
	for(; i<rootn; i++){
		if(n + rootsz[i] > count){
			if(n == 0)
				return -1;
			break;
		}
		memmove(buf+n, rootlisting+rootoff[i], rootsz[i]);
		n += rootsz[i];
	}
	return n;
}

static int
labelread(uchar *buf, int count, vlong off)
{
	if(off < 0 || off > labellen)
		return -1;
	if(off + count > labellen)
		count = labellen - off;
	if(count < 0)
		return -1;
	memmove(buf, label+off, count);
	return count;
}

typedef struct Rd Rd;
struct Rd
{
	Conn	*c;
	Fid	*f;
	Req	*req;
	ushort	tag;
	vlong	offset;
	uint	count;
	int	isdir;
};

static void
readproc(void *v)
{
	Rd *rd;
	Fid *f;
	Conn *c;
	Req **l;
	Fcall r;
	char *buf;
	char err[ERRMAX];
	int cancelled;
	long n;

	rd = v;
	f = rd->f;
	c = rd->c;
	buf = nil;
	if(rd->count == 0)
		n = 0;
	else{
		buf = malloc(rd->count);
		if(buf == nil){
			n = -1;
			werrstr("out of memory");
		}else if(rd->isdir){
			if(rd->offset != f->diroff){
				n = -1;
				werrstr("drawsrv: bad directory offset");
			}else{
				n = sysread(f->fd, buf, rd->count);
				if(n > 0)
					f->diroff += n;
			}
		}else
			n = syspread(f->fd, buf, rd->count, rd->offset);
	}
	if(n < 0)
		errstr(err, sizeof err);

	qlock(&c->reqlock);
	for(l=&c->reqs; *l!=nil; l=&(*l)->next)
		if(*l == rd->req)
			break;
	if(*l != nil){
		*l = rd->req->next;
		cancelled = rd->req->cancelled;
		free(rd->req);
	}else
		cancelled = 1;
	qunlock(&c->reqlock);

	if(!cancelled){
		memset(&r, 0, sizeof r);
		if(n < 0){
			r.type = Rerror;
			r.tag = rd->tag;
			r.ename = err;
		}else{
			r.type = Rread;
			r.tag = rd->tag;
			r.count = n;
			r.data = buf;
		}
		sendfcall(c, &r);
	}
	if(rd->count != 0)
		free(buf);
	fidput(c, f);
	connput(c);
	free(rd);
}

static void
xread(Conn *c, Fcall *f)
{
	Fid *fi;
	Fcall r;
	Rd *rd;
	Req *rq;
	uchar *buf;
	char err[ERRMAX];
	vlong off;
	uint count;
	long n;

	fi = fidget(c, f->fid);
	if(fi == nil){
		rerror(c, f, "drawsrv: unknown fid");
		return;
	}
	if(!fi->open){
		fidput(c, fi);
		rerror(c, f, "drawsrv: fid not open");
		return;
	}
	off = f->offset;
	count = f->count;
	if(count > c->msize - IOHDRSZ)
		count = c->msize - IOHDRSZ;

	/*
	 * Every kernel read may block (draw/N/refresh and mouse/cons do), so
	 * run each in a kproc; only the synthetic root and label are served
	 * here.  Tflush marks the request cancelled while it waits.
	 */
	if(fi->ent != nil && fi->ent->path != nil){
		rq = mallocz(sizeof *rq, 1);
		rd = mallocz(sizeof *rd, 1);
		if(rq == nil || rd == nil){
			free(rq);
			free(rd);
			fidput(c, fi);
			rerror(c, f, "drawsrv: out of memory");
			return;
		}
		rq->tag = f->tag;
		qlock(&c->reqlock);
		rq->next = c->reqs;
		c->reqs = rq;
		qunlock(&c->reqlock);
		rd->c = c;
		rd->f = fi;
		rd->req = rq;
		rd->tag = f->tag;
		rd->offset = off;
		rd->count = count;
		rd->isdir = (fi->qid.type & QTDIR) != 0;
		connref(c);
		kproc("drawsrv-read", readproc, rd);
		return;		/* fid reference goes to the reader */
	}

	buf = malloc(count ? count : 1);
	if(buf == nil){
		fidput(c, fi);
		rerror(c, f, "drawsrv: out of memory");
		return;
	}
	if(fi->ent == nil)
		n = rootread(buf, count, off);
	else
		n = labelread(buf, count, off);
	if(n < 0){
		errstr(err, sizeof err);
		free(buf);
		fidput(c, fi);
		rerror(c, f, err);
		return;
	}
	memset(&r, 0, sizeof r);
	r.type = Rread;
	r.tag = f->tag;
	r.count = n;
	r.data = (char*)buf;
	fidput(c, fi);
	sendfcall(c, &r);
	free(buf);
}

static void
xwrite(Conn *c, Fcall *f)
{
	Fid *fi;
	Fcall r;
	char err[ERRMAX];
	long n;

	fi = fidget(c, f->fid);
	if(fi == nil){
		rerror(c, f, "drawsrv: unknown fid");
		return;
	}
	if(!fi->open){
		fidput(c, fi);
		rerror(c, f, "drawsrv: fid not open");
		return;
	}
	if(fi->ent != nil && fi->ent->path == nil){
		if(f->offset < 0 || f->offset > labellen || f->count > sizeof label){
			fidput(c, fi);
			rerror(c, f, "drawsrv: bad label write");
			return;
		}
		if(f->offset + f->count > sizeof label - 1){
			fidput(c, fi);
			rerror(c, f, "drawsrv: label too long");
			return;
		}
		memmove(label+f->offset, f->data, f->count);
		if(f->offset + f->count > labellen)
			labellen = f->offset + f->count;
		label[labellen] = 0;
		if(verbose)
			fprintf(stderr, "drawsrv: label = \"%s\"\n", label);
		n = f->count;
	}else{
		n = syswrite(fi->fd, f->data, f->count);
		if(n < 0){
			errstr(err, sizeof err);
			fidput(c, fi);
			rerror(c, f, err);
			return;
		}
	}
	memset(&r, 0, sizeof r);
	r.type = Rwrite;
	r.tag = f->tag;
	r.count = n;
	fidput(c, fi);
	sendfcall(c, &r);
}

static void
xclunk(Conn *c, Fcall *f)
{
	Fid *fi;
	Fcall r;

	fi = fidget(c, f->fid);
	if(fi == nil){
		rerror(c, f, "drawsrv: unknown fid");
		return;
	}
	qlock(&c->fidlock);
	fidunlink(c, fi);
	qunlock(&c->fidlock);
	fidput(c, fi);	/* list reference */
	fidput(c, fi);	/* this request's reference */
	memset(&r, 0, sizeof r);
	r.type = Rclunk;
	r.tag = f->tag;
	sendfcall(c, &r);
}

static void
xstat(Conn *c, Fcall *f)
{
	Fid *fi;
	Fcall r;
	Dir d, *dp;
	char path[512];
	uchar sbuf[1024];
	uint sz;

	fi = fidget(c, f->fid);
	if(fi == nil){
		rerror(c, f, "drawsrv: unknown fid");
		return;
	}
	dp = nil;
	if(fi->ent == nil){
		synthdir(nil, &d);
	}else if(fi->ent->path == nil || fi->nname == 0){
		synthdir(fi->ent, &d);
		if(fi->ent->path == nil)
			d.length = labellen;
	}else{
		if(kpath(path, sizeof path, fi->ent, fi->nname, fi->name) < 0){
			fidput(c, fi);
			rerror(c, f, "drawsrv: bad path");
			return;
		}
		if(fi->open && fi->fd >= 0)
			dp = dirfstat(fi->fd);
		else
			dp = dirstat(path);
		if(dp == nil){
			fidput(c, fi);
			rerror(c, f, "drawsrv: stat failed");
			return;
		}
		d = *dp;
	}
	sz = convD2M(&d, sbuf, sizeof sbuf);
	free(dp);
	fidput(c, fi);
	if(sz <= BIT16SZ){
		rerror(c, f, "drawsrv: stat too long");
		return;
	}
	memset(&r, 0, sizeof r);
	r.type = Rstat;
	r.tag = f->tag;
	r.nstat = sz;
	r.stat = sbuf;
	sendfcall(c, &r);
}

static void
xflush(Conn *c, Fcall *f)
{
	Req *rq;

	qlock(&c->reqlock);
	for(rq=c->reqs; rq!=nil; rq=rq->next)
		if(rq->tag == f->oldtag){
			rq->cancelled = 1;
			break;
		}
	qunlock(&c->reqlock);
	rflush(c, f);
}

static void
xversion(Conn *c, Fcall *f)
{
	Fcall r;

	connclunk(c);
	c->msize = f->msize;
	if(c->msize > Maxmsize)
		c->msize = Maxmsize;
	if(c->msize < 256)
		c->msize = 256;
	memset(&r, 0, sizeof r);
	r.type = Rversion;
	r.tag = f->tag;
	r.msize = c->msize;
	r.version = "9P2000";
	sendfcall(c, &r);
	if(verbose)
		fprintf(stderr, "drawsrv: version 9P2000 msize %u\n", (unsigned)c->msize);
}

static void
handle(Conn *c, Fcall *f)
{
	if(trace)
		tracef("<-", f);
	switch(f->type){
	case Tversion:
		xversion(c, f);
		break;
	case Tauth:
		rerror(c, f, "drawsrv: no authentication required");
		break;
	case Tattach:
		xattach(c, f);
		break;
	case Tflush:
		xflush(c, f);
		break;
	case Twalk:
		xwalk(c, f);
		break;
	case Topen:
		xopen(c, f);
		break;
	case Tcreate:
		rerror(c, f, "drawsrv: tree is read-only (create)");
		break;
	case Tread:
		xread(c, f);
		break;
	case Twrite:
		xwrite(c, f);
		break;
	case Tclunk:
		xclunk(c, f);
		break;
	case Tremove:
		rerror(c, f, "drawsrv: tree is read-only (remove)");
		break;
	case Tstat:
		xstat(c, f);
		break;
	case Twstat:
		rerror(c, f, "drawsrv: tree is read-only (wstat)");
		break;
	default:
		rerror(c, f, "drawsrv: unsupported message");
		break;
	}
}

static void
connproc(void *v)
{
	Conn *c;
	uchar *buf;
	Fcall f;
	int fd, len, m, n;

	fd = (int)(uintptr)v;
	c = mallocz(sizeof *c, 1);
	if(c == nil){
		fprintf(stderr, "drawsrv: out of memory\n");
		netclose(fd);
		return;
	}
	c->fd = fd;
	c->msize = 8192;
	c->ref = 1;
	buf = malloc(Maxmsize);
	if(buf == nil){
		fprintf(stderr, "drawsrv: out of memory\n");
		netclose(fd);
		free(c);
		return;
	}
	if(verbose)
		fprintf(stderr, "drawsrv: connection\n");
	for(;;){
		m = 0;
		while(m < 4){
			n = netrecv(fd, buf+m, 4-m);
			if(n <= 0)
				goto done;
			m += n;
		}
		len = GBIT32(buf);
		if(len < 7 || len > Maxmsize)
			break;
		while(m < len){
			n = netrecv(fd, buf+m, len-m);
			if(n <= 0)
				goto done;
			m += n;
		}
		if(buf[4] == Twalk && len >= 7+2*BIT32SZ+BIT16SZ
		&& GBIT16(buf+7+2*BIT32SZ) > MAXWELEM){
			Fcall x;

			memset(&x, 0, sizeof x);
			x.type = Rerror;
			x.tag = GBIT16(buf+5);
			x.ename = "drawsrv: too many walk elements";
			sendfcall(c, &x);
			continue;
		}
		if(convM2S(buf, len, &f) != len)
			break;
		handle(c, &f);
	}
done:
	connclunk(c);
	netclose(fd);
	free(buf);
	connput(c);
	if(verbose)
		fprintf(stderr, "drawsrv: connection closed\n");
}

static void
probe(void)
{
	Dir *d;
	int i;

	for(i=0; i<nelem(table); i++){
		if(table[i].path == nil){
			table[i].present = 1;
			continue;
		}
		d = dirstat(table[i].path);
		table[i].present = d != nil;
		free(d);
	}
}

static void
buildroot(void)
{
	Dir d;
	uchar tmp[512];
	int i, m, n;

	rootlisting = malloc(8192);
	if(rootlisting == nil)
		fatal("root listing allocation");
	n = 0;
	for(i=0; i<nelem(table); i++){
		if(!table[i].present)
			continue;
		synthdir(&table[i], &d);
		m = convD2M(&d, tmp, sizeof tmp);
		if(m <= BIT16SZ)
			continue;
		if(n + m > 8192)
			break;
		rootoff[rootn] = n;
		rootsz[rootn] = m;
		rootn++;
		memmove(rootlisting+n, tmp, m);
		n += m;
	}
	rootlen = n;
}

static void
boot(void)
{
	extern ulong kerndate;

	eve = "drawsrv";
	kerndate = seconds();
	osinit();
	procinit0();
	printinit();
	chandevreset();
	chandevinit();
	quotefmtinstall();

	if(bind("#c", "/dev", MBEFORE) < 0)
		fatal("bind #c");
	if(bind("#i", "/dev", MBEFORE) < 0)
		fatal("bind #i");
	if(bind("#m", "/dev", MBEFORE) < 0)
		fatal("bind #m");
	if(bind("#b", "/dev", MBEFORE) < 0)
		fatal("bind #b");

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
	char *addr;
	int allowany, one, i, lfd;

	argv0 = argv[0];
	addr = nil;
	allowany = 0;
	one = 0;

	for(i=1; i<argc; i++){
		if(strcmp(argv[i], "-a") == 0){
			if(++i >= argc)
				usage();
			addr = argv[i];
		}else if(strcmp(argv[i], "-A") == 0)
			allowany = 1;
		else if(strcmp(argv[i], "-1") == 0)
			one = 1;
		else if(strcmp(argv[i], "-v") == 0)
			verbose = 1;
		else
			usage();
	}
	if(addr == nil)
		usage();

	boot();
	if(hostenvset("DRAWSRV_TRACE")){
		trace = 1;
		fmtinstall('F', fcallfmt);
	}
	probe();
	buildroot();

	lfd = netlisten(addr, allowany);
	if(lfd < 0)
		return 1;
	if(verbose)
		fprintf(stderr, "drawsrv: listening on %s, %d entries\n", addr, rootn);

	if(one){
		i = netaccept(lfd);
		if(i >= 0)
			connproc((void*)(uintptr)i);
		netclose(lfd);
		return 0;
	}
	for(;;){
		i = netaccept(lfd);
		if(i < 0)
			break;
		kproc("drawsrv-conn", connproc, (void*)(uintptr)i);
	}
	netclose(lfd);
	return 0;
}
