# source this: 32-bit build flags using the local sysroot (no root needed)
SR=/home/ran-yakumo/Projects/mbaacc-nx/sysroot
export CC32="gcc -m32 -B$SR/usr/lib/i386-linux-gnu -B$SR/usr/lib/gcc/x86_64-linux-gnu/14/32 -isystem $SR/usr/include -isystem $SR/usr/include/i386-linux-gnu -L$SR/usr/lib/i386-linux-gnu -L$SR/usr/lib/gcc/x86_64-linux-gnu/14/32 -L/usr/lib/i386-linux-gnu"
export LIBS32="-l:libSDL2-2.0.so.0 -l:libGL.so.1 -l:libvorbisfile.so.3 -lm -lpthread"
