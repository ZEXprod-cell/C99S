#ifndef C99S_PARSER_H
#define C99S_PARSER_H
#include "../ast/ast.h"
int c99s_parse(const char *src, AstNode **out, Diagnostic *err);
void c99s_ast_free(AstNode *n);
#endif