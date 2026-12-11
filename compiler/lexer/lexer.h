#ifndef C99S_LEXER_H
#define C99S_LEXER_H
#include <stddef.h>
typedef enum { TK_IDENT,TK_INT,TK_FLOAT,TK_STRING,TK_CHAR,TK_KEYWORD,TK_SYMBOL,TK_INTERP_START,TK_INTERP_TEXT,TK_INTERP_EXPR_START,TK_INTERP_EXPR_END,TK_INTERP_END,TK_EOF } TokenKind;
typedef struct { TokenKind kind; const char *text; size_t len,start,end; unsigned line,col; } Token;
typedef struct { Token *items; size_t count,capacity; } TokenVec;
typedef struct { const char *code,*message; size_t start,end; unsigned line,col; } Diagnostic;
int c99s_lex(const char *src, TokenVec *out, Diagnostic *err);
void c99s_tokens_free(TokenVec *v);
#endif