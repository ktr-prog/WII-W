/* DSP-ADPCM encoder for sndshrink.py.
   stdin : u32 sample count n, u32 loop start (or 0xFFFFFFFF), then n s16 samples (native endian)
   stdout: 16 s16 coefs, u16 ps, u16 lps, s16 lyn1, s16 lyn2 (native), then the ADPCM bytes
   Coefficients: least-squares 2nd-order predictors per 14-sample frame, clustered to 8 (k-means).
   Each frame then tries all 8 predictors and the scales around the minimum that fits. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdint.h>

static int clamp16(int v) { return v < -32768 ? -32768 : v > 32767 ? 32767 : v; }

/* encode one frame of up to 14 samples; returns squared error, writes 8 bytes, updates history */
static double enc_frame(const int16_t *s, int cnt, const int c[2], int sc, int *h1, int *h2, uint8_t *out, int ci, int write)
{
	int y1 = *h1, y2 = *h2, i;
	double err = 0;
	uint8_t b[8];
	memset(b, 0, 8);
	b[0] = (uint8_t)((ci << 4) | sc);
	for (i = 0; i < 14; i++) {
		int x = i < cnt ? s[i] : 0;
		int pred = (c[0] * y1 + c[1] * y2 + 1024) >> 11;
		int d = x - pred, q;
		/* nearest nibble: q * 2^sc ~ d */
		double qf = (double)d / (double)(1 << sc);
		q = (int)lrint(qf);
		if (q > 7) q = 7;
		if (q < -8) q = -8;
		{
			int dec = clamp16(((q << sc) << 11) + 1024 + c[0] * y1 + c[1] * y2 >> 11);
			if (i < cnt) err += (double)(x - dec) * (x - dec);
			y2 = y1; y1 = dec;
		}
		b[1 + i / 2] |= (uint8_t)((q & 15) << (i & 1 ? 0 : 4));
	}
	if (write) { memcpy(out, b, 8); *h1 = y1; *h2 = y2; }
	return err;
}

int main(void)
{
	uint32_t n, ls;
	int16_t *s;
	int nf, f, i, k, it;
	double (*pc)[2];
	double cen[8][2];
	int coef[8][2];
	uint8_t *out;
	int h1 = 0, h2 = 0, lyn1 = 0, lyn2 = 0, lps = 0;
	if (fread(&n, 4, 1, stdin) != 1 || fread(&ls, 4, 1, stdin) != 1) return 1;
	s = calloc(n + 28, 2);
	if (fread(s, 2, n, stdin) != n) return 1;
	nf = (n + 13) / 14;
	pc = calloc(nf, sizeof *pc);
	/* per-frame least-squares predictor (using previous two input samples as history) */
	for (f = 0; f < nf; f++) {
		double r11 = 0, r12 = 0, r22 = 0, p1 = 0, p2 = 0, det;
		for (i = 0; i < 14; i++) {
			int j = f * 14 + i;
			double x = j < (int)n ? s[j] : 0, a = j > 0 ? s[j - 1] : 0, b2 = j > 1 ? s[j - 2] : 0;
			r11 += a * a; r12 += a * b2; r22 += b2 * b2; p1 += x * a; p2 += x * b2;
		}
		det = r11 * r22 - r12 * r12;
		if (fabs(det) < 1e-3) { pc[f][0] = r11 > 1e-3 ? p1 / r11 : 0; pc[f][1] = 0; }
		else { pc[f][0] = (p1 * r22 - p2 * r12) / det; pc[f][1] = (p2 * r11 - p1 * r12) / det; }
		for (k = 0; k < 2; k++) { if (pc[f][k] > 1.99) pc[f][k] = 1.99; if (pc[f][k] < -1.99) pc[f][k] = -1.99; }
	}
	/* k-means into 8 predictors, seeded with common ones */
	{
		static const double seed[8][2] = { {0,0},{1,0},{1.9,-0.92},{1.5,-0.6},{0.9,0},{1.75,-0.8},{1.2,-0.3},{0.5,0} };
		memcpy(cen, seed, sizeof cen);
	}
	for (it = 0; it < 20; it++) {
		double acc[8][3];
		memset(acc, 0, sizeof acc);
		for (f = 0; f < nf; f++) {
			int best = 0; double bd = 1e30;
			for (k = 0; k < 8; k++) {
				double dx = pc[f][0] - cen[k][0], dy = pc[f][1] - cen[k][1], dd = dx * dx + dy * dy;
				if (dd < bd) { bd = dd; best = k; }
			}
			acc[best][0] += pc[f][0]; acc[best][1] += pc[f][1]; acc[best][2] += 1;
		}
		for (k = 0; k < 8; k++) if (acc[k][2] > 0) { cen[k][0] = acc[k][0] / acc[k][2]; cen[k][1] = acc[k][1] / acc[k][2]; }
	}
	for (k = 0; k < 8; k++) {
		coef[k][0] = (int)lrint(cen[k][0] * 2048); coef[k][1] = (int)lrint(cen[k][1] * 2048);
		if (coef[k][0] > 32767) coef[k][0] = 32767; if (coef[k][0] < -32768) coef[k][0] = -32768;
		if (coef[k][1] > 32767) coef[k][1] = 32767; if (coef[k][1] < -32768) coef[k][1] = -32768;
	}
	out = calloc(nf, 8);
	for (f = 0; f < nf; f++) {
		int cnt = (int)n - f * 14 < 14 ? (int)n - f * 14 : 14;
		int bc = 0, bs = 0; double be = 1e300;
		if (ls != 0xFFFFFFFFu && (uint32_t)(f * 14) <= ls && ls < (uint32_t)(f * 14 + 14)) {
			/* history at the loop start comes from the samples decoded so far */
		}
		for (k = 0; k < 8; k++) {
			for (i = 0; i <= 12; i++) {
				int a = h1, b2 = h2;
				double e = enc_frame(s + f * 14, cnt, coef[k], i, &a, &b2, 0, k, 0);
				if (e < be) { be = e; bc = k; bs = i; }
			}
		}
		{
			/* track decoded samples for the loop context */
			int y1 = h1, y2 = h2;
			uint8_t *o = out + f * 8;
			enc_frame(s + f * 14, cnt, coef[bc], bs, &h1, &h2, o, bc, 1);
			if (ls != 0xFFFFFFFFu && (uint32_t)(f * 14) <= ls && ls < (uint32_t)(f * 14 + 14)) {
				int j, d1 = y1, d2 = y2, sc = o[0] & 15, ci = o[0] >> 4;
				lps = o[0];
				for (j = 0; j < (int)(ls - f * 14); j++) {
					int q = (o[1 + j / 2] >> (j & 1 ? 0 : 4)) & 15;
					int dec;
					if (q >= 8) q -= 16;
					dec = clamp16(((q << sc) << 11) + 1024 + coef[ci][0] * d1 + coef[ci][1] * d2 >> 11);
					d2 = d1; d1 = dec;
				}
				lyn1 = d1; lyn2 = d2;
			}
		}
	}
	{
		int16_t hdr[20];
		for (k = 0; k < 8; k++) { hdr[k * 2] = (int16_t)coef[k][0]; hdr[k * 2 + 1] = (int16_t)coef[k][1]; }
		hdr[16] = out[0]; hdr[17] = (int16_t)lps; hdr[18] = (int16_t)lyn1; hdr[19] = (int16_t)lyn2;
		fwrite(hdr, 2, 20, stdout);
	}
	fwrite(out, 8, nf, stdout);
	return 0;
}
