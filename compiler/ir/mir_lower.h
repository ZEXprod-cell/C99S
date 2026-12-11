#ifndef C99S_MIR_LOWER_H
#define C99S_MIR_LOWER_H
#include "mir.h"
#include "../ast/ast.h"
/* Lower typed AST functions to scalar CFG MIR. Unsupported syntax is diagnosed, never silently erased. */
int mir_lower_ast(AstNode *program, MirModule *out, MirDiagnostic *diag);
#endif
