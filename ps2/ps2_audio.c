/* ps2_audio.c: JFAudioLib's driver for the PS2. The music on maxsdk's MIDI
   player (mx/midi.h: on the IOP, not JFAudioLib's sequencer), with one of two
   banks on the game's search path (next to the program or the GRP):
   adlib.bnk, the game's own AdLib instruments as the DOS game played them on
   a Sound Blaster (ps2/adlib/tmb2bank.c; the songs changed for it by
   ps2_adlib.c), or gm.bnk, a General MIDI bank (maxsdk's tools/sf2bank);
   MusicAdLib (the sound menu, duke3d.cfg) chooses. The sound effects are
   ps2_fx.c's, on the SPU2's voices; ps2_audio_pump (from handleevents, once a
   frame) tells the game of those that ended. The PCM driver JFAudioLib's
   driver table names (a mixer into maxsdk's stream, filled from
   ps2_audio_pump) is left for a mixer: fx_man.c, which used it, is not
   built. */

#include <mx/debug.h>
#include <mx/midi.h>
#include <mx/snd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ps2_port.h"
#include "driver_ps2.h"
#include "ps2_adlib.h"

static char *buf;
static int bufsize, ndiv, div_at, playing;
static void (*callback)(void);

int PS2Drv_GetError(void) { return 0; }
const char *PS2Drv_ErrorString(int e) { return "mxsnd"; }

int PS2Drv_PCM_Init(int *rate, int *channels, int *bits, void *initdata) {
  if (mx_snd_init() < 0)
    return -1;
  *rate = 22050, *channels = 2, *bits = 16;
  return mx_snd_stream_format(22050, 16, 2) < 0 ? -1 : 0;
}
void PS2Drv_PCM_Shutdown(void) { mx_snd_stream_stop(); }
int PS2Drv_PCM_BeginPlayback(char *start, int size, int n, void (*cb)(void)) {
  buf = start, bufsize = size, ndiv = n, callback = cb, div_at = 0, playing = 1;
  return 0;
}
void PS2Drv_PCM_StopPlayback(void) { playing = 0; }
void PS2Drv_PCM_Lock(void) {}
void PS2Drv_PCM_Unlock(void) {}

/* ---- music ------------------------------------------------------------------ */

static void *bank;
static int adlib;                 /* the bank is adlib.bnk */
static unsigned char tmb[256 * 13]; /* the game's timbres (D3DTIMBR.TMB), for ps2_adlib.c */
static unsigned char *song;       /* the song changed for it, while the player has it */
static int volume = 256;
extern int MusicAdLib;            /* config.c */

/* JFBuild's files (cache1d.h): the game's search path, the GRP's directory
   (-data) and the program's */
int kopen4load(const char *filename, char searchfirst);
int kread(int handle, void *buffer, int leng);
int kfilelength(int handle);
void kclose(int handle);

/* a file of the search path to memory: its size, 0 none */
static int load(const char *name, void **data) {
  int fd = kopen4load(name, 0);
  if (fd < 0)
    return 0;
  int size = kfilelength(fd);
  *data = size > 0 ? malloc((size_t)size) : 0;
  int ok = *data && kread(fd, *data, size) == size;
  kclose(fd);
  if (!ok) {
    free(*data);
    *data = 0;
    return 0;
  }
  return size;
}

static int bank_load(const char *name) {
  int size = load(name, &bank); /* in use while loaded (VM: paged out) */
  if (size && mx_midi_load(bank, (u32)size) == 0)
    return 0;
  free(bank);
  bank = 0;
  mx_printf("ps2: %s %s\n", name, size ? "is not a bank or does not fit" : "is not there");
  return -1;
}

int PS2Drv_Music_Init(void) {
  PS2Drv_Music_Shutdown();
  if (mx_snd_init() < 0)
    return -1;
  adlib = 0;
  if (MusicAdLib) {
    void *t = 0;
    int n = load("d3dtimbr.tmb", &t);
    if (n == (int)sizeof tmb && bank_load("adlib.bnk") == 0) {
      memcpy(tmb, t, sizeof tmb);
      adlib = 1;
    }
    free(t);
  }
  if (!adlib && bank_load("gm.bnk") < 0) {
    mx_printf("ps2: no music\n");
    return -1;
  }
  mx_midi_volume(volume);
  return 0;
}
void PS2Drv_Music_Shutdown(void) {
  if (bank) {
    mx_midi_free();
    free(bank);
    bank = 0;
  }
  free(song);
  song = 0;
}
void ps2_fx_spu_free(void);
void ps2_fx_pump(void);

int PS2Drv_Music_Play(const void *smf, unsigned int length, int loop) {
  if (!bank)
    return 0; /* no music is not an error */
  if (adlib) { /* a copy, changed for the AdLib bank; the player keeps it */
    mx_midi_stop();
    free(song);
    song = malloc(length);
    if (!song)
      return -1;
    memcpy(song, smf, length);
    ps2_adlib_song(song, length, tmb);
    smf = song;
  }
  int r = mx_midi_song(smf, length);
  if (r == -2) { /* SPU RAM full: the sound effects not playing leave it */
    ps2_fx_spu_free();
    r = mx_midi_song(smf, length);
  }
  if (r < 0 || mx_midi_play(loop) < 0) {
    mx_printf("ps2: a song of %u bytes is not played\n", length);
    return -1;
  }
  return 0;
}
void PS2Drv_Music_Stop(void) {
  if (bank)
    mx_midi_stop();
}
void PS2Drv_Music_Pause(int on) {
  if (bank)
    mx_midi_pause(on);
}
void PS2Drv_Music_Volume(int v) { /* 0 .. 255 */
  volume = v + (v >> 7);
  if (bank)
    mx_midi_volume(volume);
}
int PS2Drv_Music_Playing(void) { return bank && mx_midi_playing(); }

void ps2_audio_pump(void) {
  ps2_fx_pump();
  mx_snd_commit(); /* also takes the sound back after Home, the music with it */
  if (!playing)
    return;
  while (mx_snd_stream_room() >= (unsigned)bufsize) {
    callback();
    mx_snd_stream_queue(buf + div_at * bufsize, (u32)bufsize);
    div_at = (div_at + 1) % ndiv;
  }
}
