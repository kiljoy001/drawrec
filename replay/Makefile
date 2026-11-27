ROOT=..
CONF?=null
include ../Make.config

TARG=drawreplay
OFILES=\
	drawreplay.$O\
	latin1.$O\

LIBS1=\
	$(ROOT)/kern/libkern.a\
	$(ROOT)/exportfs/libexportfs.a\
	$(ROOT)/libauth/libauth.a\
	$(ROOT)/libauthsrv/libauthsrv.a\
	$(ROOT)/libsec/libsec.a\
	$(ROOT)/libmp/libmp.a\
	$(ROOT)/libmemdraw/libmemdraw.a\
	$(ROOT)/libmemlayer/libmemlayer.a\
	$(ROOT)/libdraw/libdraw.a\
	$(ROOT)/gui-$(GUI)/libgui.a\
	$(ROOT)/libc/libc.a\
	$(ROOT)/libip/libip.a\

LIBS=$(LIBS1) $(LIBS1) $(LIBS1) $(ROOT)/libmachdep.a

default: $(TARG)
$(TARG): $(OFILES) $(LIBS)
	$(CC) $(LDFLAGS) -o $(TARG) $(OFILES) $(LIBS) $(LDADD)

%.$O: %.c
	$(CC) $(CFLAGS) $*.c

latin1.$O: $(ROOT)/latin1.c
	$(CC) $(CFLAGS) $(ROOT)/latin1.c

# plain host C, no drawterm libraries
drawrecdump: drawrecdump.c
	$(CC) -O2 -Wall -o drawrecdump drawrecdump.c
