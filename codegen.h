/*
 * KPL Compiler - Direct RISC-V (RV32IM) Code Generator
 *
 * Sinh trực tiếp hợp ngữ RISC-V (RV32IM) dùng thanh ghi, tuân thủ quy ước
 * gọi hàm psABI và duy trì Static Link cho hàm/thủ tục lồng nhau của KPL.
 *
 * Bố cục Stack Frame (tính từ fp = sp lúc mới vào hàm):
 *    0(fp), +4(fp), ... : Đối số thứ 9 trở đi (nếu paramCount > 8)
 *   -4(fp)              : Return Address (ra)
 *   -8(fp)              : Dynamic Link (fp cũ của caller)
 *  -12(fp)              : Static Link (fp của phạm vi bao ngoài, truyền qua t6)
 *  -16(fp)              : Return Value (giá trị trả về của Function)
 *  -20(fp), -24(fp), ...: Tham số (localOffset = 4, 5, ...) và biến cục bộ / mảng
 *
 * Công thức đổi từ localOffset (word) của symtab.c sang byteOffset từ fp:
 *   byteOffset = -4 * (localOffset + 1)
 */

#ifndef __CODEGEN_H__
#define __CODEGEN_H__

#include "symtab.h"
#include "token.h"

/* Giữ lại hằng số này cho symtab.c (4 ô đầu: ra, DL, SL, RV) */
#define RESERVED_WORDS 4

/* Số thanh ghi tạm cấp phát cho biểu thức: t0..t4 (t5, t6 làm thanh ghi nháp) */
#define NUM_TEMP_REGS 5

/* Truy cập nhanh thuộc tính trong symtab */
#define VARIABLE_OFFSET(var)      ((var)->varAttrs->localOffset)
#define VARIABLE_SCOPE(var)       ((var)->varAttrs->scope)
#define PARAMETER_OFFSET(param)   ((param)->paramAttrs->localOffset)
#define PARAMETER_SCOPE(param)    ((param)->paramAttrs->scope)
#define FUNCTION_SCOPE(func)      ((func)->funcAttrs->scope)
#define PROCEDURE_SCOPE(proc)     ((proc)->procAttrs->scope)

/* Byte offset so với fp */
#define RA_BYTE_OFFSET            (-4)
#define DL_BYTE_OFFSET            (-8)
#define SL_BYTE_OFFSET            (-12)
#define RV_BYTE_OFFSET            (-16)

/* Chuyển đổi localOffset (word) của symtab sang byteOffset (âm từ fp) */
int localOffsetToBytes(int localOffset);
int computeNestedLevel(Scope* scope);
int isImm12Public(int imm);

/* Quản lý bộ đệm văn bản hợp ngữ RISC-V */
void initCodeBuffer(void);
void printCodeBuffer(void);
void cleanCodeBuffer(void);
int serialize(char* fileName);
size_t getAsmPos(void);
void truncateAsm(size_t pos);

/* Thông tin giá trị biểu thức để V2 gộp hằng (addi / zero) và bỏ mv a0 thừa */
typedef struct {
  int slot;      /* Chỉ số slot thanh ghi tạm (hoặc -1 nếu đã ở thẳng trong a0 khi inA0=1) */
  int isConst;   /* 1 nếu vừa sinh lệnh `li` hằng số ngay tại asmPos */
  int constVal;  /* Giá trị hằng số */
  int inA0;      /* 1 nếu giá trị vừa nằm ở a0 (kết quả gọi hàm/ReadI) chưa copy sang tX */
  size_t asmPos; /* Vị trí bắt đầu lệnh cuối trong bộ đệm (để thay bằng addi / zero) */
} ExprInfo;

void initExprInfo(ExprInfo* e, int slot);
int ensureInSlot(ExprInfo* e);

/* Quản lý nhãn (label) */
void newLabel(char* buf, const char* prefix);
int registerSubprogLabel(const char* prefix, const char* name);
const char* getSubprogLabel(int id);
void genLabel(const char* label);
void genComment(const char* comment);

/* Quản lý thanh ghi tạm (t0..t4) với cơ chế spill an toàn khi lồng sâu */
int allocSlot(void);
void freeSlot(void);
void resetTempRegs(void);
int getRegTop(void);
int saveTempRegs(void);
void restoreTempRegs(int savedTop);

/* Quản lý phần đầu file, chương trình chính, hàm/thủ tục */
void genFileHeader(void);
void genJump(const char* label);
void genMainPrologue(int frameSize);
void genMainExit(void);
void genSubprogPrologue(int frameSize, int paramCount, int isFunction);
void genSubprogEpilogue(int isFunction);

/* Nạp hằng số, biến, tham số, giá trị trả về vào một slot mới */
int genLoadConst(int value);
int genLoadVarAddr(Object* var);
int genLoadVarValue(Object* var);
int genLoadParamAddr(Object* param);
int genLoadParamValue(Object* param, int derefRef);
int genLoadReturnAddr(Object* func);

/* Đọc/ghi trực tiếp khi đã biết offset ở level 0 (tối ưu bỏ qua nạp địa chỉ) */
void genStoreLocal(int valSlot, int byteOffset);
int genLoadLocal(int byteOffset);

/* Đọc/ghi gián tiếp qua địa chỉ đang giữ trong slot */
void genDerefInPlace(int addrSlot);
void genStoreThroughAddr(int addrSlot, int valSlot);

/* Lưu/nạp địa chỉ trên stack (dùng cho vòng lặp FOR tổng quát) */
void genPushSlot(int slot);
int genLoadFromStackAddr(void);
void genStoreToStackAddr(int valSlot);
void genPopWords(int count);

/* Tính địa chỉ phần tử mảng: addrSlot -= idxSlot * (elemWords * 4) */
void genArrayIndexStep(int addrSlot, int idxSlot, int elemWords);

/* Phép toán số học trực tiếp trên thanh ghi */
void genNeg(int slot);
void genBinOp(TokenType op, int leftSlot, int rightSlot);
void genAddConstInPlace(int slot, int imm);

/* So sánh & rẽ nhánh trực tiếp (nhảy tới falseLabel khi điều kiện SAI) */
void genBranchIfFalse(TokenType cmpOp, int leftSlot, int rightSlot, const char* falseLabel);
void genBranchIfFalseZero(TokenType cmpOp, int leftSlot, const char* falseLabel);

/* Gọi hàm/thủ tục (tuân thủ psABI + truyền Static Link qua t6) */
void genMoveSlotToArg(int slot, int argIdx);
void genPrepareArgs(int argCount);
void genCallSubprog(Object* callee, int isFunction, int argCount);
int genGetReturnValue(void);
void genStoreA0Local(int byteOffset);

/* Các thủ tục/hàm nhập xuất có sẵn (dùng ecall của RARS) */
int isPredefinedProcedure(Object* proc);
int isPredefinedFunction(Object* func);
void genPredefinedProcCall(Object* proc, int argSlot, int argInA0);
void genPredefinedFuncCallRaw(Object* func);
int genPredefinedFuncCall(Object* func);

#endif
