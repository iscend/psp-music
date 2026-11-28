TARGET = ingame_music
OBJS   = main.o

BUILD_PRX        = 1
USE_KERNEL_LIBC  = 1
USE_KERNEL_LIBS  = 1

CFLAGS   = -Os -G0 -Wall -std=gnu99
LIBS     = -lpspmp3 -lpspaudio -lpspctrl -lpsputility

PSPSDK = $(shell psp-config --pspsdk-path)
include $(PSPSDK)/lib/build_prx.mak
