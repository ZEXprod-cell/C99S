#ifndef C99S_C_BACKEND_H
#define C99S_C_BACKEND_H
#include "../../ast/ast.h"
#include <stdio.h>
int c99s_c_emit(AstNode *root, FILE *out, char *error, size_t error_cap);
#endif
