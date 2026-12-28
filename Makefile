CFLAGS = -c -Wall
CC = gcc

OBJS = main.o parser.o scanner.o reader.o charcode.o token.o error.o symtab.o semantics.o debug.o instructions.o codegen.o

all: kplc kplrun

kplc: ${OBJS}
	${CC} ${OBJS} -o kplc

# The original stack virtual machine lives in interpreter/ (kept for comparison)
VM_SRCS = interpreter/main.c interpreter/VM_duongnn.c interpreter/instructions.c

kplrun: ${VM_SRCS} interpreter/vm_duongnn.h interpreter/instructions.h
	${CC} -Wall ${VM_SRCS} -o kplrun

.PHONY: all test clean

%.o: %.c
	${CC} ${CFLAGS} $<

# Compile every tests/*.kpl to RISC-V assembly (.s) and verify assembling on RARS
test: kplc
	@for f in tests/*.kpl; do \
	  name=`basename $$f .kpl`; \
	  rm -f tests/$$name.s; \
	  ./kplc $$f tests/$$name.s > /dev/null; \
	  if java -jar tools/rars.jar a nc tests/$$name.s > /dev/null 2>&1; then \
	    echo "$$name: ASSEMBLE OK (tests/$$name.s)"; \
	  else \
	    echo "$$name: ASSEMBLE FAILED"; \
	  fi; \
	done

clean:
	rm -f *.o *~ kplc kplrun kplc.exe kplrun.exe tests/*.out tests/*.s
