/* ps2_audio.c: JFAudioLib's driver for the PS2. The music on maxsdk's MIDI
   player (mx/midi.h: on the IOP, not JFAudioLib's sequencer; the bank gm.bnk
   on the game's search path, next to the program or the GRP, made by
   maxsdk's tools/sf2bank). The sound effects are ps2_fx.c's, on the SPU2's
   voices; ps2_audio_pump (from handleevents, once a frame) tells the game of
   those that ended. The PCM driver JFAudioLib's driver table names (a mixer
   into maxsdk's stream, filled from ps2_audio_pump) is left for a mixer:
   fx_man.c, which used it, is not built. */

#include <mx/debug.h>
#include <mx/midi.h>
#include <mx/snd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ps2_port.h"
#include "driver_ps2.h"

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

/* JFBuild's files (cache1d.h): the game's search path, the GRP's directory
   (-data) and the program's */
int kopen4load(const char *filename, char searchfirst);
int kread(int handle, void *buffer, int leng);
int kfilelength(int handle);
void kclose(int handle);

int PS2Drv_Music_Init(void) {
  PS2Drv_Music_Shutdown();
  int fd = kopen4load("gm.bnk", 0);
  if (fd < 0 || mx_snd_init() < 0) {
    if (fd >= 0)
      kclose(fd);
    mx_printf("ps2: no gm.bnk, no music\n");
    return -1;
  }
  int size = kfilelength(fd);
  bank = size > 0 ? malloc((size_t)size) : 0; /* in use while loaded (VM: paged out) */
  int ok = bank && kread(fd, bank, size) == size && mx_midi_load(bank, (u32)size) == 0;
  kclose(fd);
  if (!ok) {
    free(bank);
    bank = 0;
    mx_printf("ps2: gm.bnk is not a bank or does not fit, no music\n");
    return -1;
  }
  return 0;
}
void PS2Drv_Music_Shutdown(void) {
  if (bank) {
    mx_midi_free();
    free(bank);
    bank = 0;
  }
}
void ps2_fx_spu_free(void);
void ps2_fx_pump(void);

int PS2Drv_Music_Play(const void *song, unsigned int length, int loop) {
  if (!bank)
    return 0; /* no music is not an error */
  int r = mx_midi_song(song, length);
  if (r == -2) { /* SPU RAM full: the sound effects not playing leave it */
    ps2_fx_spu_free();
    r = mx_midi_song(song, length);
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
void PS2Drv_Music_Volume(int volume) { /* 0 .. 255 */
  if (bank)
    mx_midi_volume(volume + (volume >> 7));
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
