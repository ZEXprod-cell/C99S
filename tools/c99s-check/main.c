#include "../../compiler/typecheck/typecheck.h"
#include "../../compiler/borrow/borrow.h"
#include "../../compiler/ir/ir.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static char*readall(const char*p){FILE*f=fopen(p,"rb");long n;char*s;if(!f)return NULL;fseek(f,0,SEEK_END);n=ftell(f);rewind(f);s=malloc((size_t)n+1);if(!s){fclose(f);return NULL;}fread(s,1,(size_t)n,f);s[n]=0;fclose(f);return s;}
int main(int argc,char**argv){char*s;const char*path=NULL;int strict=0,skip=0,emit=0,i;Diagnostic e;AstNode*root=NULL;for(i=1;i<argc;i++){if(!strcmp(argv[i],"--strict"))strict=1;else if(!strcmp(argv[i],"--skip-borrow"))skip=1;else if(!strcmp(argv[i],"--emit-ir"))emit=1;else if(!path)path=argv[i];else{fprintf(stderr,"usage: c99s-check [--strict] [--skip-borrow] [--emit-ir] file.C9S\n");return 2;}}if(!path){fprintf(stderr,"usage: c99s-check [--strict] [--skip-borrow] [--emit-ir] file.C9S\n");return 2;}s=readall(path);if(!s){perror(path);return 2;}if(!c99s_typecheck_mode(s,&e,strict)){fprintf(stderr,"%s:%u:%u: %s: %s\n",path,e.line,e.col,e.code,e.message);free(s);return 1;}if(!c99s_parse(s,&root,&e)){fprintf(stderr,"%s:%u:%u: %s: %s\n",path,e.line,e.col,e.code,e.message);free(s);return 1;}if(!skip&&!borrow_check(root,&e)){fprintf(stderr,"%s:%u:%u: %s: %s\n",path,e.line,e.col,e.code,e.message);c99s_ast_free(root);free(s);return 1;}if(emit)c99s_emit_ir(root,stdout);c99s_ast_free(root);free(s);return 0;}
