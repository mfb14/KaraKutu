#include <windows.h>
#include <time.h>
#include <string.h>
#include <float.h>
typedef struct{DWORD s,v,h,n,z;LONG t;DWORD g,gz;}H;typedef struct{char a[5][260];float d,l,m;DWORD f,g,i;}E;
int main(){HANDLE m=CreateFileMappingA(INVALID_HANDLE_VALUE,0,PAGE_READWRITE,0,65536,"MAHMSharedMemory");char*p=MapViewOfFile(m,FILE_MAP_ALL_ACCESS,0,0,0);H*h=(H*)p;E*e=(E*)(p+sizeof(H));
char*n[]={"GPU temperature","CPU1 temperature","CPU temperature","CPU power","FB usage"};float d[]={55,70,76.5f,88.25f,FLT_MAX};for(int i=0;i<5;i++){strcpy(e[i].a[0],n[i]);e[i].d=d[i];}
h->v=0x20000;h->h=sizeof(H);h->n=5;h->z=sizeof(E);h->s=0x4D41484D;for(int i=0;i<30;i++){h->t=time(0);Sleep(1000);}return 0;}
