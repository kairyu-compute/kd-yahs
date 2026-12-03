CC?=		gcc
CFLAGS=		-O3 -Wall -fno-strict-aliasing
CPPFLAGS=
INCLUDES=
OBJS=
PROG=		kd-yahs juicer agp_to_fasta
PROG_EXTRA=
LIBS=		-lm -lz
DESTDIR=	~/bin

# Optional libdeflate acceleration (HAVE_LIBDEFLATE=auto|1|0)
HAVE_LIBDEFLATE?= auto
LIBDEFLATE_PREFIX?=

ifeq ($(HAVE_LIBDEFLATE),auto)
	ifneq ($(LIBDEFLATE_PREFIX),)
		HAVE_LIBDEFLATE:= 1
	else ifneq ($(wildcard /opt/homebrew/opt/libdeflate/include/libdeflate.h),)
		LIBDEFLATE_PREFIX:= /opt/homebrew/opt/libdeflate
		HAVE_LIBDEFLATE:= 1
	else ifneq ($(wildcard /usr/local/opt/libdeflate/include/libdeflate.h),)
		LIBDEFLATE_PREFIX:= /usr/local/opt/libdeflate
		HAVE_LIBDEFLATE:= 1
	else ifeq ($(shell pkg-config --exists libdeflate 2>/dev/null && echo 1),1)
		HAVE_LIBDEFLATE:= 1
	else ifneq ($(wildcard /usr/include/libdeflate.h),)
		HAVE_LIBDEFLATE:= 1
	else
		HAVE_LIBDEFLATE:= 0
	endif
endif

ifeq ($(HAVE_LIBDEFLATE),1)
	CPPFLAGS+= -DHAVE_LIBDEFLATE
	ifneq ($(LIBDEFLATE_PREFIX),)
		INCLUDES+= -I$(LIBDEFLATE_PREFIX)/include
		LIBS:= -L$(LIBDEFLATE_PREFIX)/lib -Wl,-rpath,$(LIBDEFLATE_PREFIX)/lib -ldeflate $(LIBS)
	else ifeq ($(shell pkg-config --exists libdeflate 2>/dev/null && echo 1),1)
		INCLUDES+= $(shell pkg-config --cflags libdeflate)
		LIBS:= $(shell pkg-config --libs libdeflate) $(LIBS)
	else ifneq ($(wildcard /opt/homebrew/opt/libdeflate/include/libdeflate.h),)
		INCLUDES+= -I/opt/homebrew/opt/libdeflate/include
		LIBS:= -L/opt/homebrew/opt/libdeflate/lib -Wl,-rpath,/opt/homebrew/opt/libdeflate/lib -ldeflate $(LIBS)
	else ifneq ($(wildcard /usr/local/opt/libdeflate/include/libdeflate.h),)
		INCLUDES+= -I/usr/local/opt/libdeflate/include
		LIBS:= -L/usr/local/opt/libdeflate/lib -Wl,-rpath,/usr/local/opt/libdeflate/lib -ldeflate $(LIBS)
	else
		LIBS:= -ldeflate $(LIBS)
	endif
endif

.PHONY: all extra clean depend test
.SUFFIXES:.c .o

.c.o:
		$(CC) -c $(CFLAGS) $(CPPFLAGS) $(INCLUDES) $< -o $@

all: $(PROG)

extra: all $(PROG_EXTRA)

debug: $(PROG)
debug: CFLAGS += -DDEBUG

kd-yahs: asset.o bamlite.o break.o graph.o kalloc.o kopen.o link.o sdict.o cov.o binomlite.o enzyme.o telo.o kd_gzio.o kd_budget.o yahs.o
		$(CC) $(CFLAGS) $^ -o $@ $(LIBS)

juicer: asset.o bamlite.o kalloc.o kopen.o sdict.o kd_gzio.o kd_budget.o juicer.o
		$(CC) $(CFLAGS) $^ -o $@ $(LIBS)

agp_to_fasta: asset.o kalloc.o kopen.o sdict.o kd_gzio.o kd_budget.o agp_to_fasta.o
		$(CC) $(CFLAGS) $^ -o $@ $(LIBS)

clean:
		rm -fr *.o a.out $(PROG) yahs $(PROG_EXTRA) *.dSYM build.log

install:
		cp $(PROG) $(DESTDIR)

test:
		@bash scripts/run_test.sh

depend:
		(LC_ALL=C; export LC_ALL; makedepend -Y -- $(CFLAGS) $(CPPFLAGS) -- *.c)
