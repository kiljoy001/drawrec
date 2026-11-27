/*
 * Host socket helpers for drawsrv.
 *
 * This file is plain host C (it does not include drawterm's lib.h), so the
 * socket calls here are the host's and cannot clash with the kernel's
 * bind/read/write/close mappings used by drawsrv.c.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <netdb.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#include "net.h"

static int
wildcard(char *host)
{
	if(*host == 0)
		return 1;
	if(strcmp(host, "*") == 0
	|| strcmp(host, "0.0.0.0") == 0
	|| strcmp(host, "::") == 0
	|| strcmp(host, "[::]") == 0
	|| strcmp(host, "any") == 0)
		return 1;
	return 0;
}

/*
 * -a HOST:PORT or HOST!PORT.  Refuse a wildcard address unless allowany.
 */
int
netlisten(char *addr, int allowany)
{
	char *host, *port, *p, *b, *e;
	struct addrinfo hints, *res, *rp;
	int fd, one, n;
	long pn;

	p = strrchr(addr, ':');
	b = strrchr(addr, '!');
	if(b != NULL && (p == NULL || b > p))
		p = b;
	if(p == NULL){
		fprintf(stderr, "drawsrv: address must be HOST:PORT\n");
		return -1;
	}
	*p = 0;
	host = addr;
	port = p+1;

	for(e=port; *e; e++)
		if(*e < '0' || *e > '9')
			break;
	if(*port == 0 || *e != 0){
		fprintf(stderr, "drawsrv: bad port '%s'\n", port);
		return -1;
	}
	pn = strtol(port, NULL, 10);
	if(pn <= 0 || pn > 65535){
		fprintf(stderr, "drawsrv: port out of range\n");
		return -1;
	}

	if(host[0] == '['){
		n = strlen(host);
		if(n < 3 || host[n-1] != ']'){
			fprintf(stderr, "drawsrv: bad address '%s'\n", host);
			return -1;
		}
		host[n-1] = 0;
		host++;
	}
	if(wildcard(host) && !allowany){
		fprintf(stderr, "drawsrv: refusing wildcard address '%s' without -A\n", host);
		fprintf(stderr, "drawsrv: this server has no authentication; bind only a test address\n");
		return -1;
	}

	memset(&hints, 0, sizeof hints);
	hints.ai_family = AF_UNSPEC;
	hints.ai_socktype = SOCK_STREAM;
	hints.ai_flags = AI_NUMERICSERV;
	n = getaddrinfo(host, port, &hints, &res);
	if(n != 0){
		fprintf(stderr, "drawsrv: %s: %s\n", host, gai_strerror(n));
		return -1;
	}

	fd = -1;
	for(rp=res; rp!=NULL; rp=rp->ai_next){
		fd = socket(rp->ai_family, rp->ai_socktype, rp->ai_protocol);
		if(fd < 0)
			continue;
		one = 1;
		setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
		if(bind(fd, rp->ai_addr, rp->ai_addrlen) == 0 && listen(fd, 16) == 0)
			break;
		close(fd);
		fd = -1;
	}
	if(fd < 0)
		fprintf(stderr, "drawsrv: cannot listen on %s:%s: %s\n", host, port, strerror(errno));
	freeaddrinfo(res);
	return fd;
}

int
netaccept(int lfd)
{
	int fd;

	for(;;){
		fd = accept(lfd, NULL, NULL);
		if(fd >= 0 || errno != EINTR)
			return fd;
	}
}

int
netrecv(int fd, void *buf, int n)
{
	int m;

	for(;;){
		m = recv(fd, buf, n, 0);
		if(m < 0 && errno == EINTR)
			continue;
		return m;
	}
}

int
netsend(int fd, void *buf, int n)
{
	char *p = buf;
	int m;

	while(n > 0){
		m = send(fd, p, n, 0);
		if(m < 0){
			if(errno == EINTR)
				continue;
			return -1;
		}
		p += m;
		n -= m;
	}
	return 0;
}

int
netclose(int fd)
{
	return close(fd);
}

int
hostenvset(char *name)
{
	return getenv(name) != NULL;
}
