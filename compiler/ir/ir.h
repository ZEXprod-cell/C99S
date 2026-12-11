#ifndef C99S_IR_H
#define C99S_IR_H
#include "../ast/ast.h"
#include <stdio.h>
void c99s_emit_ir(AstNode *root, FILE *out);
#endif
