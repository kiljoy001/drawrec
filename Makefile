ROOT=.

# `make check` must work on a plain Linux box with no 9front and no window
# system.  The tests drive gui-null, so select the headless build for them.
ifneq ($(filter check,$(MAKECMDGOALS)),)
CONF ?= null
endif

include Make.config

OFILES=\
	main.$O\
	cpu.$O\
	aan.$O\
	secstore.$O\
	latin1.$O\
	$(OS)-factotum.$O\
	$(XOFILES)\

LIBS1=\
	kern/libkern.a\
	exportfs/libexportfs.a\
	libauth/libauth.a\
	libauthsrv/libauthsrv.a\
	libsec/libsec.a\
	libmp/libmp.a\
	libmemdraw/libmemdraw.a\
	libmemlayer/libmemlayer.a\
	libdraw/libdraw.a\
	gui-$(GUI)/libgui.a\
	libc/libc.a\
	libip/libip.a\

# stupid gcc
LIBS=$(LIBS1) $(LIBS1) $(LIBS1) libmachdep.a

default: $(TARG)
$(TARG): $(OFILES) $(LIBS)
	$(CC) $(LDFLAGS) -o $(TARG) $(OFILES) $(LIBS) $(LDADD)

%.$O: %.c
	$(CC) $(CFLAGS) $*.c

clean:
	rm -f *.o */*.o */*.a *.a drawterm drawterm.exe

libmachdep.a:
	(cd posix-port; $(MAKE))

kern/libkern.a:
	(cd kern; $(MAKE))

exportfs/libexportfs.a:
	(cd exportfs; $(MAKE))

libauth/libauth.a:
	(cd libauth; $(MAKE))
	
libauthsrv/libauthsrv.a:
	(cd libauthsrv; $(MAKE))

libmp/libmp.a:
	(cd libmp; $(MAKE))

libsec/libsec.a:
	(cd libsec; $(MAKE))

libmemdraw/libmemdraw.a:
	(cd libmemdraw; $(MAKE))

libmemlayer/libmemlayer.a:
	(cd libmemlayer; $(MAKE))

libdraw/libdraw.a:
	(cd libdraw; $(MAKE))

libc/libc.a:
	(cd libc; $(MAKE))

libip/libip.a:
	(cd libip; $(MAKE))

gui-$(GUI)/libgui.a:
	(cd gui-$(GUI); $(MAKE))

# Format, replay and exactness tests.  No 9front machine, no display, no
# network: everything runs against gui-null and the local draw client.
.PHONY: check
check:
	@echo "check: building headless drawterm and test tools"
	@$(MAKE) --no-print-directory CONF=null default
	@$(MAKE) --no-print-directory -C test CONF=null
	@$(MAKE) --no-print-directory -C replay CONF=null drawreplay drawrecdump
	sh test/rectest.sh
	sh test/exacttest.sh
	@echo "check: PASS"
