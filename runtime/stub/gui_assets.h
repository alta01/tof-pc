#define GUI_ATLAS_W 4
#define GUI_ATLAS_H 4
#define GUI_CELL_H 80
#define GUI_SCALE 4
#define GUI_SPACE 6
typedef struct { unsigned char ch; unsigned short x, y, w; unsigned char adv; } GuiGlyph;
static const GuiGlyph gui_glyphs[] = {{0}};
#define GUI_NGLYPHS 1
static const unsigned char gui_atlas_rle[1] = {0};
#define GUI_FEATHER_W 1
#define GUI_FEATHER_H 1
static const unsigned char gui_feather[4] = {0};
static const short gui_sfx_open[1] = {0};
static const short gui_sfx_move[1] = {0};
static const short gui_sfx_select[1] = {0};
#define GUI_RUNNER_RUE_FPS 30
#define GUI_RUNNER_RUE_FRAMES 1
static const unsigned short gui_runner_rue_tris[1] = {0};
static const short gui_runner_rue[1] = {0};
#define GUI_RUNNER_MAYA_FPS 30
#define GUI_RUNNER_MAYA_FRAMES 1
static const unsigned short gui_runner_maya_tris[1] = {0};
static const short gui_runner_maya[1] = {0};
