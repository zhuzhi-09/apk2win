// Most instructions are copied as they are, and of those only the length matters. plain_length() knows it for the
// usual ones, a dozen times faster than the full decoder. 0: this one has to be looked at, because it jumps, depends on
// its address, uses fs or gs, or is rare. X86DBT_CHECK=1 compares every answer with the full decoder. Included by dbt.cpp.

enum : u8 { L_NO = 0, L_ONE = 1, L_RM = 2, L_I8 = 4, L_IZ = 8 }; // nothing more; a ModRM byte; an immediate of 1; of 4, or 2 with 66
static const std::array<u8, 256> g_len_one = [] {
    std::array<u8, 256> t{};
    for (int op = 0; op < 0x40; op += 8) { for (int i = 0; i < 4; i++) t[op + i] = L_RM; t[op + 4] = L_I8; t[op + 5] = L_IZ; }
    for (int i = 0x50; i < 0x60; i++) t[i] = L_ONE;                                 // push, pop
    t[0x63] = L_RM; t[0x68] = L_IZ; t[0x69] = L_RM | L_IZ; t[0x6A] = L_I8; t[0x6B] = L_RM | L_I8;
    t[0x80] = t[0x83] = t[0xC0] = t[0xC1] = t[0xC6] = L_RM | L_I8; t[0x81] = t[0xC7] = L_RM | L_IZ;
    for (int i = 0x84; i <= 0x8B; i++) t[i] = L_RM;
    t[0x8D] = L_RM;
    for (int i = 0x90; i <= 0x99; i++) t[i] = L_ONE;
    t[0xA8] = L_I8; t[0xA9] = L_IZ;
    for (int i = 0xB0; i < 0xB8; i++) t[i] = L_I8;
    for (int i = 0xB8; i < 0xC0; i++) t[i] = L_IZ;                                  // or 8 bytes with REX.W
    for (int i = 0xD0; i < 0xD4; i++) t[i] = L_RM;
    t[0xF6] = t[0xF7] = t[0xFE] = t[0xFF] = L_RM;                                   // see below
    return t;
}();
static const std::array<u8, 256> g_len_0f = [] {
    std::array<u8, 256> t{};
    auto rm = [&](int a, int b) { for (int i = a; i <= b; i++) t[i] = L_RM; };
    rm(0x10, 0x17); t[0x18] = L_RM; rm(0x1E, 0x1F); rm(0x28, 0x2F); rm(0x40, 0x6F);
    for (int i = 0x70; i <= 0x73; i++) t[i] = L_RM | L_I8;
    rm(0x74, 0x76); rm(0x7C, 0x7F); rm(0x90, 0x9F);
    t[0xA3] = t[0xA5] = t[0xAB] = t[0xAD] = t[0xAF] = t[0xB0] = t[0xB1] = t[0xB3] = L_RM; t[0xA4] = t[0xAC] = L_RM | L_I8;
    rm(0xB6, 0xB8); t[0xBA] = L_RM | L_I8; rm(0xBB, 0xC1); t[0xC2] = L_RM | L_I8; t[0xC3] = L_RM;
    t[0xC4] = t[0xC5] = t[0xC6] = L_RM | L_I8;
    for (int i = 0xC8; i < 0xD0; i++) t[i] = L_ONE;                                 // bswap
    rm(0xD0, 0xFE);
    return t;
}();
static int plain_length(const u8* s) {
    const u8* p = s;
    bool w16 = false, prefix = false;
    for (;; p++) {
        if (*p == 0x66) w16 = true;
        else if (*p != 0xF2 && *p != 0xF3 && *p != 0xF0 && *p != 0x2E) break;
        prefix = true;
        if (p - s > 8) return 0;
    }
    bool wide = false;
    u8 how, op;
    if (*p == 0xC5 || *p == 0xC4) { // VEX
        if (prefix) return 0;
        int map = 1;
        if (*p == 0xC4) { map = p[1] & 31; p += 3; } else p += 2;
        op = *p++;
        if (map == 1) {
            if (op == 0x77) return (int)(p - s); // vzeroupper
            how = g_len_0f[op];
            if (!(how & L_RM) || (op >= 0x40 && op < 0x50) || (op >= 0x90 && op < 0xC2)) return 0;
        } else if (map == 2) how = L_RM;
        else if (map == 3) how = L_RM | L_I8;
        else return 0;
    } else {
        if ((*p & 0xF0) == 0x40) wide = *p++ & 8;
        op = *p++;
        if (op == 0x0F) {
            op = *p++;
            if (op == 0x38) { op = *p++; how = L_RM; }
            else if (op == 0x3A) { op = *p++; how = L_RM | L_I8; }
            else how = g_len_0f[op];
        } else {
            how = g_len_one[op];
            if (op >= 0xB8 && op < 0xC0 && wide) return (int)(p + 8 - s);
            u8 reg = *p >> 3 & 7;
            if (op == 0xF6 && reg < 2) how |= L_I8;
            if (op == 0xF7 && reg < 2) how |= L_IZ;
            if (op == 0xFE && reg > 1) return 0;
            if (op == 0xFF && reg > 1 && reg != 6) return 0; // calls and jumps
            if ((op == 0xC6 || op == 0xC7) && reg) return 0;
        }
    }
    if (!how) return 0;
    if (how & L_RM) {
        u8 m = *p++, mod = m >> 6, rm = m & 7;
        if (mod != 3) {
            if (rm == 4) { if (mod == 0 && (*p & 7) == 5) p += 4; p++; }
            else if (mod == 0 && rm == 5) return 0; // relative to the instruction
            if (mod == 1) p++; else if (mod == 2) p += 4;
        }
    }
    if (how & L_I8) p++;
    if (how & L_IZ) p += w16 && !wide ? 2 : 4;
    return p - s > 15 ? 0 : (int)(p - s);
}
