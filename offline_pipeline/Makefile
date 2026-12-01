CC = gcc
ROOT = ..
CFLAGS = -O2 -Wall -I$(ROOT)/ew_gui_tools/common/include -I$(ROOT)/ew_gui_tools/wavestore \
         -I$(EW_HOME)/$(EW_VERSION)/include -D_LINUX -D_REENTRANT
LIBS = $(ROOT)/ew_gui_tools/wavestore/libwavestore.a \
       $(EW_HOME)/$(EW_VERSION)/lib/libmseed2.a -lm -lpthread

wave2traces: wave2traces.c $(ROOT)/ew_gui_tools/common/src/ewgui_sds.c
	$(CC) $(CFLAGS) -o $@ wave2traces.c $(ROOT)/ew_gui_tools/common/src/ewgui_sds.c $(LIBS)
