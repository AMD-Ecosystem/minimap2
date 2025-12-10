CC=			hipcc # gcc
CFLAGS=		-Wall -Wextra -D__HIP_PLATFORM_AMD__ # -Wc++-compat 
CPPFLAGS=	-g -D__HIP_PLATFORM_AMD__
INCLUDES=	-I.
OBJS=		ksw2_gg.o ksw2_gg2.o ksw2_gg2_sse.o ksw2_extz.o ksw2_extz2_sse.o \
			ksw2_extd.o ksw2_extd2_sse.o ksw2_extf2_sse.o ksw2_exts2_sse.o ksw2_extz2_gpu_multialign.o ksw2_extd2_gpu_multialign.o ksw2_exts2_gpu_multialign.o \
			ksw2_extz2_gpu.o ksw2_extd2_gpu.o ksw2_exts2_gpu.o ksw2_extd2_gpu_single.o ksw2_extd2_gpu_packed.o\
			ksw2_extz2_gpu_single.o ksw2_exts2_gpu_single.o 
PROG=		ksw2-test
LIBS=		-lz

ifneq ($(old),)
	CPPFLAGS += -DOLD 
endif

ifneq ($(extz2_preset),)
	CPPFLAGS += -DEXTZ2_PRESET 
endif

ifneq ($(extd2_preset),)
	CPPFLAGS += -DEXTD2_PRESET 
endif

ifneq ($(splice_preset),)
	CPPFLAGS += -DSPLICE_PRESET
endif

ifneq ($(gaba),) # gaba source code directory
	CPPFLAGS += -DHAVE_GABA
	INCLUDES += -I$(gaba)
	LIBS_MORE += -L$(gaba)/build -lgaba
	CFLAGS += -msse4
endif

ifneq ($(parasail),) # parasail install prefix
	CPPFLAGS += -DHAVE_PARASAIL
	INCLUDES += -I$(parasail)/include
	LIBS_MORE += $(parasail)/lib/libparasail.a # don't link against the dynamic library
endif

ifeq ($(sse2),)
	CFLAGS += -march=native
endif

ifneq ($(avx2),)
	CFLAGS += -mavx2
endif

.SUFFIXES:.c .cpp .o

.c.o:
		$(CC) -c $(CFLAGS) $(CPPFLAGS) -DHAVE_KALLOC -O2 $(INCLUDES) -x hip $< -o $@

.cpp.o:
		$(CC) -c $(CFLAGS) $(CPPFLAGS) --save-temps -O3 -Rpass-analysis=kernel-resource-usage $(ARCH) $(INCLUDES) $< -o $@

all:$(PROG)

ksw2-test:cli.o kalloc.o $(OBJS) 
		$(CC) $(CFLAGS) $^ -o $@ $(LIBS_MORE) $(LIBS)
		
clean:
		rm -fr gmon.out *.o a.out $(PROG) $(PROG_EXTRA) *~ *.a *.dSYM session* slurm* gpucore* *gfx90a.out *.hipi *.bc *.hipfb *.hifbc *.s *.out.resolution.txt

depend:
		(LC_ALL=C; export LC_ALL; makedepend -Y -- $(CFLAGS) $(DFLAGS) -- *.c .cpp)

# DO NOT DELETE

cli.o: ksw2.h kseq.h
kalloc.o: kalloc.h
ksw2_extd.o: ksw2.h
ksw2_extd2_sse.o: ksw2.h
ksw2_extf2_sse.o: ksw2.h
ksw2_extz.o: ksw2.h
ksw2_extz2_sse.o: ksw2.h
ksw2_gg.o: ksw2.h
ksw2_gg2.o: ksw2.h
ksw2_gg2_sse.o: ksw2.h
ksw2_extd2_gpu_packed.o: ksw2.h
ksw2_extz2_gpu_multialign.o: ksw2.h
ksw2_extd2_gpu_multialign.o: ksw2.h
ksw2_exts2_gpu_multialign.o: ksw2.h
ksw2_extz2_gpu.o: ksw2.h
ksw2_extd2_gpu.o: ksw2.h
ksw2_exts2_gpu.o: ksw2.h
ksw2_extd2_gpu_single.o: ksw2.h
ksw2_exts2_gpu_single.o: ksw2.h
ksw2_extz2_gpu_single.o: ksw2.h
