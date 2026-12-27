/* drawbench FRAMES DRAWS: CPU time per draw, cocos2d-x's way: per quad batch a texture bind, a blend func, attribute
 * pointers into a VBO refilled every frame, glDrawElements; small target, so the GPU isn't the limit. Between draws it
 * walks 24 KB of its own data and calls into a few of its own functions, as a game's engine pushes the driver's code
 * out of the caches. Prints wall us (waits excluded: glFinish is outside) per draw (best and median frame) and a hash of the last frame. */
#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
static double cpu(void){struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return t.tv_sec*1e6+t.tv_nsec/1e3;}
#define F(n) __attribute__((noinline,aligned(64))) static unsigned f##n(unsigned a){for(int i=0;i<3;i++){a=a*(1664525u+n)+(a>>(n%7+3));a^=a<<(n%5+1);a+=0x9e37u*n;a=(a>>13)|(a<<19);}return a;}
#define F8(n) F(n##0)F(n##1)F(n##2)F(n##3)F(n##4)F(n##5)F(n##6)F(n##7)
F8(1)F8(2)F8(3)F8(4)F8(5)F8(6)F8(7)F8(8)
#define R8(n) f##n##0,f##n##1,f##n##2,f##n##3,f##n##4,f##n##5,f##n##6,f##n##7
static unsigned (*const fn[])(unsigned)={R8(1),R8(2),R8(3),R8(4),R8(5),R8(6),R8(7),R8(8)};
static int cmp(const void*a,const void*b){double x=*(double*)a-*(double*)b;return x<0?-1:x>0;}
struct V{float p[3];unsigned char c[4];float t[2];};
int main(int c,char**v){int N=c>1?atoi(v[1]):60,D=c>2?atoi(v[2]):60;
 EGLDisplay d=eglGetDisplay(EGL_DEFAULT_DISPLAY);eglInitialize(d,0,0);EGLint at[]={EGL_SURFACE_TYPE,EGL_PBUFFER_BIT,EGL_RENDERABLE_TYPE,4,EGL_RED_SIZE,8,EGL_ALPHA_SIZE,8,EGL_NONE},n;EGLConfig cf;eglChooseConfig(d,at,&cf,1,&n);
 EGLint pa[]={EGL_WIDTH,64,EGL_HEIGHT,64,EGL_NONE},ca[]={EGL_CONTEXT_CLIENT_VERSION,2,EGL_NONE};EGLSurface s=eglCreatePbufferSurface(d,cf,pa);EGLContext x=eglCreateContext(d,cf,0,ca);eglMakeCurrent(d,s,s,x);
 const char*vs="attribute vec4 a_position;attribute vec4 a_color;attribute vec2 a_texCoord;uniform mat4 m;varying lowp vec4 fc;varying mediump vec2 tc;void main(){gl_Position=m*a_position;fc=a_color;tc=a_texCoord;}";
 const char*fs="precision lowp float;varying vec4 fc;varying mediump vec2 tc;uniform sampler2D s;void main(){gl_FragColor=fc*texture2D(s,tc);}";
 GLuint p=glCreateProgram(),a=glCreateShader(GL_VERTEX_SHADER),b=glCreateShader(GL_FRAGMENT_SHADER);glShaderSource(a,1,&vs,0);glCompileShader(a);glShaderSource(b,1,&fs,0);glCompileShader(b);glAttachShader(p,a);glAttachShader(p,b);
 glBindAttribLocation(p,0,"a_position");glBindAttribLocation(p,1,"a_color");glBindAttribLocation(p,2,"a_texCoord");glLinkProgram(p);glUseProgram(p);GLint um=glGetUniformLocation(p,"m");
 GLuint t[8],bo[2];glGenTextures(8,t);unsigned*q=malloc(64*64*4);for(int i=0;i<8;i++){for(int j=0;j<4096;j++)q[j]=0xff000000|(j*(i+3)*911);glBindTexture(GL_TEXTURE_2D,t[i]);glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR);glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA,64,64,0,GL_RGBA,GL_UNSIGNED_BYTE,q);}
 glGenBuffers(2,bo);struct V*vb=malloc(D*4*sizeof*vb);unsigned short*ib=malloc(D*12);for(int i=0;i<D;i++){unsigned short k[]={0,1,2,3,2,1};for(int j=0;j<6;j++)ib[i*6+j]=k[j]+i*4;}
 glBindBuffer(GL_ELEMENT_ARRAY_BUFFER,bo[1]);glBufferData(GL_ELEMENT_ARRAY_BUFFER,D*12,ib,GL_STATIC_DRAW);glViewport(0,0,64,64);glEnable(GL_BLEND);
 unsigned*data=malloc(24576),acc=1;for(int i=0;i<6144;i++)data[i]=i*2654435761u;double*r=malloc(N*sizeof*r);
 for(int f=0;f<N+5;f++){double t0=cpu(),own=0;glClear(GL_COLOR_BUFFER_BIT);
  for(int i=0;i<D;i++)for(int j=0;j<4;j++){struct V*w=&vb[i*4+j];w->p[0]=-.9f+(i%8)*.2f+(j&1)*.3f;w->p[1]=-.9f+(i/8%8)*.2f+(j>>1)*.3f;w->p[2]=0;memset(w->c,200+(i&31),4);w->t[0]=j&1;w->t[1]=j>>1;}
  glBindBuffer(GL_ARRAY_BUFFER,bo[0]);glBufferData(GL_ARRAY_BUFFER,D*4*sizeof*vb,vb,GL_DYNAMIC_DRAW);
  for(int i=0;i<D;i++){double o0=cpu();for(int j=0;j<6144;j+=16)acc+=data[j];for(int j=0;j<64;j++)acc=fn[(j*7+i)&63](acc);own+=cpu()-o0;
   float m[16]={1,0,0,0,0,1,0,0,0,0,1,0,(i&3)*.01f,0,0,1};glUseProgram(p);glUniformMatrix4fv(um,1,0,m);glActiveTexture(GL_TEXTURE0);glBindTexture(GL_TEXTURE_2D,t[i&7]);glBlendFunc(i&1?GL_ONE:GL_SRC_ALPHA,GL_ONE_MINUS_SRC_ALPHA);
   glBindBuffer(GL_ARRAY_BUFFER,bo[0]);glEnableVertexAttribArray(0);glEnableVertexAttribArray(1);glEnableVertexAttribArray(2);glVertexAttribPointer(0,3,GL_FLOAT,0,sizeof(struct V),(void*)0);glVertexAttribPointer(1,4,GL_UNSIGNED_BYTE,1,sizeof(struct V),(void*)12);glVertexAttribPointer(2,2,GL_FLOAT,0,sizeof(struct V),(void*)16);
   glBindBuffer(GL_ELEMENT_ARRAY_BUFFER,bo[1]);glDrawElements(GL_TRIANGLES,6,GL_UNSIGNED_SHORT,(void*)(i*12));glBindBuffer(GL_ARRAY_BUFFER,0);glBindBuffer(GL_ELEMENT_ARRAY_BUFFER,0);}
  double e=(cpu()-t0-own)/D;glFinish();if(f>=5)r[f-5]=e;}
 unsigned h=2166136261u;unsigned*px=malloc(16384);glReadPixels(0,0,64,64,GL_RGBA,GL_UNSIGNED_BYTE,px);for(int i=0;i<4096;i++)h=(h^px[i])*16777619u;
 qsort(r,N,sizeof*r,cmp);printf("cpu us/draw: best %.1f median %.1f  hash %08x err %x%s\n",r[0],r[N/2],h,glGetError(),acc==7?"!":"");return 0;}
