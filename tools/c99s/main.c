#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include "../../compiler/parser/parser.h"
#include "../../compiler/typecheck/typecheck.h"
#include "../../compiler/borrow/borrow.h"
#include "../../compiler/backend/c/c_backend.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#ifdef _WIN32
#include <process.h>
#include <direct.h>
#include <io.h>
#define mkdir(p, m) _mkdir(p)
#define unlink _unlink
#define getpid _getpid
static int runv(char*const av[]){
    intptr_t ret = _spawnvp(_P_WAIT, av[0], (const char* const*)av);
    return (int)ret;
}
#else
#include <unistd.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <sys/stat.h>
static int runv(char*const av[]){pid_t p=fork();int st;if(p<0)return -1;if(!p){execvp(av[0],av);_exit(127);}if(waitpid(p,&st,0)<0)return -1;if(WIFEXITED(st))return WEXITSTATUS(st);return 128+WTERMSIG(st);}
#endif
static char*readall(const char*p){FILE*f=fopen(p,"rb");long n;char*s;if(!f)return NULL;fseek(f,0,SEEK_END);n=ftell(f);rewind(f);s=malloc((size_t)n+1);if(!s){fclose(f);return NULL;}if(fread(s,1,(size_t)n,f)!=(size_t)n){free(s);fclose(f);return NULL;}s[n]=0;fclose(f);return s;}
static void default_out(const char*src,char*out,size_t n){
    const char*dot;
    snprintf(out,n,"%s",src);
    dot=strrchr(out,'.');
    if(dot&&!strcmp(dot,".C9S"))*((char*)dot)=0;
#ifdef _WIN32
    strncat(out,".exe",n-strlen(out)-1);
#endif
}
int main(int argc,char**argv){const char*cmd,*src=NULL,*out=NULL;int emit=0,i,runmode=0;char cpath[PATH_MAX],defaultpath[PATH_MAX],runpath[PATH_MAX],errbuf[256];char*text;AstNode*root=NULL;Diagnostic d;FILE*f;int status;if(argc<3){fprintf(stderr,"usage: c99s build|run file.C9S [-o out] [--emit-c]\n");return 2;}cmd=argv[1];runmode=!strcmp(cmd,"run");if(!runmode&&strcmp(cmd,"build")){fprintf(stderr,"c99s: expected build or run\n");return 2;}for(i=2;i<argc;i++){if(!strcmp(argv[i],"--emit-c"))emit=1;else if(!strcmp(argv[i],"-o")&&i+1<argc)out=argv[++i];else if(!src)src=argv[i];else{fprintf(stderr,"c99s: unexpected argument %s\n",argv[i]);return 2;}}if(!src){fprintf(stderr,"c99s: missing source file\n");return 2;}text=readall(src);if(!text){perror(src);return 2;}if(!c99s_typecheck_mode(text,&d,1)){fprintf(stderr,"%s:%u:%u: %s: %s\n",src,d.line,d.col,d.code,d.message);free(text);return 1;}if(!c99s_parse(text,&root,&d)){fprintf(stderr,"%s:%u:%u: %s: %s\n",src,d.line,d.col,d.code,d.message);free(text);return 1;}if(!borrow_check(root,&d)){fprintf(stderr,"%s:%u:%u: %s: %s\n",src,d.line,d.col,d.code,d.message);c99s_ast_free(root);free(text);return 1;}if(emit){status=c99s_c_emit(root,stdout,errbuf,sizeof errbuf)?0:1;if(status)fprintf(stderr,"%s\n",errbuf);c99s_ast_free(root);free(text);return status;}mkdir(".c99s",0777);mkdir(".c99s/build",0777);default_out(src,defaultpath,sizeof defaultpath);if(runmode){
#ifdef _WIN32
snprintf(runpath,sizeof runpath,".c99s/build/run-%ld.exe",(long)getpid());
#else
snprintf(runpath,sizeof runpath,".c99s/build/run-%ld",(long)getpid());
#endif
out=runpath;}else if(!out)out=defaultpath;snprintf(cpath,sizeof cpath,".c99s/build/generated-%ld.c",(long)getpid());f=fopen(cpath,"wb");if(!f){perror(cpath);c99s_ast_free(root);free(text);return 2;}if(!c99s_c_emit(root,f,errbuf,sizeof errbuf)){fclose(f);fprintf(stderr,"%s\n",errbuf);unlink(cpath);c99s_ast_free(root);free(text);return 1;}fclose(f);c99s_ast_free(root);free(text);{
#ifdef _WIN32
char*av[]={(char*)"gcc",(char*)"-std=c99",(char*)"-O1",(char*)"-Iruntime",cpath,(char*)"runtime/c99s_rt.c",(char*)"-o",(char*)out,(char*)"-lgdi32",(char*)"-luser32",(char*)"-lwinmm",(char*)"-lm",NULL};
#else
char*av[]={(char*)"gcc",(char*)"-std=c99",(char*)"-O1",(char*)"-Iruntime",cpath,(char*)"runtime/c99s_rt.c",(char*)"-o",(char*)out,(char*)"-lm",NULL};
#endif
status=runv(av);}if(status==127||status<0){fprintf(stderr,"gcc required for C backend\n");unlink(cpath);return 2;}if(status){unlink(cpath);return status;}unlink(cpath);if(runmode){char*av[]={(char*)out,NULL};status=runv(av);unlink(out);return status;}return 0;}
