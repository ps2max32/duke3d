/* tmb2bank: Duke Nukem 3D's AdLib music instruments (D3DTIMBR.TMB) as a bank for
   maxsdk's MIDI synthesiser (mx/midi.h; the format of maxsdk's tools/sf2bank.c),
   so that the SPU2 plays the songs as the DOS game did on a Sound Blaster.

     cc -O2 -o tmb2bank tmb2bank.c nuked/opl3.c -lm
     tmb2bank <DUKE3D.GRP or D3DTIMBR.TMB> zones.txt out.bnk

   Each zone of zones.txt (an instrument and an OPL note) is one note recorded
   from an emulated OPL3 (Nuked OPL3, nuked/: LGPL-2.1), set up as Apogee's
   AdLib driver (AL_MIDI.C) sets up a voice for that timbre at full volume and
   velocity. A note sounding longer than 0.3 s gets a loop where its sound is
   settled, its decay taken out of the samples and put into the SPU2's
   envelope (an exponential decrease while held), and the release measured
   after a key off as the envelope's release. A zone plays the keys of its
   octave; the playing level (the driver's own curve of channel volume and
   velocity) is the game's: it writes the songs' velocities for this bank
   (ps2/ps2_adlib.c). Zones are recorded at full scale each; their
   attenuations make the levels the OPL's again. */

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nuked/opl3.h"

#define RATE 32000
#define WIN (RATE / 100) /* 10 ms */

static void die(const char *m) {
  fprintf(stderr, "tmb2bank: %s\n", m);
  exit(1);
}

/* ---- the timbres ------------------------------------------------------------- */

static uint8_t tmb[256 * 13];

static void read_timbres(const char *path) {
  FILE *f = fopen(path, "rb");
  if (!f)
    die("cannot open the GRP or TMB");
  fseek(f, 0, SEEK_END);
  long n = ftell(f);
  fseek(f, 0, SEEK_SET);
  uint8_t *d = malloc((size_t)n);
  if (!d || fread(d, 1, (size_t)n, f) != (size_t)n)
    die("cannot read the GRP or TMB");
  fclose(f);
  if (n == sizeof tmb) {
    memcpy(tmb, d, sizeof tmb);
    return;
  }
  if (n < 16 || memcmp(d, "KenSilverman", 12))
    die("neither a GRP nor a TMB");
  uint32_t files = (uint32_t)(d[12] | d[13] << 8 | d[14] << 16 | (uint32_t)d[15] << 24);
  uint64_t o = 16 + (uint64_t)files * 16;
  for (uint32_t i = 0; i < files && 16 + i * 16 + 16 <= (uint64_t)n; i++) {
    const uint8_t *e = d + 16 + i * 16;
    uint32_t size = (uint32_t)(e[12] | e[13] << 8 | e[14] << 16 | (uint32_t)e[15] << 24);
    if (!memcmp(e, "D3DTIMBR.TMB", 12) && size == sizeof tmb && o + size <= (uint64_t)n) {
      memcpy(tmb, d + o, sizeof tmb);
      free(d);
      return;
    }
    o += size;
  }
  die("no D3DTIMBR.TMB in the GRP");
}

/* ---- the OPL3, as AL_MIDI sets up a voice ------------------------------------------ */

/* AL_MIDI's note pitches (no fine tune): F-number of a semitone */
static const int note_fnum[12] = {0x157, 0x16b, 0x181, 0x198, 0x1b0, 0x1ca, 0x1e5, 0x202, 0x220, 0x241, 0x263, 0x287};

static double opl_freq(int fnum, int block) { return fnum * 49716.0 / (double)(1 << (20 - block)); }

/* AL_SetVoiceVolume's total level at velocity 127 and channel volume 127:
   slot 1 the carrier, slot 0 the modulator of an additive timbre */
static int full_level(const uint8_t *t, int slot) {
  int vl = 63 - (t[3] & 63);
  int vel = 127 + (int8_t)t[12];
  vel = vel > 127 ? 127 : vel < 0 ? 0 : vel;
  unsigned t1 = ((unsigned)vl * (unsigned)(vel + 0x80) * 127u) >> 15;
  if (slot == 1)
    return (int)(t1 ^ 63);
  return (int)(((127 * t1) >> 15) ^ 63);
}

static opl3_chip chip;
static void wr(int reg, int val) { OPL3_WriteReg(&chip, (uint16_t)reg, (uint8_t)val); }

/* channel 0 with the timbre, keyed on at the note */
static void voice_on(const uint8_t *t, int fnum, int block) {
  OPL3_Reset(&chip, RATE);
  wr(0x105, 1); /* OPL3 mode, both outputs at full level */
  wr(0x01, 0x20);
  wr(0x08, 0);
  wr(0xbd, 0); /* AL_MIDI's: tremolo 1 dB, vibrato 7 cents */
  wr(0x20, t[0]), wr(0x23, t[1]);
  wr(0x60, t[4]), wr(0x63, t[5]);
  wr(0x80, t[6]), wr(0x83, t[7]);
  wr(0xe0, t[8]), wr(0xe3, t[9]);
  wr(0x40, (t[10] & 1) ? ((t[2] & 0xc0) | full_level(t, 0)) : t[2]);
  wr(0x43, (t[3] & 0xc0) | full_level(t, 1));
  wr(0xc0, (t[10] & 0x0f) | 0x30);
  wr(0xa0, fnum & 0xff);
  wr(0xb0, 0x20 | block << 2 | fnum >> 8);
}

static void record(float *out, int n) {
  for (int i = 0; i < n; i++) {
    int16_t s[2];
    OPL3_GenerateResampled(&chip, s);
    out[i] = s[0];
  }
}

/* RMS in dB of n / WIN windows */
static int level_db(const float *x, int n, double *db) {
  int nw = n / WIN;
  for (int k = 0; k < nw; k++) {
    double e = 0;
    for (int i = 0; i < WIN; i++)
      e += (double)x[k * WIN + i] * x[k * WIN + i];
    db[k] = 10 * log10(e / WIN + 1e-9);
  }
  return nw;
}

static double lerp(const float *x, int n, double t) {
  int i = (int)floor(t);
  double f = t - i;
  if (i < 0)
    return x[0];
  if (i + 1 >= n)
    return x[n - 1];
  return x[i] * (1 - f) + x[i + 1] * f;
}

/* ---- SPU ADPCM: the encoder of maxsdk's ee/src/base/snd.c (mx_snd_encode) ----- */

static const int filt[5][2] = {{0, 0}, {60, 0}, {115, -52}, {98, -55}, {122, -60}};
static int clamp16(int v) { return v < -32768 ? -32768 : v > 32767 ? 32767 : v; }

static uint64_t try_block(const int16_t *x, int f, int sh, int *h1, int *h2, uint8_t *b) {
  int s1 = *h1, s2 = *h2, step = 1 << (12 - sh);
  uint64_t err = 0;
  memset(b + 2, 0, 14);
  for (int i = 0; i < 28; i++) {
    int pred = (s1 * filt[f][0] + s2 * filt[f][1] + 32) >> 6;
    int r = x[i] - pred;
    int q = (r + (r < 0 ? -step / 2 : step / 2)) / step;
    q = q < -8 ? -8 : q > 7 ? 7 : q;
    int d = clamp16(q * step + pred);
    err += (uint64_t)((x[i] - d) * (x[i] - d));
    s2 = s1, s1 = d;
    b[2 + i / 2] |= (uint8_t)((q & 15) << (i & 1 ? 4 : 0));
  }
  b[0] = (uint8_t)(f << 4 | sh);
  *h1 = s1, *h2 = s2;
  return err;
}

/* n samples (a multiple of 28) to n / 28 blocks; flags set by the caller */
static void encode(const int16_t *pcm, uint32_t n, uint8_t *out) {
  int h1 = 0, h2 = 0;
  for (uint32_t k = 0; k < n / 28; k++) {
    const int16_t *x = pcm + k * 28;
    uint64_t be = ~0ull;
    int b1 = 0, b2 = 0;
    uint8_t b[16];
    for (int f = 0; f < 5; f++) {
      int p1 = h1, p2 = h2, m = 0;
      for (int i = 0; i < 28; i++) {
        int r = x[i] - ((p1 * filt[f][0] + p2 * filt[f][1] + 32) >> 6);
        r = r < 0 ? -r : r;
        m = r > m ? r : m;
        p2 = p1, p1 = x[i];
      }
      int sh = 12;
      while (sh > 0 && (7 << (12 - sh)) < m)
        sh--;
      for (int s = sh; s >= 0 && s >= sh - 1; s--) {
        int t1 = h1, t2 = h2;
        uint64_t e = try_block(x, f, s, &t1, &t2, b);
        if (e < be) {
          be = e, b1 = t1, b2 = t2;
          memcpy(out + k * 16, b, 16);
        }
      }
    }
    h1 = b1, h2 = b2;
    out[k * 16 + 1] = 0;
  }
}

/* ---- the SPU2's envelope (as sf2bank: SPU2 Overview Manual 4.1) --------------- */

/* -exp, 1 -> 0.1 (20 dB), rate v (0 .. 127; the release rate is v / 4) */
static double t_exp_down(int v) { return 0.109 * pow(2, (v >> 2) - 10) * 8.0 / (8 - (v & 3)); }

static int best(int step, int max, double want) {
  int b = 0;
  double be = 1e30;
  for (int v = 0; v <= max; v += step) {
    double e = fabs(log(t_exp_down(v) / want));
    if (e < be)
      be = e, b = v;
  }
  return b;
}

/* attack and decay at once (the samples have them), held at full level or
   falling by hold dB a second, released by release dB a second */
static void envelope(double hold, double release, uint16_t *adsr1, uint16_t *adsr2) {
  int y = 0, sr = 0x7F; /* +lin, infinity: held */
  if (hold > 0.05)
    y = 6, sr = best(1, 127, 20 / hold);
  if (release < 0.5)
    release = 0.5;
  int rr = best(4, 124, 20 / release) >> 2;
  *adsr1 = (uint16_t)(0 << 8 | 0 << 4 | 15);
  *adsr2 = (uint16_t)(y << 13 | sr << 6 | 1 << 5 | rr);
}

/* ---- the zones ------------------------------------------------------------------- */

typedef struct {
  int patch, note;
  uint32_t offset, size, loop;
  double gain; /* the samples' level over the OPL's */
  uint16_t adsr1, adsr2;
} zone;

static zone *zones;
static int nzones;
static uint8_t *adpcm;
static size_t nadpcm;

static void make_zone(zone *z) {
  const uint8_t *t = tmb + 13 * z->patch;
  int note = z->note < 0 ? 0 : z->note > 95 ? 95 : z->note;
  int fnum = note_fnum[note % 12], block = note / 12;
  int n = 4 * RATE;
  float *src = malloc(sizeof(float) * (size_t)n);
  double db[4 * 100];
  voice_on(t, fnum, block);
  record(src, n);
  int nw = level_db(src, n, db);
  double peak = -1e9;
  for (int k = 0; k < nw; k++)
    peak = db[k] > peak ? db[k] : peak;

  /* the sounding part: to 50 dB below the peak */
  int end = nw;
  while (end > 1 && db[end - 1] < peak - 50)
    end--;
  int looped = end >= 30;
  double slope = 0; /* dB a window while held, after the attack */
  int settled = 0;
  if (looped) {
    /* a line through the second half; settled: from where the level is
       within 1.5 dB of it (at most 1 s) */
    int a = end / 2, m = end - a;
    double sx = 0, sy = 0, sxx = 0, sxy = 0;
    for (int k = a; k < end; k++)
      sx += k, sy += db[k], sxx += (double)k * k, sxy += k * db[k];
    slope = (m * sxy - sx * sy) / (m * sxx - sx * sx);
    double icpt = (sy - slope * sx) / m;
    if (slope > -0.005) /* an OPL envelope does not rise after its attack */
      slope = 0, icpt = sy / m;
    settled = end - 1;
    while (settled > 2 && fabs(db[settled - 1] - (icpt + slope * (settled - 1))) < 1.5)
      settled--;
    if (settled > 100)
      settled = 100;
    /* a fast decay (a drum) stays as recorded: taken out, it would raise the
       loop by too much */
    if (-slope * settled > 12)
      looped = 0, slope = 0;
  }

  float *pcm;
  int len, ls = -1;
  if (looped) {
    /* the decay taken out (the SPU2's envelope puts it back from the start) */
    for (int i = 0; i < n; i++)
      src[i] = (float)(src[i] * pow(10, -slope * ((double)i / WIN) / 20));
    /* the loop: whole periods, as long as the tremolo's or vibrato's cycle or
       50 ms, resampled a little to whole ADPCM blocks; its end crossfaded into
       what comes before its start */
    double period = RATE / opl_freq(fnum, block);
    double cycle = 0.05;
    if ((t[0] | t[1]) & 0x80)
      cycle = 13440.0 / 49716;
    else if ((t[0] | t[1]) & 0x40)
      cycle = 8192.0 / 49716;
    double lf = ceil(cycle * RATE / period) * period;
    int ll = (int)(lf / 28 + 0.5) * 28;
    if (ll < 28)
      ll = 28;
    ls = (settled * WIN + 27) / 28 * 28;
    if (ls < 28)
      ls = 28;
    len = ls + ll;
    pcm = malloc(sizeof(float) * (size_t)len);
    memcpy(pcm, src, sizeof(float) * (size_t)ls);
    double ratio = lf / ll;
    for (int i = 0; i < ll; i++)
      pcm[ls + i] = (float)lerp(src, n, ls + i * ratio);
    int x = ll / 2 < WIN ? ll / 2 : WIN;
    for (int i = ll - x; i < ll; i++) {
      double w = (double)(i - (ll - x) + 1) / x;
      pcm[ls + i] = (float)((1 - w) * pcm[ls + i] + w * lerp(src, n, ls - (ll - i) * ratio));
    }
  } else {
    len = (end * WIN + 27) / 28 * 28;
    if (len > n)
      len = n / 28 * 28;
    pcm = malloc(sizeof(float) * (size_t)len);
    memcpy(pcm, src, sizeof(float) * (size_t)len);
  }

  /* the release: a key off once settled (or at once), the time from 3 to 23 dB
     below the level before it */
  voice_on(t, fnum, block);
  int on = looped ? (ls < RATE / 4 ? ls : RATE / 4) : RATE / 50;
  record(src, on);
  double before;
  {
    int w = on < WIN ? on : WIN;
    double e = 0;
    for (int i = on - w; i < on; i++)
      e += (double)src[i] * src[i];
    before = 10 * log10(e / w + 1e-9);
  }
  wr(0xb0, block << 2 | fnum >> 8);
  record(src, 2 * RATE);
  nw = level_db(src, 2 * RATE, db);
  int a = -1, b = -1;
  for (int k = 0; k < nw; k++) {
    if (a < 0 && db[k] < before - 3)
      a = k;
    if (b < 0 && db[k] < before - 23)
      b = k;
  }
  double release;
  if (a < 0)
    release = 0;
  else if (b > a)
    release = 20.0 / ((b - a) * 0.01);
  else if (nw - 1 > a)
    release = (before - 3 - db[nw - 1]) / ((nw - 1 - a) * 0.01);
  else
    release = 2000;
  envelope(looped ? -slope * 100 : 0, release, &z->adsr1, &z->adsr2);
  free(src);

  /* to full scale, then ADPCM */
  double m = 1;
  for (int i = 0; i < len; i++)
    m = fabs(pcm[i]) > m ? fabs(pcm[i]) : m;
  z->gain = 30000 / m;
  int16_t *s16 = malloc(sizeof(int16_t) * (size_t)len);
  for (int i = 0; i < len; i++)
    s16[i] = (int16_t)clamp16((int)lrint(pcm[i] * z->gain));
  uint32_t bytes = (uint32_t)len / 28 * 16;
  adpcm = realloc(adpcm, nadpcm + bytes);
  uint8_t *out = adpcm + nadpcm;
  encode(s16, (uint32_t)len, out);
  if (looped) {
    out[ls / 28 * 16 + 1] |= 4; /* loop start */
    out[bytes - 16 + 1] |= 3;   /* loop end, repeat */
  } else {
    out[bytes - 16 + 1] |= 1; /* end */
  }
  z->offset = (uint32_t)nadpcm, z->size = bytes, z->loop = looped;
  nadpcm += bytes;
  free(pcm), free(s16);
}

/* ---- the bank --------------------------------------------------------------------- */

static void put16(FILE *f, unsigned v) { fputc(v & 255, f), fputc(v >> 8 & 255, f); }
static void put32(FILE *f, uint32_t v) { put16(f, v & 0xFFFF), put16(f, v >> 16); }

typedef struct {
  uint8_t keylo, keyhi;
  uint16_t sample;
  uint8_t root;
  int16_t tune, scale;
  uint16_t atten, adsr1, adsr2;
} bzone;

static int cmp_zone(const void *a, const void *b) {
  const zone *x = a, *y = b;
  return x->patch != y->patch ? x->patch - y->patch : x->note - y->note;
}

int main(int argc, char **argv) {
  if (argc != 4) {
    fprintf(stderr, "usage: tmb2bank <DUKE3D.GRP or D3DTIMBR.TMB> zones.txt out.bnk\n");
    return 64;
  }
  read_timbres(argv[1]);
  FILE *f = fopen(argv[2], "r");
  if (!f)
    die("cannot open the zone list");
  char line[256];
  while (fgets(line, sizeof line, f)) {
    int p, nt;
    if (line[0] == '#' || sscanf(line, "%d %d", &p, &nt) != 2)
      continue;
    if (p < 0 || p > 255)
      die("an instrument out of 0 .. 255");
    zones = realloc(zones, sizeof *zones * (size_t)(nzones + 1));
    memset(&zones[nzones], 0, sizeof *zones);
    zones[nzones].patch = p, zones[nzones].note = nt;
    nzones++;
  }
  fclose(f);
  if (!nzones)
    die("no zones");
  qsort(zones, (size_t)nzones, sizeof *zones, cmp_zone);
  double least = 1e30;
  for (int i = 0; i < nzones; i++) {
    make_zone(&zones[i]);
    least = zones[i].gain < least ? zones[i].gain : least;
  }

  /* presets: a program's zones (each its octave of keys, the gaps split
     between them), the drums' (bank 128: a key its own timbre, at its pitch) */
  uint16_t pbank[129], pprog[129], pzone[129], pn[129];
  int npresets = 0;
  bzone *bz = calloc((size_t)(unsigned)nzones, sizeof *bz);
  int nbz = 0;
  for (int i = 0; i < nzones;) {
    int p = zones[i].patch, j = i;
    while (j < nzones && zones[j].patch == p)
      j++;
    int drums = p >= 128;
    if (!drums || !npresets || pbank[npresets - 1] != 128) {
      pbank[npresets] = (uint16_t)(drums ? 128 : 0), pprog[npresets] = (uint16_t)(drums ? 0 : p);
      pzone[npresets] = (uint16_t)nbz, pn[npresets] = 0;
      npresets++;
    }
    int transpose = (int8_t)tmb[13 * p + 11];
    for (int k = i; k < (drums ? i + 1 : j); k++) {
      zone *z = &zones[k];
      bzone *b = &bz[nbz++];
      b->sample = (uint16_t)k;
      b->atten = (uint16_t)lrint(500 * log10(z->gain / least)); /* centibels, 0.4 of them count */
      b->adsr1 = z->adsr1, b->adsr2 = z->adsr2;
      if (drums) {
        b->keylo = b->keyhi = (uint8_t)(p - 128), b->root = (uint8_t)(p - 128), b->scale = 0, b->tune = 0;
      } else {
        /* AL_MIDI plays key + transpose - 12 */
        int rootkey = z->note - transpose + 12;
        int lo = k == i ? 0 : (zones[k - 1].note - transpose + 12 + rootkey + 1) / 2;
        int hi = k == j - 1 ? 127 : (rootkey + zones[k + 1].note - transpose + 12 - 1) / 2;
        lo = lo < 0 ? 0 : lo, hi = hi > 127 ? 127 : hi;
        int root = rootkey < 0 ? 0 : rootkey > 127 ? 127 : rootkey;
        b->keylo = (uint8_t)lo, b->keyhi = (uint8_t)hi, b->root = (uint8_t)root;
        b->scale = 100, b->tune = (int16_t)((root - rootkey) * 100);
      }
      pn[npresets - 1]++;
    }
    i = j;
  }

  /* MXGM, version 1: head, samples, presets, zones, then the ADPCM (64-byte aligned) */
  uint32_t at = 32 + (uint32_t)nzones * 16 + (uint32_t)npresets * 8 + (uint32_t)nbz * 20;
  uint32_t data = (at + 63) & ~63u;
  f = fopen(argv[3], "wb");
  if (!f)
    die("cannot write the bank");
  fwrite("MXGM", 1, 4, f);
  put32(f, 1);
  put32(f, (uint32_t)nzones), put32(f, (uint32_t)npresets), put32(f, (uint32_t)nbz);
  put32(f, (uint32_t)nadpcm), put32(f, data), put32(f, 0);
  for (int i = 0; i < nzones; i++)
    put32(f, zones[i].offset), put32(f, zones[i].size), put32(f, RATE), put32(f, zones[i].loop);
  for (int i = 0; i < npresets; i++)
    put16(f, pbank[i]), put16(f, pprog[i]), put16(f, pzone[i]), put16(f, pn[i]);
  for (int i = 0; i < nbz; i++) {
    bzone *b = &bz[i];
    fputc(b->keylo, f), fputc(b->keyhi, f), fputc(0, f), fputc(127, f);
    put16(f, b->sample), fputc(b->root, f), fputc(0, f);
    put16(f, (uint16_t)b->tune), put16(f, (uint16_t)b->scale), put16(f, 0);
    put16(f, b->atten), put16(f, b->adsr1), put16(f, b->adsr2);
  }
  for (; at < data; at++)
    fputc(0, f);
  fwrite(adpcm, 1, nadpcm, f);
  fclose(f);
  printf("tmb2bank: %d zones, %d presets, %zu bytes of ADPCM\n", nzones, npresets, nadpcm);
  return 0;
}
