/*
 * drawrecdump: print a drawrec log's header and records.
 *
 * Plain host C, no drawterm libraries.  The format is in doc/format.md.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <ctype.h>
#include <errno.h>

static uint32_t
get32(unsigned char *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1]<<8 | (uint32_t)p[2]<<16 | (uint32_t)p[3]<<24;
}

static uint64_t
get64(unsigned char *p)
{
	uint64_t v;
	int i;

	v = 0;
	for(i=7; i>=0; i--)
		v = v<<8 | p[i];
	return v;
}

static int
readfull(FILE *f, void *p, size_t n)
{
	return fread(p, 1, n, f) == n;
}

int
main(int argc, char **argv)
{
	FILE *f;
	unsigned char magic[8], hb[8], h[20], *body, *payload;
	uint32_t version, hlen, len, client, chan;
	uint64_t wall, t;
	int type;

	if(argc != 2){
		fprintf(stderr, "usage: drawrecdump log\n");
		return 2;
	}
	if((f = fopen(argv[1], "rb")) == NULL){
		fprintf(stderr, "drawrecdump: %s: %s\n", argv[1], strerror(errno));
		return 1;
	}
	if(!readfull(f, magic, sizeof magic) || memcmp(magic, "DRAWREC\n", 8) != 0){
		fprintf(stderr, "drawrecdump: not a drawrec log\n");
		return 1;
	}
	if(!readfull(f, hb, sizeof hb)){
		fprintf(stderr, "drawrecdump: truncated file header\n");
		return 1;
	}
	version = get32(hb);
	hlen = get32(hb+4);
	if(hlen > 1<<24){
		fprintf(stderr, "drawrecdump: unreasonable header length %u\n", hlen);
		return 1;
	}
	printf("magic DRAWREC\n");
	printf("version %u\n", version);
	printf("header-length %u\n", hlen);
	if(hlen > 0){
		if((body = malloc(hlen)) == NULL){
			fprintf(stderr, "drawrecdump: out of memory\n");
			return 1;
		}
		if(!readfull(f, body, hlen)){
			fprintf(stderr, "drawrecdump: truncated header body\n");
			return 1;
		}
		if(hlen >= 44){
			wall = get64(body);
			printf("wall-ns %llu\n", (unsigned long long)wall);
			printf("screen %d %d %d %d\n",
				(int)get32(body+8), (int)get32(body+12),
				(int)get32(body+16), (int)get32(body+20));
			printf("clipr %d %d %d %d\n",
				(int)get32(body+24), (int)get32(body+28),
				(int)get32(body+32), (int)get32(body+36));
			chan = get32(body+40);
			printf("chan 0x%08x\n", chan);
		}
		free(body);
	}

	for(;;){
		size_t got;

		got = fread(h, 1, sizeof h, f);
		if(got == 0){
			if(ferror(f)){
				fprintf(stderr, "drawrecdump: read error\n");
				return 1;
			}
			break;
		}
		if(got != sizeof h){
			fprintf(stderr, "drawrecdump: truncated record header\n");
			return 1;
		}
		len = get32(h);
		type = h[4];
		client = get32(h+8);
		t = get64(h+12);
		if(len > 64*1024*1024){
			fprintf(stderr, "drawrecdump: unreasonable record length %u\n", len);
			return 1;
		}
		if((payload = malloc(len > 0 ? len : 1)) == NULL){
			fprintf(stderr, "drawrecdump: out of memory\n");
			return 1;
		}
		if(!readfull(f, payload, len)){
			fprintf(stderr, "drawrecdump: truncated record payload\n");
			return 1;
		}
		printf("%.6f %c %u %u", (double)t/1e9, type, client, len);
		if(type == 'D' && len > 0)
			printf(" %c", isprint((unsigned char)payload[0]) ? payload[0] : '.');
		putchar('\n');
		free(payload);
	}
	fclose(f);
	return 0;
}
