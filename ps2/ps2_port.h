/* ps2_port.h: what the port's own files share */
#ifndef PS2_PORT_H
#define PS2_PORT_H
void ps2_audio_pump(void);
void ps2_end(int status);

/* the video settings (ps2_layer.c). The menu sets them, the config keeps
   them, a mode change comes at the next frame: ps2_video_change asks for
   it, ps2_video_changed() in the game then calls setgamemode. */
extern char ps2_vid_mode[16]; /* "auto" (the system's mode) or one MXOS allows, by name */
/* the menu's choice pick (set by Apply: ps2_vid_mode, ps2_video_change): the
   next (1) or the one before (-1) of auto, then those */
void ps2_vid_step(char *pick, int dir);
const char *ps2_vid_label(const char *pick); /* (capitals): "AUTO (1080I)", "480P" */
extern int ps2_tex_quality;  /* the textures' top levels left out: -1 auto, 0, 1, 2 */
extern int ps2_tex_limits[3]; /* auto's limits: GS memory high, low (%), swap-ins a second */
void ps2_video_change(void);
void ps2_video_changed(void);
void ps2_tex_apply(void);
/* around a level's loading: the textures of the level before go first */
void ps2_level_loading(void);
void ps2_level_loaded(void);
int ps2_video_flags(void);   /* those in effect: MXGL_BEAM, MXGL_RGB24 */
const char *ps2_video_name(void);
#endif
