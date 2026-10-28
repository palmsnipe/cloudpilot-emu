typedef unsigned int u32;
extern void case_0(const u32*,u32*);
extern void case_1(const u32*,u32*);
extern void case_2(const u32*,u32*);
static void write0(const char *s) {
    register u32 a __asm__("r0") = 4;
    register const char *b __asm__("r1") = s;
    __asm__ volatile("svc 0x123456" : "+r"(a) : "r"(b) : "memory", "cc");
}
static void hex(u32 x, char *s) {
    const char *digits = "0123456789abcdef";
    for (int i = 7; i >= 0; --i) {s[i] = digits[x & 15]; x >>= 4;}
}
void main(void) {
    u32 enable = 3;
    __asm__ volatile("mcr p15,0,%0,c15,c1,0\n\tmrc p15,0,%0,c2,c0,0\n\tmov %0,%0" : "+r"(enable) :: "memory");
    void (*cases[])(const u32*,u32*) = {case_0, case_1, case_2};
    u32 input[4]={0x01234567,0x89abcdef,0x0123ffff,0xfedcba98};
    u32 out[4]; char line[37]; line[36]=0; line[35]='\n';
    for(int i=0;i<3;i++) {
        cases[i](input,out);
        for(int j=0;j<4;j++) {hex(out[j],line+9*j); if(j<3) line[9*j+8]=' ';}
        write0(line);
    }
    __asm__ volatile("mov r0,#0x18\n\tldr r1,=0x20026\n\tsvc 0x123456" ::: "r0", "r1", "memory");
    for(;;) {}
}
