/* m8 OUT: texel * vertex colour in many states; every frame's pixels appended to OUT. Env FMT 0 rgba 1 rgb 2 565 3 4444 4 la */
#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
static double now(void){struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return t.tv_sec*1e3+t.tv_nsec/1e6;}
int main(int c,char**v){FILE*o=fopen(v[1],"wb");int al=getenv("ALPHA")?8:0,W=320,H=480;
 EGLDisplay d=eglGetDisplay(EGL_DEFAULT_DISPLAY);eglInitialize(d,0,0);EGLint at[]={EGL_SURFACE_TYPE,EGL_PBUFFER_BIT,EGL_RENDERABLE_TYPE,4,EGL_RED_SIZE,8,EGL_ALPHA_SIZE,al,EGL_NONE},n;EGLConfig cf;eglChooseConfig(d,at,&cf,1,&n);
 EGLint pa[]={EGL_WIDTH,W,EGL_HEIGHT,H,EGL_NONE},ca[]={EGL_CONTEXT_CLIENT_VERSION,2,EGL_NONE};EGLSurface s=eglCreatePbufferSurface(d,cf,pa);EGLContext x=eglCreateContext(d,cf,0,ca);eglMakeCurrent(d,s,s,x);
 const char*vs="attribute vec4 a_position;attribute vec4 a_color;attribute vec2 a_texCoord;varying lowp vec4 v_fragmentColor;varying mediump vec2 v_texCoord;void main(){gl_Position=a_position;v_fragmentColor=a_color;v_texCoord=a_texCoord;}";
 const char*fs="precision lowp float;varying vec4 v_fragmentColor;varying mediump vec2 v_texCoord;uniform sampler2D CC_Texture0;void main(){gl_FragColor=v_fragmentColor*texture2D(CC_Texture0,v_texCoord);}";
 GLuint p=glCreateProgram(),a=glCreateShader(GL_VERTEX_SHADER),b=glCreateShader(GL_FRAGMENT_SHADER);glShaderSource(a,1,&vs,0);glCompileShader(a);glShaderSource(b,1,&fs,0);glCompileShader(b);glAttachShader(p,a);glAttachShader(p,b);
 glBindAttribLocation(p,0,"a_position");glBindAttribLocation(p,1,"a_color");glBindAttribLocation(p,2,"a_texCoord");glLinkProgram(p);glUseProgram(p);
 GLuint t[5];glGenTextures(5,t);int S=256;unsigned char*q=malloc(S*S*4);unsigned short*u=malloc(S*S*2);
 for(int f=0;f<5;f++){glBindTexture(GL_TEXTURE_2D,t[f]);glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);glPixelStorei(GL_UNPACK_ALIGNMENT,1);
  int bp=0;for(int y=0;y<S;y++)for(int z=0;z<S;z++){int i=y*S+z;unsigned char r=z,g=y,bl=z^y,aa=255-(z+y)/2;
   if(f==0){q[i*4]=r;q[i*4+1]=g;q[i*4+2]=bl;q[i*4+3]=aa;}else if(f==1){q[i*3]=r;q[i*3+1]=g;q[i*3+2]=bl;}else if(f==4){q[i*2]=r;q[i*2+1]=g;}else u[i]=f==2?(r>>3)<<11|(g>>2)<<5|bl>>3:(r>>4)<<12|(g>>4)<<8|(bl>>4)<<4|aa>>4;}(void)bp;
  GLenum F[]={GL_RGBA,GL_RGB,GL_RGB,GL_RGBA,GL_LUMINANCE_ALPHA},T[]={GL_UNSIGNED_BYTE,GL_UNSIGNED_BYTE,GL_UNSIGNED_SHORT_5_6_5,GL_UNSIGNED_SHORT_4_4_4_4,GL_UNSIGNED_BYTE};glTexImage2D(GL_TEXTURE_2D,0,F[f],S,S,0,F[f],T[f],f==2||f==3?(void*)u:q);}
 static const float P[]={-1,-1,1,-1,-1,1,1,1},C[]={0,0,1,0,0,1,1,1};static const unsigned char K[5][16]={{255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255},{255,0,0,255,0,255,0,255,0,0,255,255,255,255,255,255},{255,255,255,0,255,255,255,255,128,128,128,128,10,20,30,40},{200,150,100,180,200,150,100,180,200,150,100,180,200,150,100,180},{1,2,3,4,254,253,252,251,127,128,129,130,64,32,16,8}};
 glVertexAttribPointer(0,2,GL_FLOAT,0,0,P);glVertexAttribPointer(2,2,GL_FLOAT,0,0,C);glEnableVertexAttribArray(0);glEnableVertexAttribArray(1);glEnableVertexAttribArray(2);glViewport(0,0,W,H);unsigned char*fb=malloc(W*H*4);
 static float FC[16];for(int i=0;i<16;i++)FC[i]=(i%4==3)?1.f:1.5f;
 for(int f=0;f<5;f++)for(int k=0;k<6;k++)for(int bl=0;bl<3;bl++){glBindTexture(GL_TEXTURE_2D,t[f]);if(k<5)glVertexAttribPointer(1,4,GL_UNSIGNED_BYTE,1,0,K[k]);else glVertexAttribPointer(1,4,GL_FLOAT,0,0,FC);/* k 5: 1.5, must not go 8-bit */
  if(bl){glEnable(GL_BLEND);glBlendFunc(bl==1?GL_SRC_ALPHA:GL_ONE,GL_ONE_MINUS_SRC_ALPHA);}else glDisable(GL_BLEND);glClearColor(.3,.6,.9,1);glClear(GL_COLOR_BUFFER_BIT);glDrawArrays(GL_TRIANGLE_STRIP,0,4);glReadPixels(0,0,W,H,GL_RGBA,GL_UNSIGNED_BYTE,fb);fwrite(fb,1,W*H*4,o);}
 fclose(o);glBindTexture(GL_TEXTURE_2D,t[0]);glVertexAttribPointer(1,4,GL_UNSIGNED_BYTE,1,0,K[3]);glEnable(GL_BLEND);glBlendFunc(GL_ONE,GL_ONE_MINUS_SRC_ALPHA);
 for(int L=1;L<=8;L*=2){double m=1e9;for(int i=0;i<15;i++){double t0=now();for(int j=0;j<L;j++)glDrawArrays(GL_TRIANGLE_STRIP,0,4);glFinish();double e=now()-t0;if(e<m)m=e;}printf("  %d layers %.2f ms\n",L,m);}
 printf("  err %x\n",glGetError());return 0;}
