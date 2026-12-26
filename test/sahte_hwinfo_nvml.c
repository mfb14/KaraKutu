/* Test: DLL olarak derlenirse sahte nvml, EXE olarak derlenirse sahte HWiNFO */
#include <windows.h>
#include <time.h>
#include <string.h>
#include <stdlib.h>
#ifdef NVML
#define E __declspec(dllexport) int
E nvmlInit_v2(void){return 0;} E nvmlShutdown(void){return 0;}
E nvmlDeviceGetHandleByIndex_v2(unsigned i,void**d){*d=(void*)1;return 0;}
E nvmlDeviceGetTemperature(void*d,int s,unsigned*t){*t=71;return 0;}
E nvmlDeviceGetPowerUsage(void*d,unsigned*t){*t=215500;return 0;}
E nvmlDeviceGetEnforcedPowerLimit(void*d,unsigned*t){*t=285000;return 0;}
E nvmlDeviceGetUtilizationRates(void*d,unsigned*u){u[0]=97;u[1]=40;return 0;}
E nvmlDeviceGetClockInfo(void*d,int c,unsigned*t){*t=c?10500:2700;return 0;}
E nvmlDeviceGetFanSpeed(void*d,unsigned*t){*t=55;return 0;}
E nvmlDeviceGetMemoryInfo(void*d,unsigned long long*m){m[0]=12ull<<30;m[1]=4ull<<30;m[2]=8ull<<30;return 0;}
E nvmlDeviceGetCurrentClocksThrottleReasons(void*d,unsigned long long*r){*r=4;return 0;}
#else
#pragma pack(push,1)
typedef struct{DWORD a,b,c;long long poll;DWORD so,ss,sn,ro,rs,rn;}H;
typedef struct{DWORD t,s,i;char o[128],u[128],un[16];double v,mn,mx,av;char pad[144];}R;
#pragma pack(pop)
int main(int c,char**v){
 HANDLE m=CreateFileMappingA(INVALID_HANDLE_VALUE,0,PAGE_READWRITE,0,65536,"Global\\HWiNFO_SENS_SM2");
 CreateMutexA(0,0,"Global\\HWiNFO_SM2_MUTEX");
 BYTE*p=MapViewOfFile(m,FILE_MAP_ALL_ACCESS,0,0,0);H*h=(H*)p;R*r=(R*)(p+1000);
 struct{int t;char*n;double v;}x[]={{1,"CPU",44},{1,"CPU (Tctl/Tdie)",83.4},{5,"CPU Package Power",121.7},{2,"+12V",11.904},{2,"+5V",5.04},{1,"SPD Hub Temperature",48},{1,"SPD Hub Temperature",52.5},{2,"Vcore",1.201},{8,"Total Errors",0}};
 int n=sizeof x/sizeof*x;for(int i=0;i<n;i++){r[i].t=x[i].t;strcpy(r[i].o,x[i].n);r[i].v=x[i].v;}
 h->ro=1000;h->rs=sizeof(R);h->rn=n;h->a=0x53695748;
 for(int i=0;i<atoi(v[1]);i++){h->poll=time(0);Sleep(1000);} return 0;}
#endif
