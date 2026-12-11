#ifndef C99S_TYPECHECK_H
#define C99S_TYPECHECK_H
#include "../parser/parser.h"
int c99s_typecheck(const char *src, Diagnostic *err);
int c99s_typecheck_ast(AstNode *root, Diagnostic *err);
int c99s_typecheck_mode(const char *src, Diagnostic *err, int strict);
int c99s_typecheck_ast_mode(AstNode *root, Diagnostic *err, int strict);
#endif