windres kaynak.rc -O coff -o kaynak.o
gcc -O2 -municode -mwindows -static -s karakutu.c kaynak.o -o KaraKutu.exe -lgdiplus -lpdh -lwevtapi -lole32 -lshell32 -luuid -ladvapi32 -lwbemuuid -loleaut32
