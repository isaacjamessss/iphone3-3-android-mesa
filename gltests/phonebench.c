/* phonebench: the same basics on two phones. Each line: best of several runs. */
#define _GNU_SOURCE
#include <fcntl.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
static double now(void){struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return t.tv_sec*1e9+t.tv_nsec;}
#define BEST(n,code) ({double b_=1e30;for(int r_=0;r_<(n);r_++){double t_=now();code;t_=now()-t_;if(t_<b_)b_=t_;}b_;})
static volatile uint32_t sink;
static void chase(size_t sz){size_t n=sz/64;uint32_t*o=malloc(n*4);char*m=mmap(0,sz,3,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);for(size_t i=0;i<n;i++)o[i]=i;uint32_t s=12345;for(size_t i=n-1;i;i--){s=s*1664525+1013904223;size_t j=(s>>8)%(i+1);uint32_t t=o[i];o[i]=o[j];o[j]=t;}
 for(size_t i=0;i<n;i++)*(void**)(m+o[i]*64)=m+o[(i+1)%n]*64;void*p=m;int N=400000;double t=BEST(5,{for(int i=0;i<N;i++)p=*(void*volatile*)p;});sink=(uintptr_t)p;printf("mem latency %5zu KB      %8.1f ns\n",sz/1024,t/N);munmap(m,sz);free(o);}
int main(void){setvbuf(stdout,0,_IOLBF,0);
 {uint32_t a=1;double t=BEST(5,{for(int i=0;i<5000000;i++)__asm__ volatile("add %0,%0,#1\nadd %0,%0,#1\nadd %0,%0,#1\nadd %0,%0,#1":"+r"(a));});printf("dependent adds           %8.0f M/s (= clock in MHz)\n",2e7/t*1e3);sink=a;}
 {uint32_t a=1;double t=BEST(5,{for(int i=0;i<3000000;i++){a=a*1664525u+i;a^=a>>13;if(a&4)a+=i;}});printf("integer + branches       %8.1f ns/iter\n",t/3e6);sink=a;}
 {float x=1;double t=BEST(5,{for(int i=0;i<2000000;i++)x=x*0.9999f+0.5f;});printf("scalar float mul+add     %8.1f ns\n",t/2e6);sink=x;}
 size_t K=1024;chase(16*K);chase(128*K);chase(384*K);chase(1024*K);chase(8192*K);
 {size_t z=8<<20;char*a=mmap(0,z,3,MAP_PRIVATE|MAP_ANONYMOUS,-1,0),*b=mmap(0,z,3,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);memset(a,1,z);memset(b,2,z);
  double t=BEST(5,memset(a,3,z));printf("memset 8 MB              %8.0f MB/s\n",z/t*1e3);t=BEST(5,memcpy(b,a,z));printf("memcpy 8 MB              %8.0f MB/s\n",z/t*1e3);
  t=BEST(5,{uint32_t s=0;uint32_t*w=(void*)a;for(size_t i=0;i<z/4;i+=8)s+=w[i]+w[i+1]+w[i+2]+w[i+3]+w[i+4]+w[i+5]+w[i+6]+w[i+7];sink=s;});printf("read 8 MB                %8.0f MB/s\n",z/t*1e3);}
 {double t=BEST(5,for(int i=0;i<200000;i++)syscall(SYS_getppid));printf("system call              %8.0f ns\n",t/2e5);}
 {int d=open("/dev/zero",O_RDONLY);char c[64];double t=BEST(5,for(int i=0;i<50000;i++)read(d,c,64));printf("read 64 B /dev/zero      %8.0f ns\n",t/5e4);}
 {int a[2],b[2];pipe(a);pipe(b);char c=0;if(!fork()){close(a[1]);while(read(a[0],&c,1)==1)write(b[1],&c,1);_exit(0);}double t=BEST(5,for(int i=0;i<5000;i++){write(a[1],&c,1);read(b[0],&c,1);});printf("switch between processes %8.1f us (round trip)\n",t/5e6);close(a[1]);wait(0);}
 {size_t z=4<<20;double t=BEST(5,{char*m=mmap(0,z,3,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);for(size_t i=0;i<z;i+=4096)m[i]=1;munmap(m,z);});printf("fresh page               %8.1f us\n",t/1024e3);}
 {double t=BEST(5,for(int i=0;i<50;i++){pid_t p=fork();if(!p)_exit(0);waitpid(p,0,0);});printf("fork + exit              %8.0f us\n",t/5e4);}
 return 0;}
