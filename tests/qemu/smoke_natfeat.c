/// @file smoke_natfeat.c
/// @brief Native Features (pjit/natfeat.c): NF_ID and NF_CALL from guest code, interpreted and translated. One program looks up and calls the basic set three
///        times round a loop (so that TIER_T=1 makes a block of it): NF_VERSION (with every flag set before the call, which must come back unchanged), a name
///        in lower case, an unknown name, NF_NAME's getName into a 16-byte buffer, NF_STDERR, and a supervisor-only feature this test adds. Another, in user
///        mode, calls that feature and must take a privilege violation whose frame holds the NF_CALL's own address.
#include "natfeat.h"
#include "pjit.h"
#include <stdint.h>

extern void qemu_exit(void);
extern void emit_opcode_table(void);

static uint8_t ram_pool[12 * 1024 * 1024] __attribute__((aligned(4096)));
static uint8_t mem[0x4000] __attribute__((aligned(4096))); /* programs at +$1000 and +$1800, the handler at +$1C00, strings at +$2000, results at +$3000 */
static uint8_t sup_stack[512] __attribute__((aligned(16))), usr_stack[512] __attribute__((aligned(16)));
static uint32_t vectors[64] __attribute__((aligned(4)));

static void put16(uint8_t *p, uint16_t v) {
    p[0] = v >> 8;
    p[1] = (uint8_t)v;
}
static void put32(uint8_t *p, uint32_t v) {
    put16(p, v >> 16);
    put16(p + 2, (uint16_t)v);
}
static uint32_t get32(const uint8_t *p) {
    return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3];
}

static uint32_t test_super(uint32_t sub, uint32_t args) {
    (void)sub;
    (void)args;
    return 0x5555;
}
static const pjit_natfeat_t feats[] = {{"TEST_SUPER", 1, test_super}};
const pjit_natfeat_t *pjit_platform_natfeats(uint32_t *n) {
    *n = 1;
    return feats;
}

static uint8_t *const prog = mem + 0x1000, *const user = mem + 0x1800, *const handler = mem + 0x1C00, *const str = mem + 0x2000, *const res = mem + 0x3000;
static uint8_t *p;
static void w(uint16_t v) {
    put16(p, v);
    p += 2;
}
static void l(uint32_t v) {
    put32(p, v);
    p += 4;
}
static uint32_t S(int k) {
    return (uint32_t)(str + 0x40 * k);
}
static uint32_t R(int k) {
    return (uint32_t)(res + 4 * k);
}
enum { S_VERSION, S_LOWER, S_NOPE, S_NAME, S_STDERR, S_HELLO, S_SUPER, S_BUF };

static void id_of(int s) {
    w(0x4879);
    l(S(s));
    w(0x42A7);
    w(0x7300);
    w(0x508F);
} /* PEA name ; CLR.L -(A7) ; NF_ID ; ADDQ.L #8,A7 */
static void store_d0(int k) {
    w(0x23C0);
    l(R(k));
} /* MOVE.L D0,res+4k */

static void build(void) {
    static const char *const s[] = {"NF_VERSION", "nf_version", "NO_SUCH_FEATURE", "NF_NAME", "NF_STDERR", "natfeat: NF_STDERR from the guest\n", "TEST_SUPER"};
    for (int k = 0; k < 7; k++)
        for (int i = 0;; i++) {
            str[0x40 * k + i] = s[k][i];
            if (!s[k][i]) break;
        }

    p = prog;
    w(0x7E02); /*       MOVEQ #2,D7 */
    uint8_t *loop = p;
    id_of(S_VERSION);
    store_d0(0); /* LOOP: NF_ID("NF_VERSION") -> res+0 */
    w(0x2F00);
    w(0x42A7); /*       MOVE.L D0,-(A7) ; CLR.L -(A7) */
    w(0x44FC);
    w(0x001F); /*       MOVE #$1F,CCR */
    w(0x7301); /*       NF_CALL */
    w(0x40C6); /*       MOVE SR,D6 */
    w(0x508F);
    store_d0(1); /*       ADDQ.L #8,A7 ; the version -> res+4 */
    w(0x23C6);
    l(R(2)); /*       MOVE.L D6,res+8: the SR after the call */
    id_of(S_LOWER);
    store_d0(3); /*       NF_ID("nf_version") -> res+12 */
    id_of(S_NOPE);
    store_d0(4);   /*       NF_ID of an unknown name -> res+16 */
    id_of(S_NAME); /*       NF_CALL(NF_NAME + 0, buffer, 16) -> res+20 */
    w(0x2F3C);
    l(16);
    w(0x4879);
    l(S(S_BUF));
    w(0x2F00);
    w(0x42A7);
    w(0x7301);
    w(0x4FEF);
    w(0x0010);
    store_d0(5);
    id_of(S_STDERR); /*       NF_CALL(NF_STDERR, hello) -> res+24 */
    w(0x4879);
    l(S(S_HELLO));
    w(0x2F00);
    w(0x42A7);
    w(0x7301);
    w(0x4FEF);
    w(0x000C);
    store_d0(6);
    id_of(S_SUPER); /*       NF_CALL(TEST_SUPER), in supervisor mode -> res+28 */
    w(0x2F00);
    w(0x42A7);
    w(0x7301);
    w(0x508F);
    store_d0(7);
    w(0x51CF);
    w((uint16_t)(loop - (p))); /*       DBRA D7,LOOP */
    w(0x4E72);
    w(0x2700); /*       STOP #$2700 */

    p = user; /* user mode: the same call is a privilege violation */
    id_of(S_SUPER);
    store_d0(8);
    w(0x2F00);
    w(0x42A7);
    uint8_t *call = p;
    w(0x7301); /*       NF_CALL: vector 8, to HANDLER */
    w(0x23FC);
    l(0xBAD);
    l(R(9));   /*       MOVE.L #$BAD,res+36 (not reached) */
    w(0x4E4F); /*       TRAP #15 */
    put32(res + 4 * 11, (uint32_t)call);

    p = handler; /* HANDLER: the stacked PC -> res+40, $BEEF -> res+36, STOP */
    w(0x23EF);
    w(0x0002);
    l(R(10)); /*       MOVE.L 2(A7),res+40 */
    w(0x23FC);
    l(0xBEEF);
    l(R(9));
    w(0x4E72);
    w(0x2700);
    vectors[PRIV] = BE32((uint32_t)handler);
}

static int failures;
static void check(const char *what, uint32_t got, uint32_t want) {
    int ok = got == want;
    printf("[NATFEAT] %-48s %08X %s\n", what, (unsigned)got, ok ? "ok" : "FAIL");
    failures += !ok;
}

static uint32_t start(uint8_t *at, uint16_t sr, uint32_t thr) {
    for (int i = 0; i < 8; i++) {
        pjit_set_dn(i, 0);
        pjit_set_an(i, 0);
    }
    uint32_t ssp = (uint32_t)sup_stack + sizeof sup_stack - 16, usp = (uint32_t)usr_stack + sizeof usr_stack - 16;
    pjit_set_an(7, sr & 0x2000 ? ssp : usp);
    cpu->ssp = BE32(ssp);
    cpu->usp = BE32(usp);
    pjit_set_sr(sr);
    for (int k = 0; k < 10; k++) put32(res + 4 * k, 0xDEAD0000u + k);
    pjit_translate_from(thr);
    return pjit_run((uint16_t *)at);
}

static void run(const char *tier, uint32_t thr) {
    printf("[NATFEAT] --- %s ---\n", tier);
    uint32_t v = start(prog, 0x2700, thr);
    check("pjit_run (STOP)", v, PJIT_VEC_STOP);
    uint32_t id = get32(res);
    check("NF_ID(NF_VERSION) is an ID", id && !(id & 0xFFFFF), 1);
    check("NF_VERSION", get32(res + 4), 0x00010000);
    check("the SR after NF_CALL (flags as they were)", get32(res + 8) & 0xFFFF, 0x271F);
    check("NF_ID(nf_version)", get32(res + 12), id);
    check("NF_ID(NO_SUCH_FEATURE)", get32(res + 16), 0);
    check("NF_NAME getName: the length", get32(res + 20), 4);
    check("NF_NAME getName: the text", get32((uint8_t *)S(S_BUF)), 0x504A4954); /* "PJIT" */
    check("NF_STDERR: the characters written", get32(res + 24), 34);
    check("TEST_SUPER from supervisor mode", get32(res + 28), 0x5555);

    v = start(user, 0x0000, thr);
    check("pjit_run (STOP in the handler)", v, PJIT_VEC_STOP);
    check("NF_ID(TEST_SUPER) from user mode", get32(res + 32), pjit_natfeat_find("test_super"));
    check("TEST_SUPER from user mode: privilege violation", get32(res + 36), 0xBEEF);
    check("  the stacked PC is the NF_CALL", get32(res + 40), get32(res + 44));
}

int main(void) {
    printf("=== Native Features ===\n");
    pjit_cache_init((uint32_t)(ram_pool + sizeof(ram_pool)));
    cpu->trap_exit_mask = 0x8000;
    emit_opcode_table();
    build();
    cpu->vbr = (uint32_t)vectors;
    run("interpreted", 0xFFFFFFFFu);
    pjit_cache_flush();
    run("translated", XLAT_FROM_DEFAULT);
    run("translated, warm", XLAT_FROM_DEFAULT);
    printf(failures ? "FAIL\n" : "PASS\n");
    qemu_exit();
    return failures != 0;
}
