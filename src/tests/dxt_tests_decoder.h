/* Reference DXT1/3/5 decoder and error measure, shared by dxt_tests.h (unit tests) and dxt_compare.c. */
/* Reference decoder (DXT1/3/5 as the specification defines it), BGRA out. */
static void tdxt_decode_block(D3DFORMAT f, const BYTE *b, BYTE out[64]) {
    const BYTE *cb = f == D3DFMT_DXT1 ? b : b + 8;
    WORD c0 = (WORD)(cb[0] | cb[1] << 8), c1 = (WORD)(cb[2] | cb[3] << 8);
    DWORD idx = (DWORD)cb[4] | (DWORD)cb[5] << 8 | (DWORD)cb[6] << 16 | (DWORD)cb[7] << 24;
    int pal[4][4];
    int e[2][3] = {{(c0 >> 11) * 255 / 31, ((c0 >> 5) & 63) * 255 / 63, (c0 & 31) * 255 / 31},
                   {(c1 >> 11) * 255 / 31, ((c1 >> 5) & 63) * 255 / 63, (c1 & 31) * 255 / 31}};
    for (int k = 0; k < 3; k++) {
        pal[0][k] = e[0][k]; pal[1][k] = e[1][k];
        if (c0 > c1 || f != D3DFMT_DXT1) { pal[2][k] = (2 * e[0][k] + e[1][k]) / 3; pal[3][k] = (e[0][k] + 2 * e[1][k]) / 3; }
        else { pal[2][k] = (e[0][k] + e[1][k]) / 2; pal[3][k] = 0; }
    }
    for (int i = 0; i < 4; i++) pal[i][3] = 255;
    if (f == D3DFMT_DXT1 && c0 <= c1) pal[3][3] = 0;
    for (int i = 0; i < 16; i++) {
        int s = (idx >> (2 * i)) & 3;
        out[i * 4 + 0] = (BYTE)pal[s][2]; out[i * 4 + 1] = (BYTE)pal[s][1]; out[i * 4 + 2] = (BYTE)pal[s][0]; out[i * 4 + 3] = (BYTE)pal[s][3];
    }
    if (f == D3DFMT_DXT3)
        for (int i = 0; i < 16; i++) out[i * 4 + 3] = (BYTE)(((b[i / 2] >> (4 * (i & 1))) & 15) * 17);
    if (f == D3DFMT_DXT5) {
        int a0 = b[0], a1 = b[1], ap[8];
        ap[0] = a0; ap[1] = a1;
        if (a0 > a1) for (int i = 2; i < 8; i++) ap[i] = ((8 - i) * a0 + (i - 1) * a1) / 7;
        else { for (int i = 2; i < 6; i++) ap[i] = ((6 - i) * a0 + (i - 1) * a1) / 5; ap[6] = 0; ap[7] = 255; }
        unsigned long long bits = 0;
        for (int i = 0; i < 6; i++) bits |= (unsigned long long)b[2 + i] << (8 * i);
        for (int i = 0; i < 16; i++) out[i * 4 + 3] = (BYTE)ap[(bits >> (3 * i)) & 7];
    }
}
static void tdxt_decode(D3DFORMAT f, const BYTE *blocks, int pitch, int w, int h, BYTE *bgra) {
    int bs = f == D3DFMT_DXT1 ? 8 : 16;
    BYTE px[64];
    for (int by = 0; by < h; by += 4)
        for (int bx = 0; bx < w; bx += 4) {
            tdxt_decode_block(f, blocks + (size_t)(by / 4) * pitch + (bx / 4) * bs, px);
            for (int y = 0; y < 4 && by + y < h; y++)
                for (int x = 0; x < 4 && bx + x < w; x++) memcpy(bgra + ((size_t)(by + y) * w + bx + x) * 4, px + (y * 4 + x) * 4, 4);
        }
}
/* Mean squared error per channel (RGB and A separately) and the largest absolute difference. */
static void tdxt_err(const BYTE *a, const BYTE *b, int n, double *mseRgb, double *mseA, int *maxRgb, int *maxA) {
    double s = 0, sa = 0; int m = 0, ma = 0;
    for (int i = 0; i < n; i++) {
        for (int k = 0; k < 3; k++) { int d = a[i * 4 + k] - b[i * 4 + k]; s += d * d; if (abs(d) > m) m = abs(d); }
        int d = a[i * 4 + 3] - b[i * 4 + 3]; sa += d * d; if (abs(d) > ma) ma = abs(d);
    }
    *mseRgb = s / (3.0 * n); *mseA = sa / n; *maxRgb = m; *maxA = ma;
}
