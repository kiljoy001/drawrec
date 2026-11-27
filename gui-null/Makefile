ROOT=..
include ../Make.config
LIB=libgui.a

OFILES=\
	null.$O\

default: $(LIB)
$(LIB): $(OFILES)
	$(AR) r $(LIB) $(OFILES)
	$(RANLIB) $(LIB)
