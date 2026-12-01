/* ps2_fx.c: JFAudioLib's sound effects (fx_man.h) on the SPU2's voices, in
   place of its mixer (fx_man.c, multivoc.c), as Quake's: maxsdk's channels
   (mx/snd.h, mxsnd on the IOP). A sound (VOC or WAV, 8 or 16 bits) is SPU
   ADPCM at its own rate, encoded when it first plays and kept in EE memory;
   it is copied into SPU RAM when it plays and is not there, those used
   longest ago leaving it when it is full. The volumes, pan and priorities
   are multivoc.c's: its pan table, a voice taken from one of a lower
   priority. The game's callback (a sound ended or was stopped) is called
   from ps2_fx_pump, once a frame, as the channels end. */

#include <mx/debug.h>
#include <mx/snd.h>
#include <stdlib.h>
#include <string.h>
#include "fx_man.h"
#include "pitch.h"

#define SLOTS 24      /* the voices the music leaves (mx/midi.h) */
#define MAXVOLUME 63  /* multivoc.c's MV_MaxVolume */
#define PANS 32       /* MV_NumPanPositions */

int FX_ErrorCode = FX_Ok;

/* ---- sounds ------------------------------------------------------------------ */

struct sound {
  struct sound *next;
  u32 key, len;
  int loop;
  u32 rate;
  u8 *adpcm; /* EE memory: SPU RAM's copy is made again from it */
  u32 bytes;
  struct mx_snd_sample s;
  u32 used; /* the play count when last played */
};

#define HASH 256
static struct sound *sounds[HASH];
static u32 plays;

static u32 key_of(const u8 *p, u32 len) {
  u32 h = 2166136261u ^ len;
  u32 n = len < 512 ? len : 512;
  for (u32 i = 0; i < n; i++)
    h = (h ^ p[i]) * 16777619u;
  for (u32 i = 512; i < len; i += 61)
    h = (h ^ p[i]) * 16777619u;
  return h;
}

static u32 rd16(const u8 *p) { return (u32)p[0] | (u32)p[1] << 8; }
static u32 rd24(const u8 *p) { return rd16(p) | (u32)p[2] << 16; }
static u32 rd32(const u8 *p) { return rd16(p) | rd16(p + 2) << 16; }

/* samples of 8 (unsigned) or 16 bits, 1 or 2 channels, to 16-bit mono at
   out (n of them, out may be 0 to count) */
static u32 pcm_put(s16 *out, const u8 *d, u32 bytes, int bits, int channels) {
  u32 step = (u32)(bits / 8 * channels), n = step ? bytes / step : 0;
  if (out)
    for (u32 i = 0; i < n; i++, d += step) {
      int a = bits == 8 ? (d[0] - 128) << 8 : (s16)rd16(d);
      if (channels == 2)
        a = (a + (bits == 8 ? (d[1] - 128) << 8 : (s16)rd16(d + 2))) / 2;
      out[i] = (s16)a;
    }
  return n;
}

/* a VOC's blocks (multivoc.c's MV_GetNextVOCBlock: sound data, continued,
   silence, extended, new format; repeats played once) to 16-bit mono */
static u32 voc_decode(const u8 *p, u32 len, s16 *out, u32 *rate) {
  u32 o = len > 22 ? rd16(p + 20) : len, n = 0;
  int bits = 8, channels = 1, ext = 0;
  *rate = 11025;
  while (o + 4 <= len && p[o]) {
    int type = p[o];
    u32 size = rd24(p + o + 1);
    const u8 *d = p + o + 4;
    if (o + 4 + size > len)
      size = len - o - 4;
    o += 4 + size;
    switch (type) {
    case 1: /* sound data: a time constant and packing (0: 8-bit PCM) */
      if (size < 2 || d[1] != 0)
        break;
      if (!ext)
        *rate = 1000000 / (256 - d[0]), bits = 8, channels = 1;
      ext = 0;
      n += pcm_put(out ? out + n : 0, d + 2, size - 2, bits, channels);
      break;
    case 2: /* more of the same */
      n += pcm_put(out ? out + n : 0, d, size, bits, channels);
      break;
    case 3: /* silence */
      if (size >= 3) {
        u32 k = rd16(d) + 1;
        if (out)
          memset(out + n, 0, k * 2);
        n += k;
      }
      break;
    case 8: /* extended: the next block's rate and channels */
      if (size >= 4) {
        channels = d[3] ? 2 : 1, bits = 8, ext = 1;
        *rate = 256000000u / (65536 - rd16(d)) / (u32)channels;
      }
      break;
    case 9: /* new format: rate, bits, channels, codec (0 8-bit, 4 16-bit) */
      if (size >= 12 && (rd16(d + 6) == 0 || rd16(d + 6) == 4)) {
        *rate = rd32(d), bits = d[4], channels = d[5];
        if ((bits == 8 || bits == 16) && (channels == 1 || channels == 2))
          n += pcm_put(out ? out + n : 0, d + 12, size - 12, bits, channels);
      }
      break;
    default: /* text, repeats, ... */
      break;
    }
  }
  return n;
}

static u32 wav_decode(const u8 *p, u32 len, s16 *out, u32 *rate) {
  int bits = 0, channels = 0;
  for (u32 o = 12; o + 8 <= len;) {
    u32 size = rd32(p + o + 4);
    const u8 *d = p + o + 8;
    if (size > len - o - 8)
      size = len - o - 8;
    if (!memcmp(p + o, "fmt ", 4) && size >= 16 && rd16(d) == 1)
      channels = (int)rd16(d + 2), *rate = rd32(d + 4), bits = (int)rd16(d + 14);
    else if (!memcmp(p + o, "data", 4) && (bits == 8 || bits == 16) && (channels == 1 || channels == 2))
      return pcm_put(out, d, size, bits, channels);
    o += 8 + size + (size & 1);
  }
  return 0;
}

static u32 decode(const u8 *p, u32 len, s16 *out, u32 *rate) {
  if (len > 26 && !memcmp(p, "Creative Voice File", 19))
    return voc_decode(p, len, out, rate);
  if (len > 44 && !memcmp(p, "RIFF", 4) && !memcmp(p + 8, "WAVE", 4))
    return wav_decode(p, len, out, rate);
  return 0;
}

static int in_use(const struct sound *s);

/* SPU RAM for s: the sounds used longest ago leave it while it is full */
static int spu_load(struct sound *s) {
  for (;;) {
    if (mx_snd_load(&s->s, s->adpcm, s->bytes, s->rate) == 0)
      return 0;
    struct sound *old = 0;
    for (int h = 0; h < HASH; h++)
      for (struct sound *t = sounds[h]; t; t = t->next)
        if (t->s.spu && t != s && !in_use(t) && (!old || t->used < old->used))
          old = t;
    if (!old)
      return -1;
    mx_snd_free(&old->s);
  }
}

/* the sound of ptr, in SPU RAM: 0 when it is not one or does not fit */
static struct sound *sound_get(const u8 *ptr, u32 len, int loop) {
  u32 key = key_of(ptr, len);
  struct sound **b = &sounds[key % HASH], *s;
  for (s = *b; s; s = s->next)
    if (s->key == key && s->len == len && s->loop == loop)
      break;
  if (!s) {
    u32 rate, n = decode(ptr, len, 0, &rate);
    if (!n || rate < 1000 || rate > 4 * MX_SND_RATE)
      return 0;
    s16 *pcm = malloc(n * 2);
    s = calloc(1, sizeof *s);
    u8 *a = malloc(MX_SND_ADPCM_SIZE(n));
    if (!pcm || !s || !a) {
      free(pcm), free(s), free(a);
      return 0;
    }
    decode(ptr, len, pcm, &rate);
    s->bytes = mx_snd_encode(pcm, n, a, loop);
    free(pcm);
    s->key = key, s->len = len, s->loop = loop, s->rate = rate, s->adpcm = a;
    s->next = *b, *b = s;
  }
  if (s->s.spu && mx_snd_lost(&s->s) && mx_snd_reload(&s->s, s->adpcm) < 0)
    mx_snd_free(&s->s);
  if (!s->s.spu && spu_load(s) < 0)
    return 0;
  s->used = ++plays;
  return s;
}

/* the music's bank of a song wants SPU RAM: every sound not playing leaves it */
void ps2_fx_spu_free(void) {
  for (int h = 0; h < HASH; h++)
    for (struct sound *t = sounds[h]; t; t = t->next)
      if (t->s.spu && !in_use(t))
        mx_snd_free(&t->s);
}

/* ---- voices ------------------------------------------------------------------- */

struct slot {
  int handle, ch, priority, paused;
  unsigned int callbackval;
  struct sound *s;
  u32 rate;
  int left, right; /* 0 .. 255 */
};
static struct slot slot[SLOTS];
static int nslots = 8, handles, installed, volume = 255, reverse;
static void (*callback)(unsigned int);
static unsigned char pan_l[PANS][MAXVOLUME + 1], pan_r[PANS][MAXVOLUME + 1];

static int in_use(const struct sound *s) {
  for (int i = 0; i < nslots; i++)
    if (slot[i].handle && slot[i].s == s)
      return 1;
  return 0;
}

/* multivoc.c's MV_CalcPanTable */
static void pan_table(void) {
  int half = PANS / 2;
  for (int d = 0; d <= MAXVOLUME; d++) {
    int level = (255 * (MAXVOLUME - d)) / MAXVOLUME;
    for (int a = 0; a <= half / 2; a++) {
      int ramp = level - ((level * a) / (PANS / 4));
      pan_l[a][d] = (unsigned char)ramp, pan_l[half - a][d] = (unsigned char)ramp;
      pan_l[half + a][d] = (unsigned char)level, pan_l[PANS - 1 - a][d] = (unsigned char)level;
      pan_r[a][d] = (unsigned char)level, pan_r[half - a][d] = (unsigned char)level;
      pan_r[half + a][d] = (unsigned char)ramp, pan_r[PANS - 1 - a][d] = (unsigned char)ramp;
    }
  }
}

/* multivoc.c's 3D: the angle (0 .. 31) and distance (0 .. 255) to volumes */
static void pan3d(int angle, int distance, int *left, int *right) {
  if (distance < 0)
    distance = -distance, angle += PANS / 2;
  int v = ((distance < 0 ? 0 : distance > 255 ? 255 : distance) * (MAXVOLUME + 1)) >> 8;
  angle &= PANS - 1;
  *left = pan_l[angle][v], *right = pan_r[angle][v];
}

static int mxvol(int level) {
  level = level < 0 ? 0 : level > 255 ? 255 : level;
  return level * volume * MX_SND_VOL_MAX / (255 * 255);
}

static void slot_volume(struct slot *v) {
  int l = v->paused ? 0 : mxvol(v->left), r = v->paused ? 0 : mxvol(v->right);
  if (reverse)
    l ^= r, r ^= l, l ^= r;
  mx_snd_ch_set(v->ch, v->rate, l, r);
}

static struct slot *slot_of(int handle) {
  if (handle <= 0)
    return 0;
  for (int i = 0; i < nslots; i++)
    if (slot[i].handle == handle)
      return &slot[i];
  return 0;
}

/* the voice ends: the game is told (multivoc.c's MV_Kill) */
static void slot_end(struct slot *v, int stop) {
  unsigned int cb = v->callbackval;
  if (stop)
    mx_snd_ch_stop(v->ch);
  v->handle = 0, v->s = 0;
  if (callback)
    callback(cb);
}

/* a free voice, or one of a lower priority stopped for it (MV_AllocVoice) */
static struct slot *slot_alloc(int priority) {
  struct slot *low = 0;
  for (int i = 0; i < nslots; i++) {
    if (!slot[i].handle)
      return &slot[i];
    if (!low || slot[i].priority < low->priority)
      low = &slot[i];
  }
  if (low && priority >= low->priority) {
    slot_end(low, 1);
    return low;
  }
  return 0;
}

static int play(char *ptr, unsigned int len, int loop, int pitchoffset, int left, int right,
                int priority, unsigned int callbackval) {
  if (!installed) {
    FX_ErrorCode = FX_MultiVocError;
    return FX_Error;
  }
  struct slot *v = slot_alloc(priority);
  if (!v) {
    FX_ErrorCode = FX_MultiVocError;
    return FX_Warning;
  }
  struct sound *s = sound_get((const u8 *)ptr, len, loop);
  if (!s) {
    FX_ErrorCode = FX_MultiVocError;
    return FX_Warning;
  }
  u32 rate = (u32)(((unsigned long long)s->rate * PITCH_GetScale(pitchoffset)) >> 16);
  if (rate > 4 * MX_SND_RATE)
    rate = 4 * MX_SND_RATE;
  int l = mxvol(left), r = mxvol(right);
  if (reverse)
    l ^= r, r ^= l, l ^= r;
  int ch = mx_snd_ch_play(&s->s, rate, l, r, priority < 0 ? 0 : priority > 255 ? 255 : priority);
  if (!ch) {
    FX_ErrorCode = FX_MultiVocError;
    return FX_Warning;
  }
  if (++handles <= 0)
    handles = 1;
  v->handle = handles, v->ch = ch, v->priority = priority, v->paused = 0;
  v->callbackval = callbackval, v->s = s, v->rate = rate, v->left = left, v->right = right;
  return v->handle;
}

/* once a frame (ps2_audio_pump): the voices that ended */
void ps2_fx_pump(void) {
  for (int i = 0; i < nslots; i++)
    if (slot[i].handle && !mx_snd_ch_playing(slot[i].ch))
      slot_end(&slot[i], 0);
}

/* ---- fx_man.h -------------------------------------------------------------------- */

const char *FX_ErrorString(int e) {
  if (e == FX_Error)
    e = FX_ErrorCode;
  switch (e) {
  case FX_Warning:
  case FX_Error:
    return "FX: unknown error";
  case FX_Ok:
    return "FX: ok";
  case FX_MultiVocError:
    return "FX: no voice, or the sound is not one";
  default:
    return "FX: the SPU2 does not answer";
  }
}

int FX_Init(int SoundCard, int numvoices, int *numchannels, int *samplebits, int *mixrate, void *initdata) {
  (void)SoundCard, (void)initdata;
  if (mx_snd_init() < 0) {
    FX_ErrorCode = FX_SoundCardError;
    return FX_Error;
  }
  nslots = numvoices < 1 ? 1 : numvoices > SLOTS ? SLOTS : numvoices;
  memset(slot, 0, sizeof slot);
  pan_table();
  *numchannels = 2, *samplebits = 16, *mixrate = MX_SND_RATE;
  installed = 1;
  return FX_Ok;
}

int FX_Shutdown(void) {
  if (!installed)
    return FX_Ok;
  FX_StopAllSounds();
  for (int h = 0; h < HASH; h++)
    while (sounds[h]) {
      struct sound *s = sounds[h];
      sounds[h] = s->next;
      if (s->s.spu)
        mx_snd_free(&s->s);
      free(s->adpcm), free(s);
    }
  installed = 0;
  return FX_Ok;
}

int FX_GetCurrentDriver(void) { return 0; }
const char *FX_GetCurrentDriverName(void) { return "SPU2"; }
int FX_SetCallBack(void (*function)(unsigned int)) {
  callback = function;
  return FX_Ok;
}

void FX_SetVolume(int v) {
  volume = v < 0 ? 0 : v > 255 ? 255 : v;
  for (int i = 0; i < nslots; i++)
    if (slot[i].handle)
      slot_volume(&slot[i]);
}
int FX_GetVolume(void) { return volume; }
void FX_SetReverseStereo(int setting) { reverse = setting != 0; }
int FX_GetReverseStereo(void) { return reverse; }

/* multivoc.c's reverb: an echo of the mix, the sector's level of it */
static int reverb_level = -1;
void FX_SetReverb(int reverb) {
  reverb = reverb < 0 ? 0 : reverb > 255 ? 255 : reverb;
  if (reverb == reverb_level)
    return;
  reverb_level = reverb;
  if (reverb)
    mx_snd_reverb(MX_SND_REVERB_ECHO, reverb * 0x7FFF / 255, 32, 0, 0);
  else
    mx_snd_reverb(MX_SND_REVERB_OFF, 0, 0, 0, 0);
}
void FX_SetFastReverb(int reverb) { FX_SetReverb(reverb); }
int FX_GetMaxReverbDelay(void) { return 0; }
int FX_GetReverbDelay(void) { return 0; }
void FX_SetReverbDelay(int delay) { (void)delay; }

int FX_VoiceAvailable(int priority) {
  struct slot *low = 0;
  for (int i = 0; i < nslots; i++) {
    if (!slot[i].handle)
      return 1;
    if (!low || slot[i].priority < low->priority)
      low = &slot[i];
  }
  return low && priority >= low->priority;
}

int FX_EndLooping(int handle) { return FX_StopSound(handle); }

int FX_SetPan(int handle, int vol, int left, int right) {
  (void)vol;
  struct slot *v = slot_of(handle);
  if (!v)
    return FX_Warning;
  v->left = left, v->right = right;
  slot_volume(v);
  return FX_Ok;
}

int FX_SetPitch(int handle, int pitchoffset) {
  struct slot *v = slot_of(handle);
  if (!v)
    return FX_Warning;
  v->rate = (u32)(((unsigned long long)v->s->rate * PITCH_GetScale(pitchoffset)) >> 16);
  slot_volume(v);
  return FX_Ok;
}

int FX_SetFrequency(int handle, int frequency) {
  struct slot *v = slot_of(handle);
  if (!v || frequency <= 0)
    return FX_Warning;
  v->rate = (u32)frequency;
  slot_volume(v);
  return FX_Ok;
}

int FX_GetFrequency(int handle, int *frequency) {
  struct slot *v = slot_of(handle);
  if (!v)
    return FX_Warning;
  *frequency = (int)v->rate;
  return FX_Ok;
}

int FX_PlayAuto(char *ptr, unsigned int len, int pitchoffset, int vol, int left, int right, int priority,
                unsigned int callbackval) {
  (void)vol;
  return play(ptr, len, 0, pitchoffset, left, right, priority, callbackval);
}
int FX_PlayLoopedAuto(char *ptr, unsigned int len, int loopstart, int loopend, int pitchoffset, int vol,
                      int left, int right, int priority, unsigned int callbackval) {
  (void)loopstart, (void)loopend, (void)vol; /* the whole sound loops (all the game asks) */
  return play(ptr, len, 1, pitchoffset, left, right, priority, callbackval);
}
int FX_PlayAuto3D(char *ptr, unsigned int len, int pitchoffset, int angle, int distance, int priority,
                  unsigned int callbackval) {
  int l, r;
  pan3d(angle, distance, &l, &r);
  return play(ptr, len, 0, pitchoffset, l, r, priority, callbackval);
}

int FX_PlayVOC(char *ptr, unsigned int len, int pitchoffset, int vol, int left, int right, int priority,
               unsigned int callbackval) {
  return FX_PlayAuto(ptr, len, pitchoffset, vol, left, right, priority, callbackval);
}
int FX_PlayLoopedVOC(char *ptr, unsigned int len, int loopstart, int loopend, int pitchoffset, int vol, int left,
                     int right, int priority, unsigned int callbackval) {
  return FX_PlayLoopedAuto(ptr, len, loopstart, loopend, pitchoffset, vol, left, right, priority, callbackval);
}
int FX_PlayWAV(char *ptr, unsigned int len, int pitchoffset, int vol, int left, int right, int priority,
               unsigned int callbackval) {
  return FX_PlayAuto(ptr, len, pitchoffset, vol, left, right, priority, callbackval);
}
int FX_PlayLoopedWAV(char *ptr, unsigned int len, int loopstart, int loopend, int pitchoffset, int vol, int left,
                     int right, int priority, unsigned int callbackval) {
  return FX_PlayLoopedAuto(ptr, len, loopstart, loopend, pitchoffset, vol, left, right, priority, callbackval);
}
int FX_PlayVOC3D(char *ptr, unsigned int len, int pitchoffset, int angle, int distance, int priority,
                 unsigned int callbackval) {
  return FX_PlayAuto3D(ptr, len, pitchoffset, angle, distance, priority, callbackval);
}
int FX_PlayWAV3D(char *ptr, unsigned int len, int pitchoffset, int angle, int distance, int priority,
                 unsigned int callbackval) {
  return FX_PlayAuto3D(ptr, len, pitchoffset, angle, distance, priority, callbackval);
}

/* raw PCM and fed sound: not used by the game */
int FX_PlayRaw3D(char *ptr, unsigned int len, unsigned rate, int pitchoffset, int angle, int distance,
                 int priority, unsigned int callbackval) {
  FX_ErrorCode = FX_MultiVocError;
  return FX_Error;
}
int FX_PlayRaw(char *ptr, unsigned int len, unsigned rate, int pitchoffset, int vol, int left, int right,
               int priority, unsigned int callbackval) {
  FX_ErrorCode = FX_MultiVocError;
  return FX_Error;
}
int FX_PlayLoopedRaw(char *ptr, unsigned int len, char *loopstart, char *loopend, unsigned rate, int pitchoffset,
                     int vol, int left, int right, int priority, unsigned int callbackval) {
  FX_ErrorCode = FX_MultiVocError;
  return FX_Error;
}
int FX_StartDemandFeedPlayback(void (*function)(char **ptr, unsigned int *length), int rate, int pitchoffset,
                               int vol, int left, int right, int priority, unsigned int callbackval) {
  FX_ErrorCode = FX_MultiVocError;
  return FX_Error;
}
int FX_StartRecording(int MixRate, void (*function)(char *ptr, int length)) { return FX_Error; }
void FX_StopRecord(void) {}

int FX_Pan3D(int handle, int angle, int distance) {
  struct slot *v = slot_of(handle);
  if (!v)
    return FX_Warning;
  pan3d(angle, distance, &v->left, &v->right);
  slot_volume(v);
  return FX_Ok;
}

int FX_SoundActive(int handle) { return slot_of(handle) != 0; }

int FX_SoundsPlaying(void) {
  int n = 0;
  for (int i = 0; i < nslots; i++)
    n += slot[i].handle != 0;
  return n;
}

int FX_StopSound(int handle) {
  struct slot *v = slot_of(handle);
  if (!v)
    return FX_Warning;
  slot_end(v, 1);
  return FX_Ok;
}

int FX_PauseSound(int handle, int pauseon) {
  struct slot *v = slot_of(handle);
  if (!v)
    return FX_Warning;
  v->paused = pauseon != 0;
  slot_volume(v);
  return FX_Ok;
}

int FX_StopAllSounds(void) {
  for (int i = 0; i < nslots; i++)
    if (slot[i].handle)
      slot_end(&slot[i], 1);
  return FX_Ok;
}
