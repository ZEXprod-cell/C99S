#include "borrow.h"
#include <string.h>

typedef struct { const char *name,*type; int moved,local; } Var;
typedef struct { int var,mut,scope,active; const char *name; } Loan;
typedef struct { Diagnostic *err; Var v[256]; Loan l[512]; int nv,nl,scope,loop,match,loop_base[32],errors; } B;
static const char *codes[]={"E_BORROW_OK","E_BORROW_USE_AFTER_MOVE","E_BORROW_CONFLICT_MUT_IMMUT","E_BORROW_DOUBLE_MUT","E_BORROW_RETURN_REF_TO_LOCAL","E_BORROW_MOVE_IN_LOOP","E_BORROW_MOVE_IN_MATCH","E_BORROW_USE_IN_MATCH_AFTER_MOVE","E_BORROW_AMBIGUOUS_LIFETIME"};
static void fail(B*b,AstNode*n,BorrowErrorCode c,const char*m){if(!b->errors){b->err->code=codes[c];b->err->message=m;b->err->start=n?n->start:0;b->err->end=n?n->end:0;b->err->line=n?n->line:0;b->err->col=n?n->col:0;}b->errors++;}
static int find(B*b,const char*n){int i;for(i=b->nv-1;i>=0;i--)if(b->v[i].name&&n&&!strcmp(b->v[i].name,n))return i;return -1;}
static int owned(const char*t){return t&&(!strcmp(t,"String")||!strncmp(t,"Array",5)||!strncmp(t,"Map",3));}
static const char*infer_owned_type(AstNode*n){AstNode*c;if(!n)return NULL;if(n->tag==AST_LITERAL&&n->text&&n->text[0]=='"')return "String";if(n->tag==AST_ARRAY)return "Array";if(n->tag==AST_MAP)return "Map";if(n->tag==AST_STRUCT_LITERAL&&n->first)return n->first->text;if(n->tag==AST_CALL&&(c=n->first)!=NULL&&c->tag==AST_PATH_EXPR&&c->text){if(!strcmp(c->text,"String::from"))return "String";if(!strcmp(c->text,"Array::new"))return "Array";if(!strcmp(c->text,"Map::new"))return "Map";}return NULL;}
static int moved(B*b,int i){return i>=0&&b->v[i].moved;}
static void consume(B*b,AstNode*n){int i;if(!n||n->tag!=AST_PATH_EXPR||(i=find(b,n->text))<0||!owned(b->v[i].type))return;if(b->v[i].moved){fail(b,n,b->v[i].moved==2?(b->match?E_BORROW_USE_IN_MATCH_AFTER_MOVE:E_BORROW_MOVE_IN_MATCH):E_BORROW_USE_AFTER_MOVE,"use after move");return;}b->v[i].moved=1;if(b->loop&&i<b->loop_base[b->loop-1])fail(b,n,E_BORROW_MOVE_IN_LOOP,"move of outer value inside loop");if(b->match)b->v[i].moved=2;}
static int loan_conflict(B*b,int i,int mut){int j,immut=0,mutable=0;for(j=0;j<b->nl;j++)if(b->l[j].active&&b->l[j].var==i){if(b->l[j].mut)mutable++;else immut++;}if(mut&&mutable)return 2;if((mut&&immut)||(!mut&&mutable))return 1;return 0;}
static void addloan(B*b,int i,int mut,const char*name,AstNode*n){int e;if(i<0)return;e=loan_conflict(b,i,mut);if(e==1)fail(b,n,E_BORROW_CONFLICT_MUT_IMMUT,"mutable and immutable borrow conflict");else if(e==2)fail(b,n,E_BORROW_DOUBLE_MUT,"multiple mutable borrows");if(b->nl<512){Loan*l=&b->l[b->nl++];l->var=i;l->mut=mut;l->scope=b->scope;l->active=1;l->name=name;}}
static void walk(B*,AstNode*);
static void params(B*b,AstNode*n,int*refs){for(;n;n=n->next){if(n->tag==AST_PARAM&&n->text&&strcmp(n->text,"(")&&n->first&&b->nv<256){Var*v=&b->v[b->nv++];v->name=n->text;v->type=n->first->text;v->local=0;v->moved=0;if(n->first->tag==AST_TYPE_REF)(*refs)++;}params(b,n->first,refs);}}
static void walk(B*b,AstNode*n){AstNode*q;if(!n)return;switch(n->tag){
case AST_FN_DECL:{AstNode*rt=NULL,*p;int refs=0;b->nv=0;params(b,n->first,&refs);for(p=n->first;p&&p!=n->last;p=p->next)if(p->tag==AST_TYPE_REF)rt=p;if(rt&&refs>1)fail(b,n,E_BORROW_AMBIGUOUS_LIFETIME,"ambiguous output reference lifetime");break;}
case AST_LET_STMT:{AstNode*pat=n->first,*ty=pat?pat->next:NULL,*init=n->last;const char*t=ty&&ty->tag==AST_TYPE_PATH?ty->text:NULL;if(init&&init->tag==AST_PATH_EXPR)consume(b,init);if(pat&&pat->text&&b->nv<256){Var*v=&b->v[b->nv++];v->name=pat->text;v->type=t?t:infer_owned_type(init);v->moved=0;v->local=1;if(init&&init->tag==AST_UNARY&&init->first&&init->first->tag==AST_PATH_EXPR&&(!strcmp(init->text,"&")||!strcmp(init->text,"mut"))){int src=find(b,init->first->text);addloan(b,src,!strcmp(init->text,"mut"),v->name,init);}}if(init&&init->tag!=AST_PATH_EXPR&&init->tag!=AST_UNARY)walk(b,init);return;}
case AST_PATH_EXPR:{int i=find(b,n->text);if(moved(b,i))fail(b,n,b->v[i].moved==2?(b->match?E_BORROW_USE_IN_MATCH_AFTER_MOVE:E_BORROW_MOVE_IN_MATCH):E_BORROW_USE_AFTER_MOVE,"use after move");return;}
case AST_UNARY:if(n->first&&n->first->tag==AST_PATH_EXPR&&(!strcmp(n->text,"&")||!strcmp(n->text,"mut"))){int i=find(b,n->first->text);addloan(b,i,!strcmp(n->text,"mut"),NULL,n);return;}break;
case AST_CALL:{AstNode*callee=n->first;for(q=callee?callee->next:NULL;q;q=q->next){if(callee&&callee->tag==AST_PATH_EXPR&&callee->text&&!strcmp(callee->text,"drop")&&q->tag==AST_PATH_EXPR){int j;for(j=0;j<b->nl;j++)if(b->l[j].active&&b->l[j].name&&!strcmp(b->l[j].name,q->text))b->l[j].active=0;}else if(q->tag==AST_PATH_EXPR)consume(b,q);else walk(b,q);}if(callee)walk(b,callee);return;}
case AST_RETURN_STMT:if(n->first&&n->first->tag==AST_UNARY&&n->first->first&&n->first->first->tag==AST_PATH_EXPR&& !strcmp(n->first->text,"&")){int i=find(b,n->first->first->text);if(i>=0&&b->v[i].local)fail(b,n,E_BORROW_RETURN_REF_TO_LOCAL,"return reference to local");}else if(n->first&&n->first->tag==AST_PATH_EXPR)consume(b,n->first);if(n->first&&n->first->tag==AST_PATH_EXPR)return;break;
case AST_WHILE_STMT:case AST_FOR_STMT:if(b->loop<32)b->loop_base[b->loop]=b->nv;b->loop++;break;
case AST_MATCH_EXPR:b->match++;break;
case AST_BLOCK:b->scope++;break;
case AST_ASSIGNMENT:if(n->last)consume(b,n->last);if(n->first)walk(b,n->first);return;
case AST_IF_EXPR:case AST_STRUCT_LITERAL:case AST_MATCH_ARM:break;
default:break;
}for(q=n->first;q;q=q->next)walk(b,q);if(n->tag==AST_BLOCK){int j;for(j=0;j<b->nl;j++)if(b->l[j].active&&b->l[j].scope>=b->scope)b->l[j].active=0;b->scope--;}if(n->tag==AST_WHILE_STMT||n->tag==AST_FOR_STMT)b->loop--;if(n->tag==AST_MATCH_EXPR)b->match--;}
int borrow_check(AstNode*root,Diagnostic*err){B b;memset(&b,0,sizeof b);b.err=err;walk(&b,root);return b.errors==0;}
