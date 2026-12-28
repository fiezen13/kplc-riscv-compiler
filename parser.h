/* 
 * @copyright (c) 2008, Hedspi, Hanoi University of Technology
 * @author Huu-Duc Nguyen
 * @version 1.0
 */
#ifndef __PARSER_H__
#define __PARSER_H__
#include "token.h"
#include "symtab.h"
#include "codegen.h"

void scan(void);
void eat(TokenType tokenType);

void compileProgram(void);
void compileBlock(int isMain, int paramCount, int isFunction);
void compileSubDecls(void);
void compileFuncDecl(void);
void compileProcDecl(void);
ConstantValue* compileUnsignedConstant(void);
ConstantValue* compileConstant(void);
ConstantValue* compileConstant2(void);
Type* compileType(void);
Type* compileBasicType(void);
void compileParams(void);
void compileParam(void);
void compileStatements(void);
void compileStatement(void);
Type* compileLValue(int* outSlot);
void compileAssignSt(void);
void compileCallSt(void);
void compileGroupSt(void);
void compileIfSt(void);
void compileElseSt(void);
void compileWhileSt(void);
void compileForSt(void);
Type* compileArgument(Object* param, ExprInfo* outInfo);
int compileArguments(ObjectNode* paramList, int paramCount, ExprInfo* singleArgInfo);
void compileCondition(const char* falseLabel);
Type* compileExpression(ExprInfo* outInfo);
Type* compileExpression2(ExprInfo* outInfo);
Type* compileExpression3(Type* argType1, ExprInfo* leftInfo);
Type* compileTerm(ExprInfo* outInfo);
Type* compileTerm2(Type* argType1, ExprInfo* leftInfo);
Type* compileFactor(ExprInfo* outInfo);
Type* compileIndexes(Type* arrayType, int addrSlot);

int compile(char *fileName);

#endif
