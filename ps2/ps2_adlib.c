/* ps2_adlib.c: a song for the AdLib bank (adlib.bnk, made by ps2/adlib/tmb2bank.c
   from the game's D3DTIMBR.TMB), so that maxsdk's MIDI player (mx/midi.h, a
   General MIDI synthesiser) plays it as Apogee's AdLib driver did on a Sound
   Blaster. The song's bytes are changed in place, none added or taken away:

   - EMIDI's tracks: those of the Sound Blaster (card 4) in place of General
     MIDI's (card 0), which the player takes;
   - the levels: the driver set a note's level once from the channel's volume,
     the velocity and the timbre's own level (an OPL total level, 0.75 dB a
     step) and panned with a sine law; the player's are squares of volume and
     velocity, its pan linear. Each note's velocity is set to give the
     driver's level with the channel's volume at that time (the song is
     followed once, its loops not repeated);
   - what the driver did not do: expression (11) and the sustain pedal (64)
     are set to none, the drums are not panned. */

#include <math.h>
#include <string.h>
#include "ps2_adlib.h"

static unsigned be(const unsigned char *p, int n) {
  unsigned v = 0;
  while (n--)
    v = v << 8 | *p++;
  return v;
}

typedef struct {
  unsigned char *p, *end;
  unsigned long time; /* of the next event */
  unsigned char running, active;
  unsigned char include, program, volume; /* EMIDI's, as the player reads them */
} track;

static unsigned vlq(track *t) {
  unsigned v = 0;
  for (int i = 0; i < 4 && t->p < t->end; i++) {
    int b = *t->p++;
    v = v << 7 | (unsigned)(b & 127);
    if (b < 128)
      break;
  }
  return v;
}

/* the next event: its status (-1 at the end); the data bytes at d (none for a
   meta or system event, whose type is *meta) */
static int event(track *t, unsigned char **d, int *meta) {
  if (t->p >= t->end)
    return -1;
  int s = *t->p++;
  *meta = -1;
  if (s == 0xFF) {
    *meta = t->p < t->end ? *t->p++ : 0;
    unsigned n = vlq(t);
    t->p += n < (unsigned)(t->end - t->p) ? n : (unsigned)(t->end - t->p);
    return s;
  }
  if (s >= 0xF0) {
    unsigned n = vlq(t);
    t->p += n < (unsigned)(t->end - t->p) ? n : (unsigned)(t->end - t->p);
    return s;
  }
  if (s & 0x80)
    t->running = (unsigned char)s;
  else {
    s = t->running;
    t->p--;
    if (!s)
      return -1;
  }
  *d = t->p;
  t->p += (s & 0xE0) == 0xC0 ? 1 : 2;
  if (t->p > t->end)
    return -1;
  return s;
}

/* the level of the AdLib driver's note (AL_SetVoiceVolume), dB under the
   timbre at velocity 127 and volume 127 (the bank's recording) */
static float al_level(const unsigned char *tim, int vel, int vol) {
  int vl = 63 - (tim[3] & 63);
  int v = vel + (signed char)tim[12], vf = 127 + (signed char)tim[12];
  v = v > 127 ? 127 : v < 0 ? 0 : v;
  vf = vf > 127 ? 127 : vf < 0 ? 0 : vf;
  int tl = 63 - (int)(((unsigned)vl * (unsigned)(v + 128) * (unsigned)vol) >> 15);
  int full = 63 - (int)(((unsigned)vl * (unsigned)(vf + 128) * 127u) >> 15);
  return -0.75f * (float)(tl - full);
}

/* the driver's pan (OPL3 sine law, centre 0.707 a side) over the player's
   (linear, centre 1 a side), as the sum of both sides, dB */
static float pan_level(int pan) {
  const float pi = 3.14159265f;
  int d = pan << 1;
  float al = (sinf((float)(d ^ 255) * pi / 512) + sinf((float)d * pi / 512)) / 1.41421f;
  int x = (pan - 64) * 125;
  float l = x > 0 ? (float)(8000 - x) / 8000 : 1, r = x < 0 ? (float)(8000 + x) / 8000 : 1;
  return 20 * log10f(al / ((l + r) / 2));
}

static int velocity(const unsigned char *tmb, int ch, int key, int vel, int program, int alvol, int vol,
                    int pan) {
  const unsigned char *tim = tmb + 13 * ((ch == 9 ? key + 128 : program) & 255);
  if ((tim[3] & 63) == 63 || !alvol || !vol)
    return 1;
  float want = al_level(tim, vel, alvol);
  if (ch != 9)
    want += pan_level(pan);
  /* the player: (velocity / 127)^2 (volume / 127)^2; where that cannot reach
     the driver's level (a channel at a low volume: 0.1 % of the notes) it stays
     at 127 */
  float v = 127.f * powf(10.f, (want - 40.f * log10f((float)vol / 127.f)) / 40.f);
  int r = (int)(v + 0.5f);
  return r < 1 ? 1 : r > 127 ? 127 : r;
}

#define TRACKS 64

int ps2_adlib_song(unsigned char *smf, unsigned size, const unsigned char *tmb) {
  if (size < 14 || memcmp(smf, "MThd", 4))
    return -1;
  unsigned hl = be(smf + 4, 4);
  if (hl < 6 || 8 + hl > size)
    return -1;
  int n = (int)be(smf + 10, 2);
  static track tr[TRACKS];
  int nt = 0;
  unsigned char *p = smf + 8 + hl, *end = smf + size;
  while (nt < n && nt < TRACKS && end - p >= 8) {
    unsigned len = be(p + 4, 4);
    unsigned char *d = p + 8;
    if (len > (unsigned)(end - d))
      len = (unsigned)(end - d);
    if (!memcmp(p, "MTrk", 4)) {
      memset(&tr[nt], 0, sizeof tr[nt]);
      tr[nt].p = d, tr[nt].end = d + len;
      nt++;
    }
    p = d + len;
  }

  /* the cards; then what the player makes of each track (its track_scan) */
  for (int i = 0; i < nt; i++) {
    track t = tr[i];
    unsigned char *d;
    int meta, s, found = 0;
    tr[i].include = 1;
    vlq(&t);
    while ((s = event(&t, &d, &meta)) >= 0 && !(s == 0xFF && meta == 0x2F)) {
      if ((s & 0xF0) == 0xB0 && (d[0] == 110 || d[0] == 111)) {
        if (d[1] == 0)
          d[1] = 126; /* General MIDI: a card nobody has */
        else if (d[1] == 4)
          d[1] = 0; /* the Sound Blaster: the player's */
        int ours = d[1] == 127 || d[1] == 0;
        if (d[0] == 110 && ours)
          found = 1, tr[i].include = 1;
        else if (d[0] == 110 && !found)
          found = 1, tr[i].include = 0;
        else if (d[0] == 111 && ours)
          tr[i].include = 0;
      } else if ((s & 0xF0) == 0xB0 && d[0] == 112)
        tr[i].program = 1;
      else if ((s & 0xF0) == 0xB0 && d[0] == 113)
        tr[i].volume = 1;
      vlq(&t);
    }
  }

  /* the song once through: tracks in order within a tick, as the player */
  unsigned char program[16], alvol[16], vol[16], pan[16];
  for (int c = 0; c < 16; c++)
    program[c] = 0, alvol[c] = 90, vol[c] = 100, pan[c] = 64; /* the driver's 90, the player's 100 */
  for (int i = 0; i < nt; i++) {
    tr[i].active = tr[i].include;
    tr[i].time = vlq(&tr[i]);
  }
  for (;;) {
    unsigned long now = ~0ul;
    for (int i = 0; i < nt; i++)
      if (tr[i].active && tr[i].time < now)
        now = tr[i].time;
    if (now == ~0ul)
      break;
    for (int i = 0; i < nt; i++) {
      track *t = &tr[i];
      while (t->active && t->time == now) {
        unsigned char *d;
        int meta, s = event(t, &d, &meta);
        if (s < 0 || (s == 0xFF && meta == 0x2F)) {
          t->active = 0;
          break;
        }
        int ch = s & 15;
        switch (s & 0xF0) {
        case 0x90:
          if (d[1])
            d[1] = (unsigned char)velocity(tmb, ch, d[0], d[1], program[ch], alvol[ch], vol[ch], pan[ch]);
          break;
        case 0xB0:
          if ((d[0] == 7 && !t->volume) || d[0] == 113)
            alvol[ch] = vol[ch] = d[1];
          else if (d[0] == 112)
            program[ch] = d[1];
          else if (d[0] == 10)
            pan[ch] = ch == 9 ? (d[1] = 64) : d[1];
          else if (d[0] == 11)
            d[1] = 127;
          else if (d[0] == 64)
            d[1] = 0;
          else if (d[0] == 121) {
            vol[ch] = 100, pan[ch] = 64;
            for (int c = 0; c < 16; c++) /* the driver resets all its channels */
              alvol[c] = 90;
          }
          break;
        case 0xC0:
          if (!t->program)
            program[ch] = d[0];
          break;
        }
        t->time += vlq(t);
      }
    }
  }
  return 0;
}
