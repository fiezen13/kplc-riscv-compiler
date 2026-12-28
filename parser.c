/*
 * @copyright (c) 2008, Hedspi, Hanoi University of Technology
 * @author Huu-Duc Nguyen
 * @version 1.0
 *
 * Modified for direct RISC-V (RV32IM) register-based code generation.
 * Hỗ trợ 3 mức tối ưu (-O0, -O1, -O2) để đo đạc và so sánh kích thước mã.
 */
#include <stdio.h>
#include <stdlib.h>

#include "reader.h"
#include "scanner.h"
#include "parser.h"
#include "semantics.h"
#include "error.h"
#include "debug.h"
#include "codegen.h"

Token *currentToken;
Token *lookAhead;

extern Type* intType;
extern Type* charType;
extern SymTab* symtab;
extern int optLevel;

void scan(void) {
  Token* tmp = currentToken;
  currentToken = lookAhead;
  lookAhead = getValidToken();
  free(tmp);
}

void eat(TokenType tokenType) {
  if (lookAhead->tokenType == tokenType) {
    scan();
  } else missingToken(tokenType, lookAhead->lineNo, lookAhead->colNo);
}

/* Kiểm tra obj có thể đọc/ghi trực tiếp bằng offset(fp) ở level 0 không (-O1 trở lên) */
static int tryGetDirectLocalOffset(Object* obj, int* outByteOffset) {
  if (optLevel < 1) return 0;

  switch (obj->kind) {
  case OBJ_VARIABLE:
    if (obj->varAttrs->type->typeClass != TP_ARRAY &&
        computeNestedLevel(VARIABLE_SCOPE(obj)) == 0) {
      *outByteOffset = localOffsetToBytes(VARIABLE_OFFSET(obj));
      return 1;
    }
    return 0;
  case OBJ_PARAMETER:
    if (obj->paramAttrs->kind == PARAM_VALUE &&
        computeNestedLevel(PARAMETER_SCOPE(obj)) == 0) {
      *outByteOffset = localOffsetToBytes(PARAMETER_OFFSET(obj));
      return 1;
    }
    return 0;
  case OBJ_FUNCTION:
    if (computeNestedLevel(FUNCTION_SCOPE(obj)) == 0) {
      *outByteOffset = RV_BYTE_OFFSET;
      return 1;
    }
    return 0;
  default:
    return 0;
  }
}

void compileProgram(void) {
  Object* program;

  eat(KW_PROGRAM);
  eat(TK_IDENT);

  program = createProgramObject(currentToken->string);
  program->progAttrs->codeAddress = 0;
  enterBlock(program->progAttrs->scope);

  genFileHeader();
  eat(SB_SEMICOLON);

  compileBlock(1, 0, 0);
  eat(SB_PERIOD);

  genMainExit();
  exitBlock();
}

void compileConstDecls(void) {
  Object* constObj;
  ConstantValue* constValue;

  if (lookAhead->tokenType == KW_CONST) {
    eat(KW_CONST);
    do {
      eat(TK_IDENT);
      checkFreshIdent(currentToken->string);
      constObj = createConstantObject(currentToken->string);
      declareObject(constObj);

      eat(SB_EQ);
      constValue = compileConstant();
      constObj->constAttrs->value = constValue;

      eat(SB_SEMICOLON);
    } while (lookAhead->tokenType == TK_IDENT);
  }
}

void compileTypeDecls(void) {
  Object* typeObj;
  Type* actualType;

  if (lookAhead->tokenType == KW_TYPE) {
    eat(KW_TYPE);
    do {
      eat(TK_IDENT);

      checkFreshIdent(currentToken->string);
      typeObj = createTypeObject(currentToken->string);
      declareObject(typeObj);

      eat(SB_EQ);
      actualType = compileType();
      typeObj->typeAttrs->actualType = actualType;

      eat(SB_SEMICOLON);
    } while (lookAhead->tokenType == TK_IDENT);
  }
}

void compileVarDecls(void) {
  Object* varObj;
  Type* varType;

  if (lookAhead->tokenType == KW_VAR) {
    eat(KW_VAR);
    do {
      eat(TK_IDENT);
      checkFreshIdent(currentToken->string);
      varObj = createVariableObject(currentToken->string);
      eat(SB_COLON);
      varType = compileType();
      varObj->varAttrs->type = varType;
      declareObject(varObj);
      eat(SB_SEMICOLON);
    } while (lookAhead->tokenType == TK_IDENT);
  }
}

void compileBlock(int isMain, int paramCount, int isFunction) {
  char bodyLabel[64];
  size_t jmpPos;
  int hasSubDecls;

  newLabel(bodyLabel, isMain ? "L_main_body" : "L_body");
  jmpPos = getAsmPos();
  genJump(bodyLabel);

  compileConstDecls();
  compileTypeDecls();
  compileVarDecls();

  hasSubDecls = (lookAhead->tokenType == KW_FUNCTION || lookAhead->tokenType == KW_PROCEDURE);
  /* -O2: nếu khối không có hàm/thủ tục con lồng bên trong thì bỏ lệnh nhảy thừa */
  if (optLevel >= 2 && !hasSubDecls) {
    truncateAsm(jmpPos);
  } else {
    compileSubDecls();
    genLabel(bodyLabel);
  }

  if (isMain) {
    genMainPrologue(symtab->currentScope->frameSize);
  } else {
    genSubprogPrologue(symtab->currentScope->frameSize, paramCount, isFunction);
  }

  eat(KW_BEGIN);
  compileStatements();
  eat(KW_END);
}

void compileSubDecls(void) {
  while ((lookAhead->tokenType == KW_FUNCTION) || (lookAhead->tokenType == KW_PROCEDURE)) {
    if (lookAhead->tokenType == KW_FUNCTION)
      compileFuncDecl();
    else compileProcDecl();
  }
}

void compileFuncDecl(void) {
  Object* funcObj;
  Type* returnType;
  int labelId;

  eat(KW_FUNCTION);
  eat(TK_IDENT);

  checkFreshIdent(currentToken->string);
  funcObj = createFunctionObject(currentToken->string);
  labelId = registerSubprogLabel("func", currentToken->string);
  funcObj->funcAttrs->codeAddress = labelId;
  declareObject(funcObj);

  enterBlock(funcObj->funcAttrs->scope);

  compileParams();

  eat(SB_COLON);
  returnType = compileBasicType();
  funcObj->funcAttrs->returnType = returnType;

  eat(SB_SEMICOLON);

  genLabel(getSubprogLabel(labelId));
  compileBlock(0, funcObj->funcAttrs->paramCount, 1);
  genSubprogEpilogue(1);

  eat(SB_SEMICOLON);
  exitBlock();
}

void compileProcDecl(void) {
  Object* procObj;
  int labelId;

  eat(KW_PROCEDURE);
  eat(TK_IDENT);

  checkFreshIdent(currentToken->string);
  procObj = createProcedureObject(currentToken->string);
  labelId = registerSubprogLabel("proc", currentToken->string);
  procObj->procAttrs->codeAddress = labelId;
  declareObject(procObj);

  enterBlock(procObj->procAttrs->scope);

  compileParams();

  eat(SB_SEMICOLON);

  genLabel(getSubprogLabel(labelId));
  compileBlock(0, procObj->procAttrs->paramCount, 0);
  genSubprogEpilogue(0);

  eat(SB_SEMICOLON);
  exitBlock();
}

ConstantValue* compileUnsignedConstant(void) {
  ConstantValue* constValue = NULL;
  Object* obj;

  switch (lookAhead->tokenType) {
  case TK_NUMBER:
    eat(TK_NUMBER);
    constValue = makeIntConstant(currentToken->value);
    break;
  case TK_IDENT:
    eat(TK_IDENT);

    obj = checkDeclaredConstant(currentToken->string);
    constValue = duplicateConstantValue(obj->constAttrs->value);

    break;
  case TK_CHAR:
    eat(TK_CHAR);
    constValue = makeCharConstant(currentToken->string[0]);
    break;
  default:
    error(ERR_INVALID_CONSTANT, lookAhead->lineNo, lookAhead->colNo);
    break;
  }
  return constValue;
}

ConstantValue* compileConstant(void) {
  ConstantValue* constValue;

  switch (lookAhead->tokenType) {
  case SB_PLUS:
    eat(SB_PLUS);
    constValue = compileConstant2();
    break;
  case SB_MINUS:
    eat(SB_MINUS);
    constValue = compileConstant2();
    constValue->intValue = - constValue->intValue;
    break;
  case TK_CHAR:
    eat(TK_CHAR);
    constValue = makeCharConstant(currentToken->string[0]);
    break;
  default:
    constValue = compileConstant2();
    break;
  }
  return constValue;
}

ConstantValue* compileConstant2(void) {
  ConstantValue* constValue = NULL;
  Object* obj;

  switch (lookAhead->tokenType) {
  case TK_NUMBER:
    eat(TK_NUMBER);
    constValue = makeIntConstant(currentToken->value);
    break;
  case TK_IDENT:
    eat(TK_IDENT);
    obj = checkDeclaredConstant(currentToken->string);
    if (obj->constAttrs->value->type == TP_INT)
      constValue = duplicateConstantValue(obj->constAttrs->value);
    else
      error(ERR_UNDECLARED_INT_CONSTANT, currentToken->lineNo, currentToken->colNo);
    break;
  default:
    error(ERR_INVALID_CONSTANT, lookAhead->lineNo, lookAhead->colNo);
    break;
  }
  return constValue;
}

Type* compileType(void) {
  Type* type = NULL;
  Type* elementType;
  int arraySize;
  Object* obj;

  switch (lookAhead->tokenType) {
  case KW_INTEGER:
    eat(KW_INTEGER);
    type = makeIntType();
    break;
  case KW_CHAR:
    eat(KW_CHAR);
    type = makeCharType();
    break;
  case KW_ARRAY:
    eat(KW_ARRAY);
    eat(SB_LSEL);
    eat(TK_NUMBER);

    arraySize = currentToken->value;

    eat(SB_RSEL);
    eat(KW_OF);
    elementType = compileType();
    type = makeArrayType(arraySize, elementType);
    break;
  case TK_IDENT:
    eat(TK_IDENT);
    obj = checkDeclaredType(currentToken->string);
    type = duplicateType(obj->typeAttrs->actualType);
    break;
  default:
    error(ERR_INVALID_TYPE, lookAhead->lineNo, lookAhead->colNo);
    break;
  }
  return type;
}

Type* compileBasicType(void) {
  Type* type = NULL;

  switch (lookAhead->tokenType) {
  case KW_INTEGER:
    eat(KW_INTEGER);
    type = makeIntType();
    break;
  case KW_CHAR:
    eat(KW_CHAR);
    type = makeCharType();
    break;
  default:
    error(ERR_INVALID_BASICTYPE, lookAhead->lineNo, lookAhead->colNo);
    break;
  }
  return type;
}

void compileParams(void) {
  if (lookAhead->tokenType == SB_LPAR) {
    eat(SB_LPAR);
    compileParam();
    while (lookAhead->tokenType == SB_SEMICOLON) {
      eat(SB_SEMICOLON);
      compileParam();
    }
    eat(SB_RPAR);
  }
}

void compileParam(void) {
  Object* param;
  Type* type;
  enum ParamKind paramKind = PARAM_VALUE;

  if (lookAhead->tokenType == KW_VAR) {
    paramKind = PARAM_REFERENCE;
    eat(KW_VAR);
  }

  eat(TK_IDENT);
  checkFreshIdent(currentToken->string);
  param = createParameterObject(currentToken->string, paramKind);
  eat(SB_COLON);
  type = compileBasicType();
  param->paramAttrs->type = type;
  declareObject(param);
}

void compileStatements(void) {
  compileStatement();
  while (lookAhead->tokenType == SB_SEMICOLON) {
    eat(SB_SEMICOLON);
    compileStatement();
  }
}

void compileStatement(void) {
  switch (lookAhead->tokenType) {
  case TK_IDENT:
    compileAssignSt();
    break;
  case KW_CALL:
    compileCallSt();
    break;
  case KW_BEGIN:
    compileGroupSt();
    break;
  case KW_IF:
    compileIfSt();
    break;
  case KW_WHILE:
    compileWhileSt();
    break;
  case KW_FOR:
    compileForSt();
    break;
  case SB_SEMICOLON:
  case KW_END:
  case KW_ELSE:
    break;
  default:
    error(ERR_INVALID_STATEMENT, lookAhead->lineNo, lookAhead->colNo);
    break;
  }
}

Type* compileLValue(int* outSlot) {
  Object* var;
  Type* varType = NULL;
  int addrSlot;

  eat(TK_IDENT);
  var = checkDeclaredLValueIdent(currentToken->string);

  switch (var->kind) {
  case OBJ_VARIABLE:
    addrSlot = genLoadVarAddr(var);
    if (var->varAttrs->type->typeClass == TP_ARRAY) {
      varType = compileIndexes(var->varAttrs->type, addrSlot);
    } else {
      varType = var->varAttrs->type;
    }
    break;
  case OBJ_PARAMETER:
    if (var->paramAttrs->kind == PARAM_VALUE)
      addrSlot = genLoadParamAddr(var);
    else
      addrSlot = genLoadParamValue(var, 0);
    varType = var->paramAttrs->type;
    break;
  case OBJ_FUNCTION:
    addrSlot = genLoadReturnAddr(var);
    varType = var->funcAttrs->returnType;
    break;
  default:
    error(ERR_INVALID_LVALUE, currentToken->lineNo, currentToken->colNo);
    addrSlot = 0;
  }

  *outSlot = addrSlot;
  return varType;
}

void compileAssignSt(void) {
  Object* var;
  Type* varType = NULL;
  Type* expType;
  ExprInfo valInfo;
  int directOff;
  int addrSlot, valSlot;

  eat(TK_IDENT);
  var = checkDeclaredLValueIdent(currentToken->string);

  /* Đường nhanh (-O1/-O2): gán trực tiếp qua offset(fp), không nạp địa chỉ */
  if (tryGetDirectLocalOffset(var, &directOff)) {
    switch (var->kind) {
    case OBJ_VARIABLE:  varType = var->varAttrs->type; break;
    case OBJ_PARAMETER: varType = var->paramAttrs->type; break;
    case OBJ_FUNCTION:  varType = var->funcAttrs->returnType; break;
    default: break;
    }
    eat(SB_ASSIGN);
    expType = compileExpression(&valInfo);
    checkTypeEquality(varType, expType);
    if (optLevel >= 2 && valInfo.inA0) {
      genStoreA0Local(directOff);
    } else {
      valSlot = ensureInSlot(&valInfo);
      genStoreLocal(valSlot, directOff);
    }
    return;
  }

  /* Đường tổng quát: mảng, tham biến VAR, biến ở phạm vi cha (hoặc -O0) */
  switch (var->kind) {
  case OBJ_VARIABLE:
    addrSlot = genLoadVarAddr(var);
    if (var->varAttrs->type->typeClass == TP_ARRAY)
      varType = compileIndexes(var->varAttrs->type, addrSlot);
    else
      varType = var->varAttrs->type;
    break;
  case OBJ_PARAMETER:
    if (var->paramAttrs->kind == PARAM_VALUE)
      addrSlot = genLoadParamAddr(var);
    else
      addrSlot = genLoadParamValue(var, 0);
    varType = var->paramAttrs->type;
    break;
  case OBJ_FUNCTION:
    addrSlot = genLoadReturnAddr(var);
    varType = var->funcAttrs->returnType;
    break;
  default:
    error(ERR_INVALID_LVALUE, currentToken->lineNo, currentToken->colNo);
    addrSlot = 0;
  }

  eat(SB_ASSIGN);
  expType = compileExpression(&valInfo);
  checkTypeEquality(varType, expType);
  valSlot = ensureInSlot(&valInfo);
  genStoreThroughAddr(addrSlot, valSlot);
}

void compileCallSt(void) {
  Object* proc;
  ExprInfo singleArgInfo;
  int argCount;

  initExprInfo(&singleArgInfo, -1);

  eat(KW_CALL);
  eat(TK_IDENT);
  proc = checkDeclaredProcedure(currentToken->string);

  if (isPredefinedProcedure(proc)) {
    compileArguments(proc->procAttrs->paramList, proc->procAttrs->paramCount, &singleArgInfo);
    if (optLevel >= 2 && singleArgInfo.inA0) {
      genPredefinedProcCall(proc, -1, 1);
    } else {
      int argSlot = (singleArgInfo.slot >= 0 || singleArgInfo.inA0) ? ensureInSlot(&singleArgInfo) : -1;
      genPredefinedProcCall(proc, argSlot, 0);
    }
  } else {
    int savedTop = saveTempRegs();
    argCount = compileArguments(proc->procAttrs->paramList, proc->procAttrs->paramCount, &singleArgInfo);
    if (argCount == 1 && optLevel >= 1) {
      if (!singleArgInfo.inA0)
        genMoveSlotToArg(singleArgInfo.slot, 0);
    } else if (argCount >= 1) {
      if (argCount == 1) {
        genPushSlot(ensureInSlot(&singleArgInfo));
      }
      genPrepareArgs(argCount);
    }
    genCallSubprog(proc, 0, argCount);
    restoreTempRegs(savedTop);
  }
}

void compileGroupSt(void) {
  eat(KW_BEGIN);
  compileStatements();
  eat(KW_END);
}

void compileIfSt(void) {
  char elseLabel[64], endLabel[64];

  newLabel(elseLabel, "L_else");
  newLabel(endLabel, "L_endif");

  eat(KW_IF);
  compileCondition(elseLabel);
  eat(KW_THEN);

  compileStatement();
  if (lookAhead->tokenType == KW_ELSE) {
    genJump(endLabel);
    genLabel(elseLabel);
    eat(KW_ELSE);
    compileStatement();
    genLabel(endLabel);
  } else {
    genLabel(elseLabel);
  }
}

void compileWhileSt(void) {
  char startLabel[64], endLabel[64];

  newLabel(startLabel, "L_while");
  newLabel(endLabel, "L_endwhile");

  genLabel(startLabel);
  eat(KW_WHILE);
  compileCondition(endLabel);
  eat(KW_DO);
  compileStatement();
  genJump(startLabel);
  genLabel(endLabel);
}

void compileForSt(void) {
  Object* var;
  Type* varType = NULL;
  Type* type;
  ExprInfo valInfo, limInfo;
  int directOff;
  int addrSlot, valSlot, limSlot;
  char loopLabel[64], endLabel[64];

  newLabel(loopLabel, "L_for");
  newLabel(endLabel, "L_endfor");

  eat(KW_FOR);
  eat(TK_IDENT);
  var = checkDeclaredLValueIdent(currentToken->string);

  /* Đường nhanh (-O1/-O2): biến chạy là biến đơn / tham trị ở level 0 */
  if (tryGetDirectLocalOffset(var, &directOff)) {
    switch (var->kind) {
    case OBJ_VARIABLE:  varType = var->varAttrs->type; break;
    case OBJ_PARAMETER: varType = var->paramAttrs->type; break;
    case OBJ_FUNCTION:  varType = var->funcAttrs->returnType; break;
    default: break;
    }

    eat(SB_ASSIGN);
    type = compileExpression(&valInfo);
    checkTypeEquality(varType, type);
    if (optLevel >= 2 && valInfo.inA0) {
      genStoreA0Local(directOff);
    } else {
      genStoreLocal(ensureInSlot(&valInfo), directOff);
    }

    genLabel(loopLabel);
    valSlot = genLoadLocal(directOff);
    eat(KW_TO);
    type = compileExpression(&limInfo);
    checkTypeEquality(varType, type);
    if (optLevel >= 2 && limInfo.isConst && limInfo.constVal == 0) {
      truncateAsm(limInfo.asmPos);
      freeSlot();
      genBranchIfFalseZero(SB_LE, valSlot, endLabel);
    } else {
      limSlot = ensureInSlot(&limInfo);
      genBranchIfFalse(SB_LE, valSlot, limSlot, endLabel);
    }

    eat(KW_DO);
    compileStatement();

    valSlot = genLoadLocal(directOff);
    genAddConstInPlace(valSlot, 1);
    genStoreLocal(valSlot, directOff);
    genJump(loopLabel);
    genLabel(endLabel);
    return;
  }

  /* Đường tổng quát: lưu địa chỉ biến chạy trên stack để an toàn qua thân vòng lặp */
  switch (var->kind) {
  case OBJ_VARIABLE:
    addrSlot = genLoadVarAddr(var);
    if (var->varAttrs->type->typeClass == TP_ARRAY)
      varType = compileIndexes(var->varAttrs->type, addrSlot);
    else
      varType = var->varAttrs->type;
    break;
  case OBJ_PARAMETER:
    if (var->paramAttrs->kind == PARAM_VALUE)
      addrSlot = genLoadParamAddr(var);
    else
      addrSlot = genLoadParamValue(var, 0);
    varType = var->paramAttrs->type;
    break;
  case OBJ_FUNCTION:
    addrSlot = genLoadReturnAddr(var);
    varType = var->funcAttrs->returnType;
    break;
  default:
    error(ERR_INVALID_LVALUE, currentToken->lineNo, currentToken->colNo);
    addrSlot = 0;
  }

  genPushSlot(addrSlot);

  eat(SB_ASSIGN);
  type = compileExpression(&valInfo);
  checkTypeEquality(varType, type);
  genStoreToStackAddr(ensureInSlot(&valInfo));

  genLabel(loopLabel);
  valSlot = genLoadFromStackAddr();
  eat(KW_TO);
  type = compileExpression(&limInfo);
  checkTypeEquality(varType, type);
  if (optLevel >= 2 && limInfo.isConst && limInfo.constVal == 0) {
    truncateAsm(limInfo.asmPos);
    freeSlot();
    genBranchIfFalseZero(SB_LE, valSlot, endLabel);
  } else {
    limSlot = ensureInSlot(&limInfo);
    genBranchIfFalse(SB_LE, valSlot, limSlot, endLabel);
  }

  eat(KW_DO);
  compileStatement();

  valSlot = genLoadFromStackAddr();
  genAddConstInPlace(valSlot, 1);
  genStoreToStackAddr(valSlot);
  genJump(loopLabel);
  genLabel(endLabel);
  genPopWords(1);
}

Type* compileArgument(Object* param, ExprInfo* outInfo) {
  Type* type;

  if (param->paramAttrs->kind == PARAM_VALUE) {
    type = compileExpression(outInfo);
    checkTypeEquality(type, param->paramAttrs->type);
  } else {
    int slot;
    type = compileLValue(&slot);
    initExprInfo(outInfo, slot);
    checkTypeEquality(type, param->paramAttrs->type);
  }
  return type;
}

int compileArguments(ObjectNode* paramList, int paramCount, ExprInfo* singleArgInfo) {
  ObjectNode* node = paramList;
  int argCount = 0;
  ExprInfo argInfo;

  initExprInfo(singleArgInfo, -1);

  switch (lookAhead->tokenType) {
  case SB_LPAR:
    eat(SB_LPAR);
    if (node == NULL)
      error(ERR_PARAMETERS_ARGUMENTS_INCONSISTENCY, currentToken->lineNo, currentToken->colNo);

    compileArgument(node->object, &argInfo);
    if (paramCount == 1) {
      *singleArgInfo = argInfo;
    } else {
      genPushSlot(ensureInSlot(&argInfo));
    }
    argCount++;
    node = node->next;

    while (lookAhead->tokenType == SB_COMMA) {
      eat(SB_COMMA);
      if (node == NULL)
        error(ERR_PARAMETERS_ARGUMENTS_INCONSISTENCY, currentToken->lineNo, currentToken->colNo);
      compileArgument(node->object, &argInfo);
      genPushSlot(ensureInSlot(&argInfo));
      argCount++;
      node = node->next;
    }

    if (node != NULL)
      error(ERR_PARAMETERS_ARGUMENTS_INCONSISTENCY, currentToken->lineNo, currentToken->colNo);

    eat(SB_RPAR);
    break;
    // Check FOLLOW set
  case SB_TIMES:
  case SB_SLASH:
  case SB_PLUS:
  case SB_MINUS:
  case KW_TO:
  case KW_DO:
  case SB_RPAR:
  case SB_COMMA:
  case SB_EQ:
  case SB_NEQ:
  case SB_LE:
  case SB_LT:
  case SB_GE:
  case SB_GT:
  case SB_RSEL:
  case SB_SEMICOLON:
  case KW_END:
  case KW_ELSE:
  case KW_THEN:
    break;
  default:
    error(ERR_INVALID_ARGUMENTS, lookAhead->lineNo, lookAhead->colNo);
  }

  return argCount;
}

void compileCondition(const char* falseLabel) {
  Type* type1;
  Type* type2;
  TokenType op;
  ExprInfo leftInfo, rightInfo;
  int leftSlot, rightSlot;

  type1 = compileExpression(&leftInfo);
  checkBasicType(type1);
  leftSlot = ensureInSlot(&leftInfo);

  op = lookAhead->tokenType;
  switch (op) {
  case SB_EQ:  eat(SB_EQ);  break;
  case SB_NEQ: eat(SB_NEQ); break;
  case SB_LE:  eat(SB_LE);  break;
  case SB_LT:  eat(SB_LT);  break;
  case SB_GE:  eat(SB_GE);  break;
  case SB_GT:  eat(SB_GT);  break;
  default:
    error(ERR_INVALID_COMPARATOR, lookAhead->lineNo, lookAhead->colNo);
  }

  type2 = compileExpression(&rightInfo);
  checkTypeEquality(type1, type2);

  /* -O2: so sánh với hằng 0 dùng thẳng thanh ghi zero (bỏ lệnh li) */
  if (optLevel >= 2 && rightInfo.isConst && rightInfo.constVal == 0) {
    truncateAsm(rightInfo.asmPos);
    freeSlot();
    genBranchIfFalseZero(op, leftSlot, falseLabel);
  } else {
    rightSlot = ensureInSlot(&rightInfo);
    genBranchIfFalse(op, leftSlot, rightSlot, falseLabel);
  }
}

Type* compileExpression(ExprInfo* outInfo) {
  Type* type;

  switch (lookAhead->tokenType) {
  case SB_PLUS:
    eat(SB_PLUS);
    type = compileExpression2(outInfo);
    checkIntType(type);
    break;
  case SB_MINUS:
    eat(SB_MINUS);
    type = compileExpression2(outInfo);
    checkIntType(type);
    {
      int slot = ensureInSlot(outInfo);
      genNeg(slot);
      outInfo->isConst = 0;
    }
    break;
  default:
    type = compileExpression2(outInfo);
  }
  return type;
}

Type* compileExpression2(ExprInfo* outInfo) {
  Type* type;

  type = compileTerm(outInfo);
  type = compileExpression3(type, outInfo);

  return type;
}

Type* compileExpression3(Type* argType1, ExprInfo* leftInfo) {
  Type* argType2;
  Type* resultType = NULL;
  ExprInfo rightInfo;
  int leftSlot, rightSlot;

  switch (lookAhead->tokenType) {
  case SB_PLUS:
    eat(SB_PLUS);
    checkIntType(argType1);
    leftSlot = ensureInSlot(leftInfo);
    argType2 = compileTerm(&rightInfo);
    checkIntType(argType2);
    /* -O2: gộp + const (12-bit) thành 1 lệnh addi thay vì li + add */
    if (optLevel >= 2 && rightInfo.isConst && isImm12Public(rightInfo.constVal)) {
      truncateAsm(rightInfo.asmPos);
      freeSlot();
      genAddConstInPlace(leftSlot, rightInfo.constVal);
    } else {
      rightSlot = ensureInSlot(&rightInfo);
      genBinOp(SB_PLUS, leftSlot, rightSlot);
    }
    leftInfo->isConst = 0;
    resultType = compileExpression3(argType1, leftInfo);
    break;
  case SB_MINUS:
    eat(SB_MINUS);
    checkIntType(argType1);
    leftSlot = ensureInSlot(leftInfo);
    argType2 = compileTerm(&rightInfo);
    checkIntType(argType2);
    /* -O2: gộp - const (12-bit) thành 1 lệnh addi âm thay vì li + sub */
    if (optLevel >= 2 && rightInfo.isConst && isImm12Public(-rightInfo.constVal)) {
      truncateAsm(rightInfo.asmPos);
      freeSlot();
      genAddConstInPlace(leftSlot, -rightInfo.constVal);
    } else {
      rightSlot = ensureInSlot(&rightInfo);
      genBinOp(SB_MINUS, leftSlot, rightSlot);
    }
    leftInfo->isConst = 0;
    resultType = compileExpression3(argType1, leftInfo);
    break;
    // check the FOLLOW set
  case KW_TO:
  case KW_DO:
  case SB_RPAR:
  case SB_COMMA:
  case SB_EQ:
  case SB_NEQ:
  case SB_LE:
  case SB_LT:
  case SB_GE:
  case SB_GT:
  case SB_RSEL:
  case SB_SEMICOLON:
  case KW_END:
  case KW_ELSE:
  case KW_THEN:
    resultType = argType1;
    break;
  default:
    error(ERR_INVALID_EXPRESSION, lookAhead->lineNo, lookAhead->colNo);
  }
  return resultType;
}

Type* compileTerm(ExprInfo* outInfo) {
  Type* type;

  type = compileFactor(outInfo);
  type = compileTerm2(type, outInfo);

  return type;
}

Type* compileTerm2(Type* argType1, ExprInfo* leftInfo) {
  Type* argType2;
  Type* resultType = NULL;
  ExprInfo rightInfo;
  int leftSlot, rightSlot;

  switch (lookAhead->tokenType) {
  case SB_TIMES:
    eat(SB_TIMES);
    checkIntType(argType1);
    leftSlot = ensureInSlot(leftInfo);
    argType2 = compileFactor(&rightInfo);
    checkIntType(argType2);
    rightSlot = ensureInSlot(&rightInfo);
    genBinOp(SB_TIMES, leftSlot, rightSlot);
    leftInfo->isConst = 0;
    resultType = compileTerm2(argType1, leftInfo);
    break;
  case SB_SLASH:
    eat(SB_SLASH);
    checkIntType(argType1);
    leftSlot = ensureInSlot(leftInfo);
    argType2 = compileFactor(&rightInfo);
    checkIntType(argType2);
    rightSlot = ensureInSlot(&rightInfo);
    genBinOp(SB_SLASH, leftSlot, rightSlot);
    leftInfo->isConst = 0;
    resultType = compileTerm2(argType1, leftInfo);
    break;
    // check the FOLLOW set
  case SB_PLUS:
  case SB_MINUS:
  case KW_TO:
  case KW_DO:
  case SB_RPAR:
  case SB_COMMA:
  case SB_EQ:
  case SB_NEQ:
  case SB_LE:
  case SB_LT:
  case SB_GE:
  case SB_GT:
  case SB_RSEL:
  case SB_SEMICOLON:
  case KW_END:
  case KW_ELSE:
  case KW_THEN:
    resultType = argType1;
    break;
  default:
    error(ERR_INVALID_TERM, lookAhead->lineNo, lookAhead->colNo);
  }
  return resultType;
}

Type* compileFactor(ExprInfo* outInfo) {
  Type* type = NULL;
  Object* obj;
  size_t pos;
  int slot;

  initExprInfo(outInfo, 0);

  switch (lookAhead->tokenType) {
  case TK_NUMBER:
    eat(TK_NUMBER);
    type = intType;
    pos = getAsmPos();
    slot = genLoadConst(currentToken->value);
    outInfo->slot = slot;
    outInfo->isConst = 1;
    outInfo->constVal = currentToken->value;
    outInfo->asmPos = pos;
    break;
  case TK_CHAR:
    eat(TK_CHAR);
    type = charType;
    pos = getAsmPos();
    slot = genLoadConst((unsigned char)currentToken->value);
    outInfo->slot = slot;
    outInfo->isConst = 1;
    outInfo->constVal = (unsigned char)currentToken->value;
    outInfo->asmPos = pos;
    break;
  case TK_IDENT:
    eat(TK_IDENT);
    obj = checkDeclaredIdent(currentToken->string);

    switch (obj->kind) {
    case OBJ_CONSTANT:
      switch (obj->constAttrs->value->type) {
      case TP_INT:
        type = intType;
        pos = getAsmPos();
        slot = genLoadConst(obj->constAttrs->value->intValue);
        outInfo->slot = slot;
        outInfo->isConst = 1;
        outInfo->constVal = obj->constAttrs->value->intValue;
        outInfo->asmPos = pos;
        break;
      case TP_CHAR:
        type = charType;
        pos = getAsmPos();
        slot = genLoadConst((unsigned char)obj->constAttrs->value->charValue);
        outInfo->slot = slot;
        outInfo->isConst = 1;
        outInfo->constVal = (unsigned char)obj->constAttrs->value->charValue;
        outInfo->asmPos = pos;
        break;
      default:
        break;
      }
      break;
    case OBJ_VARIABLE:
      if (obj->varAttrs->type->typeClass == TP_ARRAY) {
        slot = genLoadVarAddr(obj);
        type = compileIndexes(obj->varAttrs->type, slot);
        genDerefInPlace(slot);
      } else {
        type = obj->varAttrs->type;
        slot = genLoadVarValue(obj);
      }
      outInfo->slot = slot;
      break;
    case OBJ_PARAMETER:
      type = obj->paramAttrs->type;
      slot = genLoadParamValue(obj, obj->paramAttrs->kind == PARAM_REFERENCE);
      outInfo->slot = slot;
      break;
    case OBJ_FUNCTION:
      if (isPredefinedFunction(obj)) {
        ExprInfo dummy;
        compileArguments(obj->funcAttrs->paramList, obj->funcAttrs->paramCount, &dummy);
        if (optLevel >= 2) {
          genPredefinedFuncCallRaw(obj);
          outInfo->slot = -1;
          outInfo->inA0 = 1;
        } else {
          outInfo->slot = genPredefinedFuncCall(obj);
        }
      } else {
        ExprInfo singleArgInfo;
        int savedTop = saveTempRegs();
        int argCount = compileArguments(obj->funcAttrs->paramList, obj->funcAttrs->paramCount, &singleArgInfo);
        if (argCount == 1 && optLevel >= 1) {
          if (!singleArgInfo.inA0)
            genMoveSlotToArg(singleArgInfo.slot, 0);
        } else if (argCount >= 1) {
          if (argCount == 1) {
            genPushSlot(ensureInSlot(&singleArgInfo));
          }
          genPrepareArgs(argCount);
        }
        genCallSubprog(obj, 1, argCount);
        restoreTempRegs(savedTop);
        if (optLevel >= 2) {
          outInfo->slot = -1;
          outInfo->inA0 = 1;
        } else {
          outInfo->slot = genGetReturnValue();
        }
      }
      type = obj->funcAttrs->returnType;
      break;
    default:
      error(ERR_INVALID_FACTOR, currentToken->lineNo, currentToken->colNo);
      break;
    }
    break;
  case SB_LPAR:
    eat(SB_LPAR);
    type = compileExpression(outInfo);
    eat(SB_RPAR);
    break;
  default:
    error(ERR_INVALID_FACTOR, lookAhead->lineNo, lookAhead->colNo);
  }

  return type;
}

Type* compileIndexes(Type* arrayType, int addrSlot) {
  Type* type;
  ExprInfo idxInfo;

  while (lookAhead->tokenType == SB_LSEL) {
    eat(SB_LSEL);
    type = compileExpression(&idxInfo);
    checkIntType(type);
    checkArrayType(arrayType);

    genArrayIndexStep(addrSlot, ensureInSlot(&idxInfo), sizeOfType(arrayType->elementType));

    arrayType = arrayType->elementType;
    eat(SB_RSEL);
  }
  checkBasicType(arrayType);
  return arrayType;
}

int compile(char *fileName) {
  if (openInputStream(fileName) == IO_ERROR)
    return IO_ERROR;

  currentToken = NULL;
  lookAhead = getValidToken();

  initSymTab();

  compileProgram();

  cleanSymTab();
  free(currentToken);
  free(lookAhead);
  closeInputStream();
  return IO_SUCCESS;
}
