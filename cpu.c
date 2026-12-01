#include "cpu_common.h"

static int valid_ifun(int icode, int ifun)
{
    switch (icode) {
    case I_RRMOVQ:
    case I_JMP:
        return ifun <= 6;
    case I_ALU:
        return ifun <= 3;
    default:
        return icode <= I_POPQ && ifun == 0;
    }
}

void fetch(CPU *cpu)
{
    uint64_t first = read_mem(cpu, cpu->pc, 1);
    if (cpu->stat != AOK) return;

    int op = (int)(first >> 4);
    cpu->icode = op;
    cpu->ifun = (int)(first & 0xf);
    if (!valid_ifun(op, cpu->ifun)) {
        cpu->stat = INS;
        return;
    }
    if (op == I_HALT) {
        cpu->stat = HLT;
        return;
    }

    cpu->rA = cpu->rB = RNONE;
    cpu->valC = 0;
    uint64_t next = cpu->pc + 1;
    switch (op) {
    case I_RRMOVQ:
    case I_IRMOVQ:
    case I_RMMOVQ:
    case I_MRMOVQ:
    case I_ALU:
    case I_PUSHQ:
    case I_POPQ: {
        uint64_t regs = read_mem(cpu, next, 1);
        if (cpu->stat != AOK) return;
        next++;
        cpu->rA = (int)(regs >> 4);
        cpu->rB = (int)(regs & 0xf);
        int needs_a = op != I_IRMOVQ;
        int needs_b = op != I_PUSHQ && op != I_POPQ;
        if ((cpu->rA != RNONE) != needs_a || (cpu->rB != RNONE) != needs_b) {
            cpu->stat = INS;
            return;
        }
        break;
    }
    }
    switch (op) {
    case I_IRMOVQ:
    case I_RMMOVQ:
    case I_MRMOVQ:
    case I_JMP:
    case I_CALL:
        cpu->valC = read_mem(cpu, next, 8);
        if (cpu->stat != AOK) return;
        next += 8;
        break;
    }
    cpu->valP = next;
}

void decode(CPU *cpu)
{
    int srcA = RNONE;
    int srcB = RNONE;
    switch (cpu->icode) {
    case I_RRMOVQ:
        srcA = cpu->rA;
        break;
    case I_RMMOVQ:
    case I_ALU:
        srcA = cpu->rA;
        srcB = cpu->rB;
        break;
    case I_MRMOVQ:
        srcB = cpu->rB;
        break;
    case I_PUSHQ:
        srcA = cpu->rA;
        srcB = RSP;
        break;
    case I_CALL:
        srcB = RSP;
        break;
    case I_POPQ:
    case I_RET:
        srcA = srcB = RSP;
        break;
    }
    cpu->valA = srcA == RNONE ? 0 : cpu->reg[srcA];
    cpu->valB = srcB == RNONE ? 0 : cpu->reg[srcB];
}

void execute(CPU *cpu)
{
    uint64_t a = cpu->valA, b = cpu->valB;
    cpu->valE = 0;
    cpu->cnd = 0;  /* 汇报后小结：check_cond 在 cpu_common.c 中按 ifun 选择条件，判断结果记在 cnd 里。 */
    switch (cpu->icode) {
    case I_RRMOVQ:
        cpu->valE = a;
        cpu->cnd = check_cond(cpu, cpu->ifun);
        break;
    case I_JMP:
        cpu->cnd = check_cond(cpu, cpu->ifun);  /* jne 的 ifun 是 4，返回 !zf：上次运算结果非零时，cnd 为 1。 */
        break;
    case I_IRMOVQ:
        cpu->valE = cpu->valC;
        break;
    case I_RMMOVQ:
    case I_MRMOVQ:
        cpu->valE = b + cpu->valC;
        break;
    case I_PUSHQ:
    case I_CALL:
        cpu->valE = b - 8;
        break;
    case I_POPQ:
    case I_RET:
        cpu->valE = b + 8;
        break;
    case I_ALU: {
        int sign_a = (int)(a >> 63), sign_b = (int)(b >> 63);
        switch (cpu->ifun) {
        case 0: cpu->valE = b + a; break;
        case 1: cpu->valE = b - a; break;
        case 2: cpu->valE = b & a; break;
        case 3: cpu->valE = b ^ a; break;
        }
        cpu->zf = cpu->valE == 0;
        cpu->sf = (int)(cpu->valE >> 63);
        cpu->of = ((cpu->ifun == 0 && sign_a == sign_b) ||
                   (cpu->ifun == 1 && sign_a != sign_b)) && cpu->sf != sign_b;
        break;
    }
    }
}

void memory_stage(CPU *cpu)
{
    cpu->valM = 0;
    switch (cpu->icode) {
    case I_RMMOVQ:
    case I_PUSHQ:
        write_mem(cpu, cpu->valE, 8, cpu->valA);
        break;
    case I_CALL:
        write_mem(cpu, cpu->valE, 8, cpu->valP);
        break;
    case I_MRMOVQ:
        cpu->valM = read_mem(cpu, cpu->valE, 8);
        break;
    case I_POPQ:
    case I_RET:
        cpu->valM = read_mem(cpu, cpu->valA, 8);
        break;
    }
}

void write_back(CPU *cpu)
{
    switch (cpu->icode) {
    case I_RRMOVQ:
        if (cpu->cnd) cpu->reg[cpu->rB] = cpu->valE;  /* 条件传送只有在 cnd 为 1 时才更新目标寄存器。 */
        break;
    case I_IRMOVQ:
    case I_ALU:
        cpu->reg[cpu->rB] = cpu->valE;
        break;
    case I_MRMOVQ:
        cpu->reg[cpu->rA] = cpu->valM;
        break;
    case I_PUSHQ:
    case I_CALL:
    case I_RET:
        cpu->reg[RSP] = cpu->valE;
        break;
    case I_POPQ:
        cpu->reg[RSP] = cpu->valE;
        /* popq %rsp leaves the word read from the stack in %rsp. */
        cpu->reg[cpu->rA] = cpu->valM;
        break;
    }
}

void update_pc(CPU *cpu)
{
    if (cpu->icode == I_RET)
        cpu->pc = cpu->valM;
    else if (cpu->icode == I_CALL || (cpu->icode == I_JMP && cpu->cnd))  /* call 总是跳转；跳转指令在 cnd 为 1 时取目标地址 valC，否则顺着 valP 执行。 */
        cpu->pc = cpu->valC;
    else
        cpu->pc = cpu->valP;
}
