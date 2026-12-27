/* hsr N MODE K: what hides what. 640x960 renders, glFinish each.
 * MODE letters are drawn in order: c glClear, q strip quad, t one big triangle, u quad without uniforms (constant colour),
 * v big triangle without uniforms, x textured quad, d quad with depth test ALWAYS + writes (needs D) */
#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
static double now(void){struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return t.tv_sec*1e3+t.tv_nsec/1e6;}
static GLuint prog(const char*a,const char*b){GLuint p=glCreateProgram(),v=glCreateShader(GL_VERTEX_SHADER),f=glCreateShader(GL_FRAGMENT_SHADER);
 glShaderSource(v,1,&a,0);glCompileShader(v);glShaderSource(f,1,&b,0);glCompileShader(f);glAttachShader(p,v);glAttachShader(p,f);
 glBindAttribLocation(p,0,"q");glLinkProgram(p);return p;}
int main(int c,char**v){int N=atoi(v[1]);int RW=getenv("RW")?atoi(getenv("RW")):640,RH=getenv("RH")?atoi(getenv("RH")):960;
 EGLDisplay d=eglGetDisplay(EGL_DEFAULT_DISPLAY);eglInitialize(d,0,0);
 EGLint at[]={EGL_SURFACE_TYPE,EGL_PBUFFER_BIT,EGL_RENDERABLE_TYPE,EGL_OPENGL_ES2_BIT,EGL_RED_SIZE,8,EGL_ALPHA_SIZE,getenv("ALPHA")?8:0,EGL_DEPTH_SIZE,getenv("DEPTH")?16:0,EGL_NONE};
 EGLConfig cf;EGLint n=0,al,id;eglChooseConfig(d,at,&cf,1,&n);eglGetConfigAttrib(d,cf,EGL_ALPHA_SIZE,&al);eglGetConfigAttrib(d,cf,EGL_CONFIG_ID,&id);
 EGLint pa[]={EGL_WIDTH,RW,EGL_HEIGHT,RH,EGL_NONE},ca[]={EGL_CONTEXT_CLIENT_VERSION,2,EGL_NONE};
 EGLSurface s=eglCreatePbufferSurface(d,cf,pa);EGLContext x=eglCreateContext(d,cf,0,ca);eglMakeCurrent(d,s,s,x);
 const char*vs="attribute vec2 q;varying vec2 t;void main(){gl_Position=vec4(q,0.,1.);t=q*.5+.5;}",*vn="attribute vec2 q;void main(){gl_Position=vec4(q,0.,1.);}";
 GLuint pu=prog(vn,"precision mediump float;uniform vec4 k;void main(){gl_FragColor=k;}"),
  pc=prog(vn,"precision mediump float;void main(){gl_FragColor=vec4(.2,.6,.4,1.);}"),
  pt=prog(vs,"precision mediump float;varying vec2 t;uniform sampler2D s;void main(){gl_FragColor=texture2D(s,t);}");
 const char*sfv="uniform mat4 projection;uniform mat4 texture;attribute vec4 q;varying vec2 o;void main(){gl_Position=projection*q;o=(texture*(q*.5+.5)).st;}";
 GLuint pa1=prog(vs,"precision mediump float;varying vec2 t;uniform sampler2D s;void main(){gl_FragColor=texture2D(s,t);gl_FragColor.a=1.0;}"),
  psf=prog(sfv,"precision mediump float;uniform sampler2D s;varying vec2 o;void main(){gl_FragColor=texture2D(s,o);gl_FragColor.a=1.0;}"),
  psn=prog(sfv,"precision mediump float;uniform sampler2D s;varying vec2 o;void main(){gl_FragColor=texture2D(s,o);}");
 static const float I[16]={1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1};GLuint ps[2]={psf,psn};for(int i=0;i<2;i++){glUseProgram(ps[i]);glUniformMatrix4fv(glGetUniformLocation(ps[i],"projection"),1,0,I);glUniformMatrix4fv(glGetUniformLocation(ps[i],"texture"),1,0,I);}
 const char*cv="attribute vec2 q;attribute vec4 a_color;varying lowp vec4 vc;varying mediump vec2 t;void main(){gl_Position=vec4(q,0.,1.);t=q*.5+.5;vc=a_color;}";
 GLuint pm=prog(cv,"precision lowp float;varying vec4 vc;varying mediump vec2 t;uniform sampler2D s;void main(){gl_FragColor=vc*texture2D(s,t);}"),
  pk=prog(vs,"precision lowp float;varying mediump vec2 t;uniform vec4 c;uniform sampler2D s;void main(){gl_FragColor=c*texture2D(s,t);}");
 {GLint l=glGetAttribLocation(pm,"a_color");glDisableVertexAttribArray(l);glVertexAttrib4f(l,1,1,1,1);glUseProgram(pk);glUniform4f(glGetUniformLocation(pk,"c"),1,1,1,1);}
 GLint k=glGetUniformLocation(pu,"k");GLuint tx;glGenTextures(1,&tx);glBindTexture(GL_TEXTURE_2D,tx);
 int TW=getenv("TW")?atoi(getenv("TW")):256,TH=getenv("TH")?atoi(getenv("TH")):256;unsigned*px=malloc(TW*TH*4);for(int i=0;i<TW*TH;i++)px[i]=0x40000000|((i*77)&0xffffff);glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA,TW,TH,0,GL_RGBA,GL_UNSIGNED_BYTE,px);
 int fl=getenv("NEAR")?GL_NEAREST:GL_LINEAR;glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,fl);if(getenv("MIP")){glGenerateMipmap(GL_TEXTURE_2D);glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR_MIPMAP_NEAREST);}glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,fl);glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
 static const float Q[]={-1,-1,1,-1,-1,1,1,1},T[]={-1,-1,3,-1,-1,3};glEnableVertexAttribArray(0);glViewport(0,0,RW,RH);
 for(int m=2;m<c;m++){double mn=1e9,sum=0;unsigned pxl=0;
  for(int i=0;i<N+2;i++){double t0=now();
   for(char*o=v[m];*o;o++){int tri=*o=='t'||*o=='v';glVertexAttribPointer(0,2,GL_FLOAT,0,0,tri?T:Q);
    if(*o=='c'){glClearColor(0,.5,(i&1),1);glClear(GL_COLOR_BUFFER_BIT);continue;}
    if(*o=='b'||*o=='m'||*o=='k'){glEnable(GL_BLEND);glBlendFunc(GL_SRC_ALPHA,GL_ONE_MINUS_SRC_ALPHA);}else glDisable(GL_BLEND);glUseProgram(*o=='m'?pm:*o=='k'?pk:*o=='a'?pa1:*o=='s'?psf:*o=='n'?psn:*o=='x'||*o=='b'?pt:(*o=='u'||*o=='v')?pc:pu);
    if(*o=='q'||*o=='t'||*o=='d')glUniform4f(k,.1f*(o-v[m]+1),.5,.25,1);
    if(*o=='d'){glEnable(GL_DEPTH_TEST);glDepthFunc(GL_ALWAYS);}else glDisable(GL_DEPTH_TEST);
    glDrawArrays(GL_TRIANGLE_STRIP,0,tri?3:4);}
   glFinish();double dt=now()-t0;if(i<2)continue;sum+=dt;if(dt<mn)mn=dt;}
  glReadPixels(RW/2,RH/2,1,1,GL_RGBA,GL_UNSIGNED_BYTE,&pxl);
  unsigned*fb=malloc(RW*RH*4),h=2166136261u;glReadPixels(0,0,RW,RH,GL_RGBA,GL_UNSIGNED_BYTE,fb);for(int i=0;i<RW*RH;i++)h=(h^fb[i])*16777619u;free(fb);printf("hash %08x ",h);
  printf("%-6s avg %6.2f min %6.2f  px %08x (cfg %d alpha %d err %x)\n",v[m],sum/N,mn,pxl,id,al,glGetError());}
 return 0;}
