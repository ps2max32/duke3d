#ifndef PS2_ADLIB_H
#define PS2_ADLIB_H
/* ps2_adlib.c: a standard MIDI file changed in place for the AdLib bank;
   tmb: the game's 256 timbres (D3DTIMBR.TMB, 13 bytes each). 0, -1: not a song. */
int ps2_adlib_song(unsigned char *smf, unsigned size, const unsigned char *tmb);
#endif
