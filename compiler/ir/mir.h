#ifndef C99S_MIR_H
#define C99S_MIR_H
#include <stddef.h>
#include <stdio.h>
#define MIR_MAX_BODIES 16
#define MIR_MAX_LOCALS 64
#define MIR_MAX_BLOCKS 64
#define MIR_MAX_STMTS 64

typedef enum { MIR_T_VOID, MIR_T_I32, MIR_T_I64, MIR_T_F64, MIR_T_BOOL, MIR_T_STRING, MIR_T_NAMED } MirType;
typedef enum { MIR_OP_NONE, MIR_OP_LOCAL, MIR_OP_I64, MIR_OP_F64, MIR_OP_BOOL, MIR_OP_STRING } MirOperandKind;
typedef struct { MirOperandKind kind; int local; long long i64; double f64; int boolean; const char *string; } MirOperand;
typedef enum { MIR_ST_NOP, MIR_ST_STORAGE_LIVE, MIR_ST_STORAGE_DEAD, MIR_ST_ASSIGN, MIR_ST_BINARY, MIR_ST_CALL, MIR_ST_DROP, MIR_ST_SET_TAG } MirStatementKind;
typedef struct { MirStatementKind kind; int dst; const char *op; MirOperand a,b; const char *symbol; } MirStatement;
typedef enum { MIR_TERM_NONE, MIR_TERM_GOTO, MIR_TERM_BRANCH, MIR_TERM_SWITCH, MIR_TERM_RETURN, MIR_TERM_ABORT, MIR_TERM_UNREACHABLE } MirTermKind;
typedef struct { MirTermKind kind; MirOperand value; int target,otherwise; int case_count; long long cases[16]; int targets[16]; } MirTerminator;
typedef struct { int id; MirStatement statements[MIR_MAX_STMTS]; int statement_count; MirTerminator term; } MirBlock;
typedef struct { char name[64]; MirType type; int is_param; char named_type[64]; } MirLocal;
typedef struct { char name[64]; MirType return_type; MirLocal locals[MIR_MAX_LOCALS]; int local_count; MirBlock blocks[MIR_MAX_BLOCKS]; int block_count; int entry; } MirBody;
typedef struct { MirBody bodies[MIR_MAX_BODIES]; int body_count; } MirModule;
typedef struct { const char *code,*message; int body,block,statement; } MirDiagnostic;
void mir_module_init(MirModule *m);
int mir_add_body(MirModule *m,const char *name,MirType ret);
int mir_add_local(MirBody *b,const char *name,MirType type,int is_param);
int mir_add_block(MirBody *b);
int mir_emit(MirBody *b,int block,MirStatement st);
int mir_terminate(MirBody *b,int block,MirTerminator term);
int mir_verify(const MirModule *m,MirDiagnostic *d);
void mir_dump(const MirModule *m,FILE *out);
#endif
