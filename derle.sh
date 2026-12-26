#!/bin/sh
set -e
cd "$(dirname "$0")"
x86_64-w64-mingw32-windres kaynak.rc -O coff -o kaynak.o && x86_64-w64-mingw32-gcc -O2 -Wall -Wextra -municode -mwindows -static -s karakutu.c kaynak.o -o KaraKutu.exe -lgdiplus -lpdh -lwevtapi -lole32 -lshell32 -luuid -ladvapi32 -lwbemuuid -loleaut32
