/*
 * KPL Compiler - Direct RISC-V (RV32IM) Code Generator
 *
 * Nguyên lý thiết kế:
 *  - Sinh trực tiếp hợp ngữ văn bản (.s) chạy trên RARS (RV32IM).
 *  - Sử dụng 5 thanh ghi tạm t0..t4 cho tính toán biểu thức (allocSlot/freeSlot).
 *    Nếu biểu thức lồng sâu hơn 5 mức, slot thứ 6 trở đi tự động spill xuống stack.
 *  - Dành riêng t5 và t6 làm thanh ghi nháp (scratch):
 *      + t6: truyền Static Link khi gọi hàm, nạp hằng số lớn ngoài [-2048, 2047].
 *      + t5: thanh ghi nháp khi nạp/tính với slot bị spill.
 *  - Bảo toàn thanh ghi tạm theo chuẩn Caller-Save khi có lời gọi hàm trong biểu thức.
 */

#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include "reader.h"
#include "codegen.h"

#define INITIAL_BUF_CAP 16384
#define MAX_SUBPROGS    256
#define MAX_LABEL_LEN   64

extern SymTab* symtab;
extern Object* readiFunction;
extern Object* readcFunction;
extern Object* writeiProcedure;
extern Object* writecProcedure;
extern Object* writelnProcedure;
extern int optLevel;

/* Kho 5 thanh ghi tạm cho biểu thức; t5 & t6 dành riêng làm thanh ghi nháp */
static const char* TEMP_REGS[NUM_TEMP_REGS] = {"t0", "t1", "t2", "t3", "t4"};
static int regTop = 0;

/* Bộ đệm văn bản chứa toàn bộ hợp ngữ RISC-V sinh ra */
static char* asmBuf = NULL;
static size_t asmLen = 0;
static size_t asmCap = 0;

/* Bộ đếm tạo nhãn duy nhất */
static int labelCounter = 0;
static char subprogLabels[MAX_SUBPROGS][MAX_LABEL_LEN];
static int subprogCount = 0;

/******************* Bộ đệm văn bản hợp ngữ ******************************/

static void emit(const char* fmt, ...) {
  va_list args, argsCopy;
  int needed;

  if (asmBuf == NULL) return;

  va_start(args, fmt);
  va_copy(argsCopy, args);
  needed = vsnprintf(NULL, 0, fmt, args);
  va_end(args);

  if (needed < 0) {
    va_end(argsCopy);
    return;
  }

  while (asmLen + (size_t)needed + 1 > asmCap) {
    asmCap *= 2;
    asmBuf = (char*) realloc(asmBuf, asmCap);
  }

  vsnprintf(asmBuf + asmLen, (size_t)needed + 1, fmt, argsCopy);
  va_end(argsCopy);
  asmLen += (size_t)needed;
}

void initCodeBuffer(void) {
  asmCap = INITIAL_BUF_CAP;
  asmLen = 0;
  asmBuf = (char*) malloc(asmCap);
  asmBuf[0] = '\0';
  regTop = 0;
  labelCounter = 0;
  subprogCount = 0;
}

void printCodeBuffer(void) {
  if (asmBuf != NULL)
    printf("%s", asmBuf);
}

void cleanCodeBuffer(void) {
  free(asmBuf);
  asmBuf = NULL;
  asmLen = 0;
  asmCap = 0;
}

int serialize(char* fileName) {
  FILE* f = fopen(fileName, "w");
  if (f == NULL) return IO_ERROR;
  if (asmBuf != NULL)
    fputs(asmBuf, f);
  fclose(f);
  return IO_SUCCESS;
}

size_t getAsmPos(void) {
  return asmLen;
}

void truncateAsm(size_t pos) {
  if (asmBuf != NULL && pos <= asmLen) {
    asmLen = pos;
    asmBuf[asmLen] = '\0';
  }
}

void initExprInfo(ExprInfo* e, int slot) {
  e->slot = slot;
  e->isConst = 0;
  e->constVal = 0;
  e->inA0 = 0;
  e->asmPos = asmLen;
}

int ensureInSlot(ExprInfo* e) {
  if (e->inA0) {
    e->slot = genGetReturnValue();
    e->inA0 = 0;
  }
  return e->slot;
}

int isImm12Public(int imm) {
  return (imm >= -2048 && imm <= 2047);
}

/******************* Tiện ích tính offset & hằng số lớn ******************/

int localOffsetToBytes(int localOffset) {
  return -4 * (localOffset + 1);
}

int computeNestedLevel(Scope* scope) {
  int level = 0;
  Scope* tmp = symtab->currentScope;
  while (tmp != scope) {
    tmp = tmp->outer;
    level++;
  }
  return level;
}

static int alignFrameBytes(int frameSizeWords) {
  int bytes = frameSizeWords * 4;
  /* Căn chỉnh kích thước stack frame theo bội của 16 byte (chuẩn psABI) */
  return (bytes + 15) & ~15;
}

static int isImm12(int imm) {
  return (imm >= -2048 && imm <= 2047);
}

/* dst = src + imm (tự động xử lý nếu imm vượt giới hạn 12-bit của addi) */
static void emitAddImm(const char* dst, const char* src, int imm) {
  if (imm == 0) {
    if (strcmp(dst, src) != 0)
      emit("    mv %s, %s\n", dst, src);
  } else if (isImm12(imm)) {
    emit("    addi %s, %s, %d\n", dst, src, imm);
  } else {
    emit("    li t6, %d\n", imm);
    emit("    add %s, %s, t6\n", dst, src);
  }
}

/* dst = mem[base + byteOffset] (xử lý an toàn cả khi |byteOffset| > 2047) */
static void emitLoadWord(const char* dst, const char* base, int byteOffset) {
  if (isImm12(byteOffset)) {
    emit("    lw %s, %d(%s)\n", dst, byteOffset, base);
  } else {
    emit("    li t6, %d\n", byteOffset);
    emit("    add t6, %s, t6\n", base);
    emit("    lw %s, 0(t6)\n", dst);
  }
}

/* mem[base + byteOffset] = src (src không được là t6 khi |byteOffset| > 2047) */
static void emitStoreWord(const char* src, const char* base, int byteOffset) {
  if (isImm12(byteOffset)) {
    emit("    sw %s, %d(%s)\n", src, byteOffset, base);
  } else {
    emit("    li t6, %d\n", byteOffset);
    emit("    add t6, %s, t6\n", base);
    emit("    sw %s, 0(t6)\n", src);
  }
}

/* Tính con trỏ frame của phạm vi cách `level` bước Static Link vào dstReg */
static void emitFollowStaticLink(int level, const char* dstReg) {
  int i;
  if (level == 0) {
    if (strcmp(dstReg, "fp") != 0)
      emit("    mv %s, fp\n", dstReg);
    return;
  }
  emit("    lw %s, %d(fp)\n", dstReg, SL_BYTE_OFFSET);
  for (i = 1; i < level; i++) {
    emit("    lw %s, %d(%s)\n", dstReg, SL_BYTE_OFFSET, dstReg);
  }
}

/******************* Quản lý nhãn (labels) *******************************/

void newLabel(char* buf, const char* prefix) {
  sprintf(buf, "%s_%d", prefix, labelCounter++);
}

int registerSubprogLabel(const char* prefix, const char* name) {
  int id = subprogCount++;
  /* Luôn gắn tiền tố và số thứ tự để không bao giờ trùng tên lệnh RISC-V */
  snprintf(subprogLabels[id], MAX_LABEL_LEN, "kpl_%s_%s_%d", prefix, name, id);
  return id;
}

const char* getSubprogLabel(int id) {
  return subprogLabels[id];
}

void genLabel(const char* label) {
  emit("%s:\n", label);
}

void genComment(const char* comment) {
  emit("    # %s\n", comment);
}

/******************* Cấp phát thanh ghi tạm (t0..t4 + spill) *************/

int allocSlot(void) {
  int slot = regTop++;
  if (slot >= NUM_TEMP_REGS) {
    emit("    addi sp, sp, -4\n");
  }
  return slot;
}

void freeSlot(void) {
  int slot = --regTop;
  if (slot >= NUM_TEMP_REGS) {
    emit("    addi sp, sp, 4\n");
  }
}

void resetTempRegs(void) {
  regTop = 0;
}

int getRegTop(void) {
  return regTop;
}

/* Trả về tên thanh ghi đích khi ghi vào slot (dùng t5 nếu slot đã bị spill) */
static const char* writeReg(int slot) {
  return (slot < NUM_TEMP_REGS) ? TEMP_REGS[slot] : "t5";
}

/* Hoàn tất ghi: nếu slot bị spill thì cất giá trị từ t5 xuống đỉnh stack */
static void commitWrite(int slot) {
  if (slot >= NUM_TEMP_REGS) {
    emit("    sw t5, 0(sp)\n");
  }
}

/* Đọc giá trị slot vào scratch nếu bị spill, còn không trả về thẳng t0..t4 */
static const char* readReg(int slot, const char* scratch) {
  if (slot < NUM_TEMP_REGS)
    return TEMP_REGS[slot];
  emit("    lw %s, 0(sp)\n", scratch);
  return scratch;
}

/* Caller-save các thanh ghi tạm đang sống trước khi gọi hàm con */
int saveTempRegs(void) {
  int savedTop = regTop;
  int regsToSave = (savedTop < NUM_TEMP_REGS) ? savedTop : NUM_TEMP_REGS;
  int i;

  if (regsToSave > 0) {
    emit("    addi sp, sp, %d\n", -4 * regsToSave);
    for (i = 0; i < regsToSave; i++) {
      emit("    sw %s, %d(sp)\n", TEMP_REGS[i], 4 * i);
    }
  }
  regTop = 0;
  return savedTop;
}

void restoreTempRegs(int savedTop) {
  int regsToSave = (savedTop < NUM_TEMP_REGS) ? savedTop : NUM_TEMP_REGS;
  int i;

  if (regsToSave > 0) {
    for (i = 0; i < regsToSave; i++) {
      emit("    lw %s, %d(sp)\n", TEMP_REGS[i], 4 * i);
    }
    emit("    addi sp, sp, %d\n", 4 * regsToSave);
  }
  regTop = savedTop;
}

/******************* Khung chương trình & Hàm/Thủ tục ********************/

void genFileHeader(void) {
  emit(".text\n");
  emit(".globl main\n");
  emit("main:\n");
}

void genJump(const char* label) {
  emit("    j %s\n", label);
}

void genMainPrologue(int frameSize) {
  int frameBytes = alignFrameBytes(frameSize);
  /* RARS khởi tạo sp sẵn nhưng fp = 0, nên phải đặt fp = sp tại đầu main */
  emit("    mv fp, sp\n");
  emitAddImm("sp", "sp", -frameBytes);
}

void genMainExit(void) {
  emit("    li a7, 10\n");
  emit("    ecall\n");
}

void genSubprogPrologue(int frameSize, int paramCount, int isFunction) {
  int frameBytes = alignFrameBytes(frameSize);
  int i;

  /* 1. Cất ra, fp cũ (Dynamic Link), Static Link (t6) trước khi đổi fp/sp */
  emit("    sw ra, %d(sp)\n", RA_BYTE_OFFSET);
  emit("    sw fp, %d(sp)\n", DL_BYTE_OFFSET);
  emit("    sw t6, %d(sp)\n", SL_BYTE_OFFSET);

  /* 2. Thiết lập khung mới và cấp phát đủ chỗ cho tham số + biến cục bộ */
  emit("    mv fp, sp\n");
  emitAddImm("sp", "sp", -frameBytes);

  /* 3. Khởi tạo ô Return Value bằng 0 cho Function (giúp example4 xác định) */
  if (isFunction) {
    emit("    sw zero, %d(fp)\n", RV_BYTE_OFFSET);
  }

  /* 4. Cất tham số từ a0..a7 (và stack nếu > 8) vào đúng localOffset trong frame */
  for (i = 0; i < paramCount; i++) {
    int byteOff = localOffsetToBytes(RESERVED_WORDS + i);
    if (i < 8) {
      char areg[4];
      sprintf(areg, "a%d", i);
      emitStoreWord(areg, "fp", byteOff);
    } else {
      /* Đối số thứ 9 trở đi nằm tại 0(fp), 4(fp), ... */
      emitLoadWord("t5", "fp", 4 * (i - 8));
      emitStoreWord("t5", "fp", byteOff);
    }
  }
}

void genSubprogEpilogue(int isFunction) {
  if (isFunction) {
    /* Nạp Return Value vào a0 đúng chuẩn psABI */
    emit("    lw a0, %d(fp)\n", RV_BYTE_OFFSET);
  }
  /* Khôi phục sp, ra trước; khôi phục fp cũ SAU CÙNG */
  emit("    mv sp, fp\n");
  emit("    lw ra, %d(fp)\n", RA_BYTE_OFFSET);
  emit("    lw fp, %d(fp)\n", DL_BYTE_OFFSET);
  emit("    ret\n");
}

/******************* Nạp hằng số, biến, tham số **************************/

int genLoadConst(int value) {
  int slot = allocSlot();
  const char* dst = writeReg(slot);
  emit("    li %s, %d\n", dst, value);
  commitWrite(slot);
  return slot;
}

static void emitLoadFrameAddr(int level, int byteOffset, const char* dst) {
  if (level == 0) {
    emitAddImm(dst, "fp", byteOffset);
  } else {
    emitFollowStaticLink(level, dst);
    emitAddImm(dst, dst, byteOffset);
  }
}

int genLoadVarAddr(Object* var) {
  int level = computeNestedLevel(VARIABLE_SCOPE(var));
  int byteOff = localOffsetToBytes(VARIABLE_OFFSET(var));
  int slot = allocSlot();
  const char* dst = writeReg(slot);
  emitLoadFrameAddr(level, byteOff, dst);
  commitWrite(slot);
  return slot;
}

int genLoadVarValue(Object* var) {
  int level = computeNestedLevel(VARIABLE_SCOPE(var));
  int byteOff = localOffsetToBytes(VARIABLE_OFFSET(var));
  int slot = allocSlot();
  const char* dst = writeReg(slot);

  if (level == 0) {
    emitLoadWord(dst, "fp", byteOff);
  } else {
    emitFollowStaticLink(level, dst);
    emitLoadWord(dst, dst, byteOff);
  }
  commitWrite(slot);
  return slot;
}

int genLoadParamAddr(Object* param) {
  int level = computeNestedLevel(PARAMETER_SCOPE(param));
  int byteOff = localOffsetToBytes(PARAMETER_OFFSET(param));
  int slot = allocSlot();
  const char* dst = writeReg(slot);
  emitLoadFrameAddr(level, byteOff, dst);
  commitWrite(slot);
  return slot;
}

int genLoadParamValue(Object* param, int derefRef) {
  int level = computeNestedLevel(PARAMETER_SCOPE(param));
  int byteOff = localOffsetToBytes(PARAMETER_OFFSET(param));
  int slot = allocSlot();
  const char* dst = writeReg(slot);

  if (level == 0) {
    emitLoadWord(dst, "fp", byteOff);
  } else {
    emitFollowStaticLink(level, dst);
    emitLoadWord(dst, dst, byteOff);
  }
  if (derefRef) {
    emit("    lw %s, 0(%s)\n", dst, dst);
  }
  commitWrite(slot);
  return slot;
}

int genLoadReturnAddr(Object* func) {
  int level = computeNestedLevel(FUNCTION_SCOPE(func));
  int slot = allocSlot();
  const char* dst = writeReg(slot);
  emitLoadFrameAddr(level, RV_BYTE_OFFSET, dst);
  commitWrite(slot);
  return slot;
}

void genStoreLocal(int valSlot, int byteOffset) {
  const char* src = readReg(valSlot, "t5");
  emitStoreWord(src, "fp", byteOffset);
  freeSlot();
}

int genLoadLocal(int byteOffset) {
  int slot = allocSlot();
  const char* dst = writeReg(slot);
  emitLoadWord(dst, "fp", byteOffset);
  commitWrite(slot);
  return slot;
}

void genDerefInPlace(int addrSlot) {
  if (addrSlot < NUM_TEMP_REGS) {
    const char* r = TEMP_REGS[addrSlot];
    emit("    lw %s, 0(%s)\n", r, r);
  } else {
    emit("    lw t5, 0(sp)\n");
    emit("    lw t5, 0(t5)\n");
    emit("    sw t5, 0(sp)\n");
  }
}

void genStoreThroughAddr(int addrSlot, int valSlot) {
  /* right = valSlot (đỉnh), left = addrSlot (ngay dưới) */
  if (addrSlot < NUM_TEMP_REGS && valSlot < NUM_TEMP_REGS) {
    emit("    sw %s, 0(%s)\n", TEMP_REGS[valSlot], TEMP_REGS[addrSlot]);
    freeSlot();
    freeSlot();
  } else if (addrSlot < NUM_TEMP_REGS && valSlot >= NUM_TEMP_REGS) {
    emit("    lw t6, 0(sp)\n");
    emit("    sw t6, 0(%s)\n", TEMP_REGS[addrSlot]);
    freeSlot();
    freeSlot();
  } else {
    emit("    lw t6, 0(sp)\n");
    emit("    lw t5, 4(sp)\n");
    emit("    sw t6, 0(t5)\n");
    freeSlot();
    freeSlot();
  }
}

/******************* Tiện ích lưu địa chỉ cho vòng FOR tổng quát *********/

void genPushSlot(int slot) {
  const char* r = readReg(slot, "t5");
  emit("    addi sp, sp, -4\n");
  emit("    sw %s, 0(sp)\n", r);
  freeSlot();
}

int genLoadFromStackAddr(void) {
  /* Lấy địa chỉ đang nằm trên đỉnh stack (không pop) rồi đọc giá trị tại đó */
  int slot = allocSlot();
  const char* dst = writeReg(slot);
  int offsetFromSp = (slot >= NUM_TEMP_REGS) ? 4 * (slot - NUM_TEMP_REGS + 1) : 0;
  emitLoadWord(dst, "sp", offsetFromSp);
  emit("    lw %s, 0(%s)\n", dst, dst);
  commitWrite(slot);
  return slot;
}

void genStoreToStackAddr(int valSlot) {
  const char* val = readReg(valSlot, "t5");
  int offsetFromSp = (valSlot >= NUM_TEMP_REGS) ? 4 * (valSlot - NUM_TEMP_REGS + 1) : 0;
  emitLoadWord("t6", "sp", offsetFromSp);
  emit("    sw %s, 0(t6)\n", val);
  freeSlot();
}

void genPopWords(int count) {
  if (count > 0)
    emitAddImm("sp", "sp", 4 * count);
}

/******************* Tính địa chỉ phần tử mảng ***************************/

void genArrayIndexStep(int addrSlot, int idxSlot, int elemWords) {
  int elemBytes = elemWords * 4;
  int shift = -1;
  int tmp = elemBytes;

  /* Kiểm tra elemBytes có phải lũy thừa của 2 để tối ưu bằng slli (từ -O1) */
  if (optLevel >= 1 && tmp > 0 && (tmp & (tmp - 1)) == 0) {
    shift = 0;
    while (tmp > 1) {
      tmp >>= 1;
      shift++;
    }
  }

  /* Mảng trong frame mọc theo chiều GIẢM -> addr = addr - idx * elemBytes */
  if (addrSlot < NUM_TEMP_REGS && idxSlot < NUM_TEMP_REGS) {
    const char* rAddr = TEMP_REGS[addrSlot];
    const char* rIdx = TEMP_REGS[idxSlot];
    if (shift > 0) {
      emit("    slli %s, %s, %d\n", rIdx, rIdx, shift);
    } else if (elemBytes != 1) {
      emit("    li t6, %d\n", elemBytes);
      emit("    mul %s, %s, t6\n", rIdx, rIdx);
    }
    emit("    sub %s, %s, %s\n", rAddr, rAddr, rIdx);
    freeSlot();
  } else if (addrSlot < NUM_TEMP_REGS && idxSlot >= NUM_TEMP_REGS) {
    const char* rAddr = TEMP_REGS[addrSlot];
    emit("    lw t5, 0(sp)\n");
    if (shift > 0) {
      emit("    slli t5, t5, %d\n", shift);
    } else if (elemBytes != 1) {
      emit("    li t6, %d\n", elemBytes);
      emit("    mul t5, t5, t6\n");
    }
    emit("    sub %s, %s, t5\n", rAddr, rAddr);
    freeSlot();
  } else {
    emit("    lw t5, 0(sp)\n");
    if (shift > 0) {
      emit("    slli t5, t5, %d\n", shift);
    } else if (elemBytes != 1) {
      emit("    li t6, %d\n", elemBytes);
      emit("    mul t5, t5, t6\n");
    }
    emit("    lw t6, 4(sp)\n");
    emit("    sub t6, t6, t5\n");
    emit("    sw t6, 4(sp)\n");
    freeSlot();
  }
}

/******************* Phép toán số học ************************************/

void genNeg(int slot) {
  if (slot < NUM_TEMP_REGS) {
    const char* r = TEMP_REGS[slot];
    emit("    neg %s, %s\n", r, r);
  } else {
    emit("    lw t5, 0(sp)\n");
    emit("    neg t5, t5\n");
    emit("    sw t5, 0(sp)\n");
  }
}

static const char* binOpMnemonic(TokenType op) {
  switch (op) {
  case SB_PLUS:  return "add";
  case SB_MINUS: return "sub";
  case SB_TIMES: return "mul";
  case SB_SLASH: return "div";
  default:       return "add";
  }
}

void genBinOp(TokenType op, int leftSlot, int rightSlot) {
  const char* mn = binOpMnemonic(op);

  /* Trường hợp chính (99.9% biểu thức): cả 2 nằm trên thanh ghi t0..t4 */
  if (leftSlot < NUM_TEMP_REGS && rightSlot < NUM_TEMP_REGS) {
    const char* rl = TEMP_REGS[leftSlot];
    const char* rr = TEMP_REGS[rightSlot];
    emit("    %s %s, %s, %s\n", mn, rl, rl, rr);
    freeSlot();
  } else if (leftSlot < NUM_TEMP_REGS && rightSlot >= NUM_TEMP_REGS) {
    const char* rl = TEMP_REGS[leftSlot];
    emit("    lw t6, 0(sp)\n");
    emit("    %s %s, %s, t6\n", mn, rl, rl);
    freeSlot();
  } else {
    emit("    lw t6, 0(sp)\n");
    emit("    lw t5, 4(sp)\n");
    emit("    %s t5, t5, t6\n", mn);
    emit("    sw t5, 4(sp)\n");
    freeSlot();
  }
}

void genAddConstInPlace(int slot, int imm) {
  if (slot < NUM_TEMP_REGS) {
    emitAddImm(TEMP_REGS[slot], TEMP_REGS[slot], imm);
  } else {
    emit("    lw t5, 0(sp)\n");
    emitAddImm("t5", "t5", imm);
    emit("    sw t5, 0(sp)\n");
  }
}

/******************* So sánh & rẽ nhánh trực tiếp ************************/

static const char* invertedBranchMnemonic(TokenType cmpOp) {
  switch (cmpOp) {
  case SB_EQ:  return "bne";  /* sai khi != */
  case SB_NEQ: return "beq";  /* sai khi =  */
  case SB_LT:  return "bge";  /* sai khi >= */
  case SB_LE:  return "bgt";  /* sai khi >  */
  case SB_GT:  return "ble";  /* sai khi <= */
  case SB_GE:  return "blt";  /* sai khi <  */
  default:     return "bne";
  }
}

void genBranchIfFalse(TokenType cmpOp, int leftSlot, int rightSlot, const char* falseLabel) {
  const char* br = invertedBranchMnemonic(cmpOp);

  if (leftSlot < NUM_TEMP_REGS && rightSlot < NUM_TEMP_REGS) {
    emit("    %s %s, %s, %s\n", br, TEMP_REGS[leftSlot], TEMP_REGS[rightSlot], falseLabel);
  } else if (leftSlot < NUM_TEMP_REGS && rightSlot >= NUM_TEMP_REGS) {
    emit("    lw t6, 0(sp)\n");
    emit("    %s %s, t6, %s\n", br, TEMP_REGS[leftSlot], falseLabel);
  } else {
    emit("    lw t6, 0(sp)\n");
    emit("    lw t5, 4(sp)\n");
    emit("    %s t5, t6, %s\n", br, falseLabel);
  }
  freeSlot();
  freeSlot();
}

void genBranchIfFalseZero(TokenType cmpOp, int leftSlot, const char* falseLabel) {
  const char* br = invertedBranchMnemonic(cmpOp);

  if (leftSlot < NUM_TEMP_REGS) {
    emit("    %s %s, zero, %s\n", br, TEMP_REGS[leftSlot], falseLabel);
  } else {
    emit("    lw t5, 0(sp)\n");
    emit("    %s t5, zero, %s\n", br, falseLabel);
  }
  freeSlot();
}

/******************* Gọi hàm / thủ tục (psABI + Static Link) *************/

void genMoveSlotToArg(int slot, int argIdx) {
  const char* src = readReg(slot, "t5");
  emit("    mv a%d, %s\n", argIdx, src);
  freeSlot();
}

void genPrepareArgs(int argCount) {
  /*
   * Sau khi đẩy lần lượt arg[0..n-1] lên stack:
   *   0(sp) = arg[n-1], 4(sp) = arg[n-2], ..., 4*(n-1)(sp) = arg[0].
   * Nạp tối đa 8 đối số đầu vào a0..a7; nếu n > 8 thì xếp phần dư
   * đúng thứ tự arg[8] ở 0(sp), arg[9] ở 4(sp), ... để callee đọc tại 0(fp), 4(fp)...
   */
  int regArgs = (argCount < 8) ? argCount : 8;
  int i;

  for (i = 0; i < regArgs; i++) {
    char areg[4];
    sprintf(areg, "a%d", i);
    emitLoadWord(areg, "sp", 4 * (argCount - 1 - i));
  }

  if (argCount <= 8) {
    genPopWords(argCount);
  } else {
    int extra = argCount - 8;
    int j;
    /* Chuyển arg[8..n-1] xuống tạm ngay dưới sp để tránh ghi đè khi extra > 8 */
    for (j = 0; j < extra; j++) {
      emitLoadWord("t5", "sp", 4 * (extra - 1 - j));
      emitStoreWord("t5", "sp", -4 * (extra - j));
    }
    /* Chuyển ngược lên vị trí cuối của vùng đối số cũ (đỉnh là arg[8]) */
    for (j = 0; j < extra; j++) {
      emitLoadWord("t5", "sp", 4 * (j - extra));
      emitStoreWord("t5", "sp", 4 * (8 + j));
    }
    genPopWords(8);
  }
}

void genCallSubprog(Object* callee, int isFunction, int argCount) {
  Scope* outerScope = isFunction ? callee->funcAttrs->scope->outer
                                 : callee->procAttrs->scope->outer;
  int labelId = isFunction ? callee->funcAttrs->codeAddress
                           : callee->procAttrs->codeAddress;
  int level = computeNestedLevel(outerScope);

  /* Truyền Static Link của callee qua thanh ghi t6 */
  emitFollowStaticLink(level, "t6");
  emit("    jal ra, %s\n", getSubprogLabel(labelId));

  /* Thu hồi đối số dư trên stack (nếu có > 8 tham số) */
  if (argCount > 8) {
    genPopWords(argCount - 8);
  }
}

int genGetReturnValue(void) {
  int slot = allocSlot();
  const char* dst = writeReg(slot);
  emit("    mv %s, a0\n", dst);
  commitWrite(slot);
  return slot;
}

void genStoreA0Local(int byteOffset) {
  emitStoreWord("a0", "fp", byteOffset);
}

/******************* Thủ tục / Hàm nhập xuất có sẵn (RARS ecall) *********/

int isPredefinedFunction(Object* func) {
  return (func == readiFunction || func == readcFunction);
}

int isPredefinedProcedure(Object* proc) {
  return (proc == writeiProcedure || proc == writecProcedure || proc == writelnProcedure);
}

void genPredefinedProcCall(Object* proc, int argSlot, int argInA0) {
  if (proc == writeiProcedure) {
    if (!argInA0) {
      const char* src = readReg(argSlot, "t5");
      emit("    mv a0, %s\n", src);
      freeSlot();
    }
    emit("    li a7, 1\n");
    emit("    ecall\n");
  } else if (proc == writecProcedure) {
    if (!argInA0) {
      const char* src = readReg(argSlot, "t5");
      emit("    mv a0, %s\n", src);
      freeSlot();
    }
    emit("    li a7, 11\n");
    emit("    ecall\n");
  } else if (proc == writelnProcedure) {
    emit("    li a0, 10\n");
    emit("    li a7, 11\n");
    emit("    ecall\n");
  }
}

void genPredefinedFuncCallRaw(Object* func) {
  if (func == readiFunction) {
    emit("    li a7, 5\n");
    emit("    ecall\n");
  } else if (func == readcFunction) {
    emit("    li a7, 12\n");
    emit("    ecall\n");
  }
}

int genPredefinedFuncCall(Object* func) {
  genPredefinedFuncCallRaw(func);
  return genGetReturnValue();
}
