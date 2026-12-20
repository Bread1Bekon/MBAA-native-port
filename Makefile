# NATIVE (32-bit Linux) build of the HLE runtime. Uses the local sysroot, no root required.
SR   := $(CURDIR)/sysroot
GCCL := $(SR)/usr/lib/gcc/x86_64-linux-gnu/14/32
CC   := gcc -m32 -B$(SR)/usr/lib/i386-linux-gnu -B$(GCCL)
CFLAGS  := -O1 -g -std=gnu11 -Wall -Wno-unused-function -Wno-unused-variable -fno-pie -fno-strict-aliasing \
           -msse2 -mfpmath=sse -isystem $(SR)/usr/include -isystem $(SR)/usr/include/i386-linux-gnu
LDFLAGS := -no-pie -L$(SR)/usr/lib/i386-linux-gnu -L$(GCCL) -L/usr/lib/i386-linux-gnu
LIBS    := -l:libSDL2-2.0.so.0 -l:libGL.so.1 -l:libm.so.6 -lpthread

SRCS := $(wildcard runtime/*.c)
OBJS := $(SRCS:runtime/%.c=build/%.o)

mbaa: $(OBJS)
	$(CC) $(LDFLAGS) -o $@ $(OBJS) $(LIBS)

build/%.o: runtime/%.c runtime/guest.h $(wildcard runtime/*.h)
	@mkdir -p build
	$(CC) $(CFLAGS) -c $< -o $@

clean:
	rm -rf build mbaa
.PHONY: clean

# ---- RECOMP32: same 32-bit process, but runs the recompiled C instead of the original x86 ------------
# (validates tools/recomp against the native build; not a shipping configuration)
GEN_SRCS := $(wildcard gen/*.c)
GEN_OBJS := $(GEN_SRCS:gen/%.c=build/rc32/gen_%.o)
RC_OBJS  := $(SRCS:runtime/%.c=build/rc32/%.o) build/rc32/rt.o
GENFLAGS := -O1 -foptimize-sibling-calls -ffp-contract=off -fno-pie -msse2 -mfpmath=sse -w -Irecomp_rt -Igen \
            -isystem $(SR)/usr/include -isystem $(SR)/usr/include/i386-linux-gnu $(RCTRACE)

mbaa_rc32: $(RC_OBJS) $(GEN_OBJS)
	$(CC) $(LDFLAGS) -o $@ $(RC_OBJS) $(GEN_OBJS) $(LIBS)
build/rc32/%.o: runtime/%.c $(wildcard runtime/*.h)
	@mkdir -p build/rc32
	$(CC) $(CFLAGS) -DRECOMP_EXEC -c $< -o $@
build/rc32/rt.o: recomp_rt/rt.c recomp_rt/cpu.h runtime/guest.h
	@mkdir -p build/rc32
	$(CC) $(CFLAGS) -DRECOMP_EXEC -Irecomp_rt -c $< -o $@
build/rc32/gen_%.o: gen/%.c recomp_rt/cpu.h
	@mkdir -p build/rc32
	$(CC) $(GENFLAGS) -c $< -o $@
gen: build/analysis.pkl tools/recomp/emit.py
	tools/venv/bin/python tools/recomp/emit.py
build/analysis.pkl: tools/recomp/analyze.py
	tools/venv/bin/python tools/recomp/analyze.py > build/analysis.txt

# ---- RECOMP64: 64-bit host, guest memory at gbase, recompiled code (same shape as the Switch build) ----
SR64 := $(CURDIR)/sysroot64
CFLAGS64 := -O1 -g -std=gnu11 -Wall -Wno-unused-function -Wno-unused-variable -fno-strict-aliasing -DRECOMP -DRECOMP_EXEC \
            -Werror=pointer-to-int-cast -Werror=int-to-pointer-cast -isystem $(SR64)/usr/include -isystem $(SR64)/usr/include/x86_64-linux-gnu
GENFLAGS64 := -O2 -ffp-contract=off -w -Irecomp_rt -Igen
RC64_OBJS := $(SRCS:runtime/%.c=build/rc64/%.o) build/rc64/rt.o build/rc64/gheap.o
GEN64_OBJS := $(GEN_SRCS:gen/%.c=build/rc64/gen_%.o)
mbaa64: $(RC64_OBJS) $(GEN64_OBJS)
	gcc -o $@ $(RC64_OBJS) $(GEN64_OBJS) -L/usr/lib/x86_64-linux-gnu -l:libSDL2-2.0.so.0 -l:libGL.so.1 -lm -lpthread
build/rc64/%.o: runtime/%.c $(wildcard runtime/*.h)
	@mkdir -p build/rc64
	gcc $(CFLAGS64) -c $< -o $@
build/rc64/%.o: recomp_rt/%.c recomp_rt/cpu.h runtime/guest.h
	@mkdir -p build/rc64
	gcc $(CFLAGS64) -Irecomp_rt -c $< -o $@
build/rc64/gen_%.o: gen/%.c recomp_rt/cpu.h
	@mkdir -p build/rc64
	gcc $(GENFLAGS64) -c $< -o $@
