/* 
 * @copyright (c) 2008, Hedspi, Hanoi University of Technology
 * @author Huu-Duc Nguyen
 * @version 1.0
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "reader.h"
#include "parser.h"
#include "codegen.h"


int dumpCode = 0;
int optLevel = 2; /* Mức tối ưu mặc định: V2 (-O2). Hỗ trợ -O0, -O1, -O2 */

void printUsage(void) {
  printf("Usage: kplc input output [-O0|-O1|-O2] [-dump]\n");
  printf("   input: input kpl program\n");
  printf("   output: RISC-V assembly file (.s)\n");
  printf("   -O0: V0 baseline direct register codegen\n");
  printf("   -O1: V1 + direct local access + slli array + direct 1-arg\n");
  printf("   -O2: V2 + drop unused jump + addi/zero fold + direct a0 (default)\n");
  printf("   -dump: print generated RISC-V assembly\n");
}

int analyseParam(char* param) {
  if (strcmp(param, "-dump") == 0) {
    dumpCode = 1;
    return 1;
  }
  if (strcmp(param, "-O0") == 0) {
    optLevel = 0;
    return 1;
  }
  if (strcmp(param, "-O1") == 0) {
    optLevel = 1;
    return 1;
  }
  if (strcmp(param, "-O2") == 0) {
    optLevel = 2;
    return 1;
  }
  return 0;
}


/******************************************************************/

int main(int argc, char *argv[]) {
  int i; 

  if (argc <= 1) {
    printf("kplc: no input file.\n");
    printUsage();
    return -1;
  }

  if (argc <= 2) {
    printf("kplc: no output file.\n");
    printUsage();
    return -1;
  }

  for ( i = 3; i < argc; i ++) 
    analyseParam(argv[i]);

  initCodeBuffer();

  if (compile(argv[1]) == IO_ERROR) {
    printf("Can\'t read input file!\n");
    return -1;
  }

  if (serialize(argv[2]) == IO_ERROR) {
    printf("Can\'t write output file!\n");
    return -1;
  }

  if (dumpCode) printCodeBuffer();
    
  cleanCodeBuffer();

  return 0;
}
