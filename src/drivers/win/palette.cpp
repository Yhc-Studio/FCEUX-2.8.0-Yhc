#include "../../version.h"
#include "common.h"
#include "main.h"
#include "window.h"
#include "gui.h"
#include <math.h>
#include <string.h>
#include <stdlib.h>
#include <zlib.h>

int cpalette_count = 0;
u8 cpalette[64*8*3] = {0};
extern int palnotch;
extern int palsaturation;
extern int palsharpness;
extern int palcontrast;
extern int palbrightness;
extern bool paldeemphswap;
HWND hWndPal = NULL;

bool SetPalette(const char* nameo)
{
	FILE *fp;
	if((fp = FCEUD_UTF8fopen(nameo, "rb")))
	{
		int readed = fread(cpalette, 1, sizeof(cpalette), fp);
		fclose(fp);
		cpalette_count = readed/3;
		FCEUI_SetUserPalette(cpalette,cpalette_count);
		eoptions |= EO_CPALETTE;
		return true;
	}
	else
	{
		FCEUD_PrintError("Error opening palette file!");
		return false;
	}
}

/**
* Prompts the user for a palette file and opens that file.
*
* @return Flag that indicates failure (0) or success (1)
**/
int LoadPaletteFile()
{
	const char filter[]="All usable files (*.pal)\0*.pal\0All Files (*.*)\0*.*\0\0";

	bool success = false;
	char nameo[2048];

	// Display open file dialog
	OPENFILENAME ofn;
	memset(&ofn, 0, sizeof(ofn));
	ofn.lStructSize = sizeof(ofn);
	ofn.hInstance = fceu_hInstance;
	ofn.lpstrTitle = FCEU_NAME" Open Palette File...";
	ofn.lpstrFilter = filter;
	nameo[0] = 0;
	ofn.lpstrFile = nameo;
	ofn.nMaxFile = 256;
	ofn.Flags = OFN_EXPLORER | OFN_FILEMUSTEXIST | OFN_HIDEREADONLY;
	ofn.lpstrInitialDir = 0;

	if(GetOpenFileName(&ofn))
	{
		success = SetPalette(nameo);
	}

	return success;
}

// ---------------------------------------------------------------------------
// Palette Editor Phase 3 - 4x16 palette view, library, naming/tags, recent palettes,
// A/B/C/D comparison and PAL/PNG/GPL export, building on Phase 2 editing tools.
// ---------------------------------------------------------------------------
HWND hWndPaletteEditor = NULL;

#define WM_PALEDIT_DEFERRED_INIT (WM_APP + 71)
static WNDPROC paletteEditorGridOldProc = NULL;

static const int PALEDIT_COLOR_ID_BASE = 5000;
static const int PALEDIT_HISTORY_MAX = 32;
static uint8 paletteEditorColors[64 * 3] = { 0 };
static uint8 paletteEditorBaselineColors[64 * 3] = { 0 };
static uint8 paletteEditorOriginalUser[64 * 8 * 3] = { 0 };
static int paletteEditorOriginalCount = 0;
static bool paletteEditorOriginalAvailable = false;
static int paletteEditorOriginalEOptions = 0;
static int paletteEditorSelected = 0;
static bool paletteEditorUpdating = false;
static int paletteEditorColorModel = 0; // 0=HSV, 1=HSL
static uint8 paletteEditorUndo[PALEDIT_HISTORY_MAX][64 * 3] = { 0 };
static uint8 paletteEditorRedo[PALEDIT_HISTORY_MAX][64 * 3] = { 0 };
static int paletteEditorUndoCount = 0;
static int paletteEditorRedoCount = 0;
static bool paletteEditorBatchActive = false;
static uint8 paletteEditorBatchBase[64 * 3] = { 0 };

int paletteEditorPresetValid[4] = { 0, 0, 0, 0 };
uint8 paletteEditorPresetColors[4][64 * 3] = { 0 };
int paletteEditorPresetSelected = 0;


#define PALEDIT_LIBRARY_MAX 16
#define PALEDIT_RECENT_MAX 8
int paletteEditorLibraryValid[PALEDIT_LIBRARY_MAX] = { 0 };
uint8 paletteEditorLibraryColors[PALEDIT_LIBRARY_MAX][64 * 3] = { 0 };
char paletteEditorLibraryName[PALEDIT_LIBRARY_MAX][48] = { 0 };
char paletteEditorLibraryTags[PALEDIT_LIBRARY_MAX][96] = { 0 };
int paletteEditorLibrarySelected = 0;
int paletteEditorRecentCount = 0;
uint8 paletteEditorRecentColors[PALEDIT_RECENT_MAX][64 * 3] = { 0 };
char paletteEditorRecentName[PALEDIT_RECENT_MAX][64] = { 0 };
static int paletteEditorCompareSource[4] = { 0, 1, 2, 0 };
static int paletteEditorPage = 0;

static const char* kPalLibraryEmpty = "(empty)";
static const char* kPalLibraryNeedSave = "This library slot is empty. Save the current palette to it first.";
static const char* kPalRecentEmpty = "There are no recent palettes yet.";
static const char* kPalPNGError = "The PNG palette chart could not be written.";
static const char* kPalGPLError = "The GPL palette file could not be written.";

static const char* kPalPresetDefault = "Default Palette";
static const char* kPalPresetUser[4] = { "User Preset 1", "User Preset 2", "User Preset 3", "User Preset 4" };
static const char* kPalPresetEmpty = "(Empty)";
static const char* kPalEditorTitle = "Palette Editor";
static const char* kPalPresetCannotSave = "The built-in default preset cannot be overwritten. Select a user preset slot first.";
static const char* kPalPresetEmptyMsg = "This user preset slot is empty. Save the current palette to it first.";
static const char* kPalHexInvalid = "Enter a six-digit RGB hexadecimal color such as #3FA7FF.";

static double PaletteClamp01(double v)
{
	if(v < 0.0) return 0.0;
	if(v > 1.0) return 1.0;
	return v;
}

static int PaletteClamp255(int v)
{
	if(v < 0) return 0;
	if(v > 255) return 255;
	return v;
}

static void PaletteRGBToHSV(int r, int g, int b, double &h, double &s, double &v)
{
	double rf = r / 255.0, gf = g / 255.0, bf = b / 255.0;
	double mx = rf; if(gf > mx) mx = gf; if(bf > mx) mx = bf;
	double mn = rf; if(gf < mn) mn = gf; if(bf < mn) mn = bf;
	double d = mx - mn;
	v = mx;
	s = (mx <= 0.0) ? 0.0 : d / mx;
	if(d <= 0.0000001) h = 0.0;
	else if(mx == rf) { h = 60.0 * ((gf - bf) / d); if(h < 0.0) h += 360.0; }
	else if(mx == gf) h = 60.0 * (((bf - rf) / d) + 2.0);
	else h = 60.0 * (((rf - gf) / d) + 4.0);
}

static void PaletteHSVToRGB(double h, double s, double v, int &r, int &g, int &b)
{
	while(h < 0.0) h += 360.0;
	while(h >= 360.0) h -= 360.0;
	s = PaletteClamp01(s); v = PaletteClamp01(v);
	double c = v * s;
	double hh = h / 60.0;
	double x = c * (1.0 - fabs(fmod(hh, 2.0) - 1.0));
	double rf=0.0,gf=0.0,bf=0.0;
	if(hh < 1.0) { rf=c; gf=x; }
	else if(hh < 2.0) { rf=x; gf=c; }
	else if(hh < 3.0) { gf=c; bf=x; }
	else if(hh < 4.0) { gf=x; bf=c; }
	else if(hh < 5.0) { rf=x; bf=c; }
	else { rf=c; bf=x; }
	double m = v - c;
	r = PaletteClamp255((int)((rf + m) * 255.0 + 0.5));
	g = PaletteClamp255((int)((gf + m) * 255.0 + 0.5));
	b = PaletteClamp255((int)((bf + m) * 255.0 + 0.5));
}

static double PaletteHueToRGB(double p, double q, double t)
{
	if(t < 0.0) t += 1.0;
	if(t > 1.0) t -= 1.0;
	if(t < 1.0/6.0) return p + (q-p)*6.0*t;
	if(t < 1.0/2.0) return q;
	if(t < 2.0/3.0) return p + (q-p)*(2.0/3.0-t)*6.0;
	return p;
}

static void PaletteRGBToHSL(int r, int g, int b, double &h, double &s, double &l)
{
	double rf=r/255.0, gf=g/255.0, bf=b/255.0;
	double mx=rf; if(gf>mx) mx=gf; if(bf>mx) mx=bf;
	double mn=rf; if(gf<mn) mn=gf; if(bf<mn) mn=bf;
	double d=mx-mn;
	l=(mx+mn)*0.5;
	if(d <= 0.0000001) { h=0.0; s=0.0; return; }
	s = d / (1.0 - fabs(2.0*l - 1.0));
	if(mx==rf) { h=60.0*((gf-bf)/d); if(h<0.0) h+=360.0; }
	else if(mx==gf) h=60.0*(((bf-rf)/d)+2.0);
	else h=60.0*(((rf-gf)/d)+4.0);
}

static void PaletteHSLToRGB(double h, double s, double l, int &r, int &g, int &b)
{
	while(h < 0.0) h += 360.0;
	while(h >= 360.0) h -= 360.0;
	s=PaletteClamp01(s); l=PaletteClamp01(l);
	double rf,gf,bf;
	if(s <= 0.0000001) rf=gf=bf=l;
	else {
		double q = l < 0.5 ? l*(1.0+s) : l+s-l*s;
		double p = 2.0*l-q;
		double hk = h/360.0;
		rf=PaletteHueToRGB(p,q,hk+1.0/3.0);
		gf=PaletteHueToRGB(p,q,hk);
		bf=PaletteHueToRGB(p,q,hk-1.0/3.0);
	}
	r=PaletteClamp255((int)(rf*255.0+0.5));
	g=PaletteClamp255((int)(gf*255.0+0.5));
	b=PaletteClamp255((int)(bf*255.0+0.5));
}

static void PaletteEditorSyncCustomCheckbox()
{
	if(hWndPal)
		CheckDlgButton(hWndPal, CHECK_PALETTE_CUSTOM, (eoptions & EO_CPALETTE) ? BST_CHECKED : BST_UNCHECKED);
}

static void PaletteEditorCaptureRestorePoint()
{
	memcpy(paletteEditorOriginalUser, cpalette, sizeof(cpalette));
	paletteEditorOriginalCount = cpalette_count;
	paletteEditorOriginalAvailable = FCEUI_GetUserPaletteAvail();
	paletteEditorOriginalEOptions = eoptions;
}

static void PaletteEditorRestorePoint()
{
	if(paletteEditorOriginalAvailable && paletteEditorOriginalCount > 0)
		FCEUI_SetUserPalette(paletteEditorOriginalUser, paletteEditorOriginalCount);
	else
		FCEUI_SetUserPalette(0, 0);

	eoptions = (eoptions & ~EO_CPALETTE) | (paletteEditorOriginalEOptions & EO_CPALETTE);
	PaletteEditorSyncCustomCheckbox();
}

static bool PaletteEditorComparing(HWND hwndDlg)
{
	return IsDlgButtonChecked(hwndDlg, CHECK_PALEDIT_COMPARE) == BST_CHECKED;
}

static void PaletteEditorPreview(HWND hwndDlg)
{
	if(PaletteEditorComparing(hwndDlg)) FCEUI_SetUserPalette(paletteEditorBaselineColors, 64);
	else FCEUI_SetUserPalette(paletteEditorColors, 64);
}

static void PaletteEditorShowEdited(HWND hwndDlg)
{
	if(PaletteEditorComparing(hwndDlg))
		CheckDlgButton(hwndDlg, CHECK_PALEDIT_COMPARE, BST_UNCHECKED);
}

static void PaletteEditorCommit(HWND hwndDlg)
{
	memcpy(cpalette, paletteEditorColors, 64 * 3);
	memset(cpalette + 64 * 3, 0, sizeof(cpalette) - 64 * 3);
	cpalette_count = 64;
	FCEUI_SetUserPalette(cpalette, cpalette_count);
	eoptions |= EO_CPALETTE;
	PaletteEditorSyncCustomCheckbox();
	PaletteEditorCaptureRestorePoint();
	memcpy(paletteEditorBaselineColors, paletteEditorColors, sizeof(paletteEditorColors));
	CheckDlgButton(hwndDlg, CHECK_PALEDIT_COMPARE, BST_UNCHECKED);
}

static void PaletteEditorInvalidateGrid(HWND hwndDlg)
{
	HWND grid=GetDlgItem(hwndDlg,IDC_PALEDIT_GRID);
	if(grid) InvalidateRect(grid,NULL,TRUE);
	HWND preview=GetDlgItem(hwndDlg,IDC_PALEDIT_PREVIEW);
	if(preview) InvalidateRect(preview,NULL,TRUE);
	HWND original=GetDlgItem(hwndDlg,IDC_PALEDIT_ORIGINAL_PREVIEW);
	if(original) InvalidateRect(original,NULL,TRUE);
	HWND compare=GetDlgItem(hwndDlg,IDC_PALEDIT_COMPARE_VIEW);
	if(compare) InvalidateRect(compare,NULL,TRUE);
}

static void PaletteEditorHistoryClear()
{
	paletteEditorUndoCount=0;
	paletteEditorRedoCount=0;
	paletteEditorBatchActive=false;
}

static void PaletteEditorStackPush(uint8 stack[][64*3], int &count, const uint8 *colors)
{
	if(count >= PALEDIT_HISTORY_MAX) {
		memmove(stack[0], stack[1], (PALEDIT_HISTORY_MAX-1)*64*3);
		count=PALEDIT_HISTORY_MAX-1;
	}
	memcpy(stack[count++],colors,64*3);
}

static void PaletteEditorPushUndo()
{
	PaletteEditorStackPush(paletteEditorUndo,paletteEditorUndoCount,paletteEditorColors);
	paletteEditorRedoCount=0;
}

static void PaletteEditorResetBatchControls(HWND hwndDlg)
{
	paletteEditorUpdating=true;
	SendDlgItemMessage(hwndDlg,IDC_PALEDIT_BATCH_HUE,TBM_SETPOS,TRUE,180);
	SendDlgItemMessage(hwndDlg,IDC_PALEDIT_BATCH_SAT,TBM_SETPOS,TRUE,100);
	SendDlgItemMessage(hwndDlg,IDC_PALEDIT_BATCH_BRIGHT,TBM_SETPOS,TRUE,100);
	paletteEditorUpdating=false;
	SetDlgItemText(hwndDlg,IDC_PALEDIT_BATCH_HUE_VALUE,"0");
	SetDlgItemText(hwndDlg,IDC_PALEDIT_BATCH_SAT_VALUE,"0");
	SetDlgItemText(hwndDlg,IDC_PALEDIT_BATCH_BRIGHT_VALUE,"0");
}

static void PaletteEditorCancelBatchState(HWND hwndDlg)
{
	paletteEditorBatchActive=false;
	PaletteEditorResetBatchControls(hwndDlg);
}

static void PaletteEditorUpdateHistoryButtons(HWND hwndDlg)
{
	EnableWindow(GetDlgItem(hwndDlg,BTN_PALEDIT_UNDO),paletteEditorUndoCount>0);
	EnableWindow(GetDlgItem(hwndDlg,BTN_PALEDIT_REDO),paletteEditorRedoCount>0);
}

static void PaletteEditorUpdateModelControls(HWND hwndDlg, int r, int g, int b)
{
	double h,s,x;
	if(paletteEditorColorModel==0) PaletteRGBToHSV(r,g,b,h,s,x);
	else PaletteRGBToHSL(r,g,b,h,s,x);
	paletteEditorUpdating=true;
	SendDlgItemMessage(hwndDlg,IDC_PALEDIT_H_TRACK,TBM_SETPOS,TRUE,(int)(h+0.5));
	SendDlgItemMessage(hwndDlg,IDC_PALEDIT_S_TRACK,TBM_SETPOS,TRUE,(int)(s*100.0+0.5));
	SendDlgItemMessage(hwndDlg,IDC_PALEDIT_X_TRACK,TBM_SETPOS,TRUE,(int)(x*100.0+0.5));
	paletteEditorUpdating=false;
	char t[32];
	sprintf(t,"%d",(int)(h+0.5)); SetDlgItemText(hwndDlg,IDC_PALEDIT_H_VALUE,t);
	sprintf(t,"%d",(int)(s*100.0+0.5)); SetDlgItemText(hwndDlg,IDC_PALEDIT_S_VALUE,t);
	sprintf(t,"%d",(int)(x*100.0+0.5)); SetDlgItemText(hwndDlg,IDC_PALEDIT_X_VALUE,t);
	SetDlgItemText(hwndDlg,IDC_PALEDIT_X_LABEL,paletteEditorColorModel==0 ? "V" : "L");
}

static void PaletteEditorUpdateSelectedControls(HWND hwndDlg)
{
	const int base=paletteEditorSelected*3;
	const int r=paletteEditorColors[base+0],g=paletteEditorColors[base+1],b=paletteEditorColors[base+2];
	char text[32];
	paletteEditorUpdating=true;
	SendDlgItemMessage(hwndDlg,IDC_PALEDIT_R_TRACK,TBM_SETPOS,TRUE,r);
	SendDlgItemMessage(hwndDlg,IDC_PALEDIT_G_TRACK,TBM_SETPOS,TRUE,g);
	SendDlgItemMessage(hwndDlg,IDC_PALEDIT_B_TRACK,TBM_SETPOS,TRUE,b);
	paletteEditorUpdating=false;
	sprintf(text,"$%02X",paletteEditorSelected); SetDlgItemText(hwndDlg,IDC_PALEDIT_INDEX,text);
	sprintf(text,"%d",r); SetDlgItemText(hwndDlg,IDC_PALEDIT_R_VALUE,text);
	sprintf(text,"%d",g); SetDlgItemText(hwndDlg,IDC_PALEDIT_G_VALUE,text);
	sprintf(text,"%d",b); SetDlgItemText(hwndDlg,IDC_PALEDIT_B_VALUE,text);
	sprintf(text,"#%02X%02X%02X",r,g,b); SetDlgItemText(hwndDlg,IDC_PALEDIT_HEX_EDIT,text);
	PaletteEditorUpdateModelControls(hwndDlg,r,g,b);
	PaletteEditorInvalidateGrid(hwndDlg);
	PaletteEditorUpdateHistoryButtons(hwndDlg);
}

static void PaletteEditorAfterChange(HWND hwndDlg)
{
	PaletteEditorShowEdited(hwndDlg);
	PaletteEditorUpdateSelectedControls(hwndDlg);
	PaletteEditorPreview(hwndDlg);
}

static void PaletteEditorSetSelectedRGB(HWND hwndDlg, int r, int g, int b, bool pushUndo)
{
	const int base=paletteEditorSelected*3;
	r=PaletteClamp255(r); g=PaletteClamp255(g); b=PaletteClamp255(b);
	if(paletteEditorColors[base]==r && paletteEditorColors[base+1]==g && paletteEditorColors[base+2]==b) return;
	if(pushUndo) PaletteEditorPushUndo();
	PaletteEditorCancelBatchState(hwndDlg);
	paletteEditorColors[base]=(uint8)r; paletteEditorColors[base+1]=(uint8)g; paletteEditorColors[base+2]=(uint8)b;
	PaletteEditorAfterChange(hwndDlg);
}

static void PaletteEditorSetSelectedFromRGB(HWND hwndDlg)
{
	if(paletteEditorUpdating) return;
	PaletteEditorSetSelectedRGB(hwndDlg,
		(int)SendDlgItemMessage(hwndDlg,IDC_PALEDIT_R_TRACK,TBM_GETPOS,0,0),
		(int)SendDlgItemMessage(hwndDlg,IDC_PALEDIT_G_TRACK,TBM_GETPOS,0,0),
		(int)SendDlgItemMessage(hwndDlg,IDC_PALEDIT_B_TRACK,TBM_GETPOS,0,0),true);
}

static void PaletteEditorSetSelectedFromModel(HWND hwndDlg)
{
	if(paletteEditorUpdating) return;
	double h=(double)SendDlgItemMessage(hwndDlg,IDC_PALEDIT_H_TRACK,TBM_GETPOS,0,0);
	double s=(double)SendDlgItemMessage(hwndDlg,IDC_PALEDIT_S_TRACK,TBM_GETPOS,0,0)/100.0;
	double x=(double)SendDlgItemMessage(hwndDlg,IDC_PALEDIT_X_TRACK,TBM_GETPOS,0,0)/100.0;
	int r,g,b;
	if(paletteEditorColorModel==0) PaletteHSVToRGB(h,s,x,r,g,b);
	else PaletteHSLToRGB(h,s,x,r,g,b);
	PaletteEditorSetSelectedRGB(hwndDlg,r,g,b,true);
}

static bool PaletteEditorParseHex(const char* text, int &r, int &g, int &b)
{
	if(!text) return false;
	while(*text==' ' || *text=='\t') ++text;
	if(*text=='#') ++text;
	else if(text[0]=='0' && (text[1]=='x' || text[1]=='X')) text+=2;
	char hex[7]={0}; int n=0;
	while(*text && n<6) {
		char c=*text++;
		bool ok=(c>='0'&&c<='9')||(c>='a'&&c<='f')||(c>='A'&&c<='F');
		if(!ok) return false;
		hex[n++]=c;
	}
	while(*text==' ' || *text=='\t') ++text;
	if(n!=6 || *text) return false;
	unsigned value=0;
	if(sscanf(hex,"%x",&value)!=1) return false;
	r=(value>>16)&255; g=(value>>8)&255; b=value&255;
	return true;
}

static void PaletteEditorApplyHex(HWND hwndDlg)
{
	char text[64]={0}; GetDlgItemText(hwndDlg,IDC_PALEDIT_HEX_EDIT,text,sizeof(text));
	int r,g,b;
	if(!PaletteEditorParseHex(text,r,g,b)) { MessageBox(hwndDlg,kPalHexInvalid,kPalEditorTitle,MB_OK|MB_ICONWARNING); PaletteEditorUpdateSelectedControls(hwndDlg); return; }
	PaletteEditorSetSelectedRGB(hwndDlg,r,g,b,true);
}

static void PaletteEditorCopyHex(HWND hwndDlg)
{
	char text[32]={0}; GetDlgItemText(hwndDlg,IDC_PALEDIT_HEX_EDIT,text,sizeof(text));
	if(!OpenClipboard(hwndDlg)) return;
	EmptyClipboard();
	SIZE_T len=strlen(text)+1;
	HGLOBAL h=GlobalAlloc(GMEM_MOVEABLE,len);
	if(h) {
		void* p=GlobalLock(h); if(p) { memcpy(p,text,len); GlobalUnlock(h); SetClipboardData(CF_TEXT,h); h=NULL; }
	}
	if(h) GlobalFree(h);
	CloseClipboard();
}

static void PaletteEditorPasteHex(HWND hwndDlg)
{
	if(!OpenClipboard(hwndDlg)) return;
	HANDLE h=GetClipboardData(CF_TEXT);
	if(h) {
		const char* p=(const char*)GlobalLock(h);
		if(p) { SetDlgItemText(hwndDlg,IDC_PALEDIT_HEX_EDIT,p); GlobalUnlock(h); }
	}
	CloseClipboard();
	PaletteEditorApplyHex(hwndDlg);
}

static void PaletteEditorUndoAction(HWND hwndDlg)
{
	if(paletteEditorUndoCount<=0) return;
	PaletteEditorCancelBatchState(hwndDlg);
	PaletteEditorStackPush(paletteEditorRedo,paletteEditorRedoCount,paletteEditorColors);
	memcpy(paletteEditorColors,paletteEditorUndo[--paletteEditorUndoCount],64*3);
	PaletteEditorAfterChange(hwndDlg);
}

static void PaletteEditorRedoAction(HWND hwndDlg)
{
	if(paletteEditorRedoCount<=0) return;
	PaletteEditorCancelBatchState(hwndDlg);
	PaletteEditorStackPush(paletteEditorUndo,paletteEditorUndoCount,paletteEditorColors);
	memcpy(paletteEditorColors,paletteEditorRedo[--paletteEditorRedoCount],64*3);
	PaletteEditorAfterChange(hwndDlg);
}

static void PaletteEditorApplyBatch(HWND hwndDlg)
{
	if(paletteEditorUpdating) return;
	int hue=(int)SendDlgItemMessage(hwndDlg,IDC_PALEDIT_BATCH_HUE,TBM_GETPOS,0,0)-180;
	int sat=(int)SendDlgItemMessage(hwndDlg,IDC_PALEDIT_BATCH_SAT,TBM_GETPOS,0,0)-100;
	int bri=(int)SendDlgItemMessage(hwndDlg,IDC_PALEDIT_BATCH_BRIGHT,TBM_GETPOS,0,0)-100;
	if(!paletteEditorBatchActive) {
		if(hue==0 && sat==0 && bri==0) return;
		PaletteEditorPushUndo();
		memcpy(paletteEditorBatchBase,paletteEditorColors,64*3);
		paletteEditorBatchActive=true;
	}
	for(int i=0;i<64;++i) {
		double h,s,v; PaletteRGBToHSV(paletteEditorBatchBase[i*3],paletteEditorBatchBase[i*3+1],paletteEditorBatchBase[i*3+2],h,s,v);
		h += hue; while(h<0.0) h+=360.0; while(h>=360.0) h-=360.0;
		s = PaletteClamp01(s + sat/100.0);
		v = PaletteClamp01(v + bri/100.0);
		int r,g,b; PaletteHSVToRGB(h,s,v,r,g,b);
		paletteEditorColors[i*3]=(uint8)r; paletteEditorColors[i*3+1]=(uint8)g; paletteEditorColors[i*3+2]=(uint8)b;
	}
	char t[32]; sprintf(t,"%+d",hue); SetDlgItemText(hwndDlg,IDC_PALEDIT_BATCH_HUE_VALUE,t);
	sprintf(t,"%+d",sat); SetDlgItemText(hwndDlg,IDC_PALEDIT_BATCH_SAT_VALUE,t);
	sprintf(t,"%+d",bri); SetDlgItemText(hwndDlg,IDC_PALEDIT_BATCH_BRIGHT_VALUE,t);
	PaletteEditorAfterChange(hwndDlg);
}

static void PaletteEditorCommitBatch(HWND hwndDlg)
{
	if(!paletteEditorBatchActive) return;
	paletteEditorBatchActive=false;
	PaletteEditorResetBatchControls(hwndDlg);
	PaletteEditorUpdateHistoryButtons(hwndDlg);
}

static void PaletteEditorResetBatch(HWND hwndDlg)
{
	if(paletteEditorBatchActive) {
		memcpy(paletteEditorColors,paletteEditorBatchBase,64*3);
		paletteEditorBatchActive=false;
		PaletteEditorResetBatchControls(hwndDlg);
		PaletteEditorAfterChange(hwndDlg);
	} else PaletteEditorResetBatchControls(hwndDlg);
}

static void PaletteEditorRefreshPresetCombo(HWND hwndDlg)
{
	HWND combo=GetDlgItem(hwndDlg,IDC_PALEDIT_PRESET);
	SendMessage(combo,CB_RESETCONTENT,0,0);
	SendMessage(combo,CB_ADDSTRING,0,(LPARAM)kPalPresetDefault);
	for(int i=0;i<4;++i) {
		char text[128];
		if(paletteEditorPresetValid[i]) sprintf(text,"%s",kPalPresetUser[i]);
		else sprintf(text,"%s %s",kPalPresetUser[i],kPalPresetEmpty);
		SendMessage(combo,CB_ADDSTRING,0,(LPARAM)text);
	}
	if(paletteEditorPresetSelected<0 || paletteEditorPresetSelected>4) paletteEditorPresetSelected=0;
	SendMessage(combo,CB_SETCURSEL,paletteEditorPresetSelected,0);
}

static void PaletteEditorLoadPreset(HWND hwndDlg)
{
	int sel=(int)SendDlgItemMessage(hwndDlg,IDC_PALEDIT_PRESET,CB_GETCURSEL,0,0);
	if(sel<0) return;
	paletteEditorPresetSelected=sel;
	if(sel==0) {
		PaletteEditorPushUndo();
		FCEUI_GetDefaultPaletteRGB(paletteEditorColors);
	} else {
		if(!paletteEditorPresetValid[sel-1]) { MessageBox(hwndDlg,kPalPresetEmptyMsg,kPalEditorTitle,MB_OK|MB_ICONINFORMATION); return; }
		PaletteEditorPushUndo(); memcpy(paletteEditorColors,paletteEditorPresetColors[sel-1],64*3);
	}
	PaletteEditorCancelBatchState(hwndDlg);
	PaletteEditorAfterChange(hwndDlg);
}

static void PaletteEditorSavePreset(HWND hwndDlg)
{
	int sel=(int)SendDlgItemMessage(hwndDlg,IDC_PALEDIT_PRESET,CB_GETCURSEL,0,0);
	if(sel<=0 || sel>4) { MessageBox(hwndDlg,kPalPresetCannotSave,kPalEditorTitle,MB_OK|MB_ICONINFORMATION); return; }
	paletteEditorPresetSelected=sel;
	memcpy(paletteEditorPresetColors[sel-1],paletteEditorColors,64*3);
	paletteEditorPresetValid[sel-1]=1;
	PaletteEditorRefreshPresetCombo(hwndDlg);
}

static void PaletteEditorClearPreset(HWND hwndDlg)
{
	int sel=(int)SendDlgItemMessage(hwndDlg,IDC_PALEDIT_PRESET,CB_GETCURSEL,0,0);
	if(sel<=0 || sel>4) return;
	paletteEditorPresetSelected=sel;
	paletteEditorPresetValid[sel-1]=0;
	memset(paletteEditorPresetColors[sel-1],0,64*3);
	PaletteEditorRefreshPresetCombo(hwndDlg);
}


static void PaletteEditorRefreshCompareSources(HWND hwndDlg);

static const char* PaletteEditorBaseName(const char* path)
{
    if(!path) return "";
    const char* a=strrchr(path,'\\');
    const char* b=strrchr(path,'/');
    const char* p=NULL;
    if(a && b) p=(a>b)?a:b; else p=a?a:b;
    return p ? p+1 : path;
}

static void PaletteEditorPushRecent(HWND hwndDlg, const char* name, const uint8* colors)
{
    if(!colors) return;
    int dup=-1;
    for(int i=0;i<paletteEditorRecentCount;++i)
        if(memcmp(paletteEditorRecentColors[i],colors,64*3)==0) { dup=i; break; }
    if(dup>=0) {
        for(int i=dup;i>0;--i) {
            memcpy(paletteEditorRecentColors[i],paletteEditorRecentColors[i-1],64*3);
            memcpy(paletteEditorRecentName[i],paletteEditorRecentName[i-1],sizeof(paletteEditorRecentName[i]));
        }
    } else {
        int limit=paletteEditorRecentCount<PALEDIT_RECENT_MAX?paletteEditorRecentCount:PALEDIT_RECENT_MAX-1;
        for(int i=limit;i>0;--i) {
            memcpy(paletteEditorRecentColors[i],paletteEditorRecentColors[i-1],64*3);
            memcpy(paletteEditorRecentName[i],paletteEditorRecentName[i-1],sizeof(paletteEditorRecentName[i]));
        }
        if(paletteEditorRecentCount<PALEDIT_RECENT_MAX) ++paletteEditorRecentCount;
    }
    memcpy(paletteEditorRecentColors[0],colors,64*3);
    strncpy(paletteEditorRecentName[0],name&&*name?name:"Palette",sizeof(paletteEditorRecentName[0])-1);
    paletteEditorRecentName[0][sizeof(paletteEditorRecentName[0])-1]=0;
    if(hwndDlg) {
        HWND list=GetDlgItem(hwndDlg,IDC_PALEDIT_RECENT_LIST);
        if(list) {
            SendMessage(list,LB_RESETCONTENT,0,0);
            for(int i=0;i<paletteEditorRecentCount;++i) SendMessage(list,LB_ADDSTRING,0,(LPARAM)paletteEditorRecentName[i]);
            if(paletteEditorRecentCount>0) SendMessage(list,LB_SETCURSEL,0,0);
        }
        PaletteEditorRefreshCompareSources(hwndDlg);
    }
}

static void PaletteEditorRefreshLibraryList(HWND hwndDlg)
{
    HWND list=GetDlgItem(hwndDlg,IDC_PALEDIT_LIBRARY_LIST);
    if(!list) return;
    SendMessage(list,LB_RESETCONTENT,0,0);
    for(int i=0;i<PALEDIT_LIBRARY_MAX;++i) {
        char text[180];
        paletteEditorLibraryName[i][sizeof(paletteEditorLibraryName[i])-1]=0;
        paletteEditorLibraryTags[i][sizeof(paletteEditorLibraryTags[i])-1]=0;
        if(paletteEditorLibraryValid[i]) {
            if(paletteEditorLibraryTags[i][0]) sprintf(text,"%02d. %s  [%s]",i+1,paletteEditorLibraryName[i],paletteEditorLibraryTags[i]);
            else sprintf(text,"%02d. %s",i+1,paletteEditorLibraryName[i]);
        } else sprintf(text,"%02d. %s",i+1,kPalLibraryEmpty);
        SendMessage(list,LB_ADDSTRING,0,(LPARAM)text);
    }
    if(paletteEditorLibrarySelected<0 || paletteEditorLibrarySelected>=PALEDIT_LIBRARY_MAX) paletteEditorLibrarySelected=0;
    SendMessage(list,LB_SETCURSEL,paletteEditorLibrarySelected,0);
    if(paletteEditorLibraryValid[paletteEditorLibrarySelected]) {
        SetDlgItemText(hwndDlg,IDC_PALEDIT_LIBRARY_NAME,paletteEditorLibraryName[paletteEditorLibrarySelected]);
        SetDlgItemText(hwndDlg,IDC_PALEDIT_LIBRARY_TAGS,paletteEditorLibraryTags[paletteEditorLibrarySelected]);
    } else {
        SetDlgItemText(hwndDlg,IDC_PALEDIT_LIBRARY_NAME,"");
        SetDlgItemText(hwndDlg,IDC_PALEDIT_LIBRARY_TAGS,"");
    }
}

static void PaletteEditorRefreshRecentList(HWND hwndDlg)
{
    if(paletteEditorRecentCount<0) paletteEditorRecentCount=0;
    if(paletteEditorRecentCount>PALEDIT_RECENT_MAX) paletteEditorRecentCount=PALEDIT_RECENT_MAX;
    HWND list=GetDlgItem(hwndDlg,IDC_PALEDIT_RECENT_LIST);
    if(!list) return;
    SendMessage(list,LB_RESETCONTENT,0,0);
    for(int i=0;i<paletteEditorRecentCount;++i) { paletteEditorRecentName[i][sizeof(paletteEditorRecentName[i])-1]=0; SendMessage(list,LB_ADDSTRING,0,(LPARAM)paletteEditorRecentName[i]); }
    if(paletteEditorRecentCount>0) SendMessage(list,LB_SETCURSEL,0,0);
}

static void PaletteEditorLibrarySelectionChanged(HWND hwndDlg)
{
    int sel=(int)SendDlgItemMessage(hwndDlg,IDC_PALEDIT_LIBRARY_LIST,LB_GETCURSEL,0,0);
    if(sel==LB_ERR) return;
    paletteEditorLibrarySelected=sel;
    if(paletteEditorLibraryValid[sel]) {
        SetDlgItemText(hwndDlg,IDC_PALEDIT_LIBRARY_NAME,paletteEditorLibraryName[sel]);
        SetDlgItemText(hwndDlg,IDC_PALEDIT_LIBRARY_TAGS,paletteEditorLibraryTags[sel]);
    } else {
        SetDlgItemText(hwndDlg,IDC_PALEDIT_LIBRARY_NAME,"");
        SetDlgItemText(hwndDlg,IDC_PALEDIT_LIBRARY_TAGS,"");
    }
}

static void PaletteEditorLibrarySave(HWND hwndDlg)
{
    int sel=(int)SendDlgItemMessage(hwndDlg,IDC_PALEDIT_LIBRARY_LIST,LB_GETCURSEL,0,0);
    if(sel==LB_ERR) sel=paletteEditorLibrarySelected;
    if(sel<0 || sel>=PALEDIT_LIBRARY_MAX) return;
    char name[48]={0},tags[96]={0};
    GetDlgItemText(hwndDlg,IDC_PALEDIT_LIBRARY_NAME,name,sizeof(name));
    GetDlgItemText(hwndDlg,IDC_PALEDIT_LIBRARY_TAGS,tags,sizeof(tags));
    if(!name[0]) sprintf(name,"Palette %02d",sel+1);
    paletteEditorLibraryValid[sel]=1;
    memcpy(paletteEditorLibraryColors[sel],paletteEditorColors,64*3);
    strncpy(paletteEditorLibraryName[sel],name,sizeof(paletteEditorLibraryName[sel])-1);
    strncpy(paletteEditorLibraryTags[sel],tags,sizeof(paletteEditorLibraryTags[sel])-1);
    paletteEditorLibraryName[sel][sizeof(paletteEditorLibraryName[sel])-1]=0;
    paletteEditorLibraryTags[sel][sizeof(paletteEditorLibraryTags[sel])-1]=0;
    paletteEditorLibrarySelected=sel;
    PaletteEditorRefreshLibraryList(hwndDlg);
    PaletteEditorRefreshCompareSources(hwndDlg);
}

static void PaletteEditorLibraryLoad(HWND hwndDlg)
{
    int sel=(int)SendDlgItemMessage(hwndDlg,IDC_PALEDIT_LIBRARY_LIST,LB_GETCURSEL,0,0);
    if(sel==LB_ERR) sel=paletteEditorLibrarySelected;
    if(sel<0 || sel>=PALEDIT_LIBRARY_MAX || !paletteEditorLibraryValid[sel]) {
        MessageBox(hwndDlg,kPalLibraryNeedSave,kPalEditorTitle,MB_OK|MB_ICONINFORMATION); return;
    }
    PaletteEditorPushUndo();
    memcpy(paletteEditorColors,paletteEditorLibraryColors[sel],64*3);
    PaletteEditorCancelBatchState(hwndDlg);
    PaletteEditorAfterChange(hwndDlg);
    PaletteEditorPushRecent(hwndDlg,paletteEditorLibraryName[sel],paletteEditorColors);
}

static void PaletteEditorLibraryDelete(HWND hwndDlg)
{
    int sel=(int)SendDlgItemMessage(hwndDlg,IDC_PALEDIT_LIBRARY_LIST,LB_GETCURSEL,0,0);
    if(sel==LB_ERR) return;
    paletteEditorLibraryValid[sel]=0;
    memset(paletteEditorLibraryColors[sel],0,64*3);
    memset(paletteEditorLibraryName[sel],0,sizeof(paletteEditorLibraryName[sel]));
    memset(paletteEditorLibraryTags[sel],0,sizeof(paletteEditorLibraryTags[sel]));
    PaletteEditorRefreshLibraryList(hwndDlg);
    PaletteEditorRefreshCompareSources(hwndDlg);
}

static void PaletteEditorRecentLoad(HWND hwndDlg)
{
    int sel=(int)SendDlgItemMessage(hwndDlg,IDC_PALEDIT_RECENT_LIST,LB_GETCURSEL,0,0);
    if(sel==LB_ERR || sel<0 || sel>=paletteEditorRecentCount) { MessageBox(hwndDlg,kPalRecentEmpty,kPalEditorTitle,MB_OK|MB_ICONINFORMATION); return; }
    uint8 temp[64*3]; char name[64];
    memcpy(temp,paletteEditorRecentColors[sel],sizeof(temp));
    strncpy(name,paletteEditorRecentName[sel],sizeof(name)-1); name[sizeof(name)-1]=0;
    PaletteEditorPushUndo(); memcpy(paletteEditorColors,temp,sizeof(temp)); PaletteEditorCancelBatchState(hwndDlg); PaletteEditorAfterChange(hwndDlg);
    PaletteEditorPushRecent(hwndDlg,name,paletteEditorColors);
}

static void PaletteEditorRecentClear(HWND hwndDlg)
{
    paletteEditorRecentCount=0;
    memset(paletteEditorRecentColors,0,sizeof(paletteEditorRecentColors));
    memset(paletteEditorRecentName,0,sizeof(paletteEditorRecentName));
    PaletteEditorRefreshRecentList(hwndDlg);
    PaletteEditorRefreshCompareSources(hwndDlg);
}

static bool PaletteEditorResolveCompare(int source, uint8* out)
{
    if(!out) return false;
    if(source==0) { memcpy(out,paletteEditorColors,64*3); return true; }
    if(source==1) { memcpy(out,paletteEditorBaselineColors,64*3); return true; }
    if(source==2) { FCEUI_GetDefaultPaletteRGB(out); return true; }
    if(source>=100 && source<100+PALEDIT_LIBRARY_MAX) {
        int n=source-100; if(paletteEditorLibraryValid[n]) { memcpy(out,paletteEditorLibraryColors[n],64*3); return true; }
    }
    if(source>=200 && source<200+PALEDIT_RECENT_MAX) {
        int n=source-200; if(n<paletteEditorRecentCount) { memcpy(out,paletteEditorRecentColors[n],64*3); return true; }
    }
    memcpy(out,paletteEditorColors,64*3); return false;
}

static int PaletteEditorComboSelectData(HWND combo, int data)
{
    int count=(int)SendMessage(combo,CB_GETCOUNT,0,0);
    for(int i=0;i<count;++i) if((int)SendMessage(combo,CB_GETITEMDATA,i,0)==data) { SendMessage(combo,CB_SETCURSEL,i,0); return i; }
    SendMessage(combo,CB_SETCURSEL,0,0); return 0;
}

static void PaletteEditorFillCompareCombo(HWND combo, int desired)
{
    if(!combo) return;
    SendMessage(combo,CB_RESETCONTENT,0,0);
    int i=(int)SendMessage(combo,CB_ADDSTRING,0,(LPARAM)"Current Edited"); SendMessage(combo,CB_SETITEMDATA,i,0);
    i=(int)SendMessage(combo,CB_ADDSTRING,0,(LPARAM)"Opened Baseline"); SendMessage(combo,CB_SETITEMDATA,i,1);
    i=(int)SendMessage(combo,CB_ADDSTRING,0,(LPARAM)"FCEUX Default"); SendMessage(combo,CB_SETITEMDATA,i,2);
    for(int n=0;n<PALEDIT_LIBRARY_MAX;++n) if(paletteEditorLibraryValid[n]) {
        char t[100]; sprintf(t,"Library %02d: %s",n+1,paletteEditorLibraryName[n]);
        i=(int)SendMessage(combo,CB_ADDSTRING,0,(LPARAM)t); SendMessage(combo,CB_SETITEMDATA,i,100+n);
    }
    for(int n=0;n<paletteEditorRecentCount;++n) {
        char t[100]; sprintf(t,"Recent %d: %s",n+1,paletteEditorRecentName[n]);
        i=(int)SendMessage(combo,CB_ADDSTRING,0,(LPARAM)t); SendMessage(combo,CB_SETITEMDATA,i,200+n);
    }
    int sel=PaletteEditorComboSelectData(combo,desired);
    (void)sel;
}

static void PaletteEditorRefreshCompareSources(HWND hwndDlg)
{
    int ids[4]={IDC_PALEDIT_COMPARE_A_COMBO,IDC_PALEDIT_COMPARE_B_COMBO,IDC_PALEDIT_COMPARE_C_COMBO,IDC_PALEDIT_COMPARE_D_COMBO};
    for(int s=0;s<4;++s) {
        HWND combo=GetDlgItem(hwndDlg,ids[s]); if(!combo) continue;
        PaletteEditorFillCompareCombo(combo,paletteEditorCompareSource[s]);
        int sel=(int)SendMessage(combo,CB_GETCURSEL,0,0);
        if(sel!=CB_ERR) paletteEditorCompareSource[s]=(int)SendMessage(combo,CB_GETITEMDATA,sel,0);
    }
    HWND view=GetDlgItem(hwndDlg,IDC_PALEDIT_COMPARE_VIEW); if(view) InvalidateRect(view,NULL,TRUE);
}

static void PaletteEditorCompareSelectionChanged(HWND hwndDlg, int slot)
{
    int ids[4]={IDC_PALEDIT_COMPARE_A_COMBO,IDC_PALEDIT_COMPARE_B_COMBO,IDC_PALEDIT_COMPARE_C_COMBO,IDC_PALEDIT_COMPARE_D_COMBO};
    if(slot<0||slot>3) return;
    HWND combo=GetDlgItem(hwndDlg,ids[slot]);
    int sel=(int)SendMessage(combo,CB_GETCURSEL,0,0);
    if(sel!=CB_ERR) paletteEditorCompareSource[slot]=(int)SendMessage(combo,CB_GETITEMDATA,sel,0);
    HWND view=GetDlgItem(hwndDlg,IDC_PALEDIT_COMPARE_VIEW); if(view) InvalidateRect(view,NULL,TRUE);
}

static void PaletteEditorPreviewCompareSlot(HWND hwndDlg, int slot)
{
    if(slot<0||slot>3) return;
    uint8 temp[64*3]; PaletteEditorResolveCompare(paletteEditorCompareSource[slot],temp);
    FCEUI_SetUserPalette(temp,64);
}

static void PaletteEditorDrawCompare(const DRAWITEMSTRUCT* dis)
{
    RECT rc=dis->rcItem;
    FillRect(dis->hDC,&rc,GetSysColorBrush(COLOR_WINDOW));
    const int label=18;
    int usable=(rc.right-rc.left)-label-4; if(usable<64) usable=64;
    int rowH=(rc.bottom-rc.top)/4;
    for(int row=0;row<4;++row) {
        uint8 temp[64*3]; PaletteEditorResolveCompare(paletteEditorCompareSource[row],temp);
        char c=(char)('A'+row); char txt[2]={c,0};
        RECT tr={rc.left+2,rc.top+row*rowH,rc.left+label,rc.top+(row+1)*rowH};
        DrawText(dis->hDC,txt,-1,&tr,DT_CENTER|DT_VCENTER|DT_SINGLELINE);
        for(int i=0;i<64;++i) {
            int x0=rc.left+label+(usable*i)/64;
            int x1=rc.left+label+(usable*(i+1))/64;
            RECT cr={x0,rc.top+row*rowH+2,x1,rc.top+(row+1)*rowH-2};
            HBRUSH br=CreateSolidBrush(RGB(temp[i*3],temp[i*3+1],temp[i*3+2])); FillRect(dis->hDC,&cr,br); DeleteObject(br);
        }
    }
    FrameRect(dis->hDC,&rc,GetSysColorBrush(COLOR_WINDOWFRAME));
}

static bool PaletteWritePNGChunk(FILE* fp, unsigned long size, const char* type, const uint8* data)
{
    uint8 b[4]; b[0]=(uint8)(size>>24); b[1]=(uint8)(size>>16); b[2]=(uint8)(size>>8); b[3]=(uint8)size;
    if(fwrite(b,1,4,fp)!=4 || fwrite(type,1,4,fp)!=4) return false;
    if(size && fwrite(data,1,size,fp)!=size) return false;
    uLong crc=crc32(0L,Z_NULL,0); crc=crc32(crc,(const Bytef*)type,4); if(size) crc=crc32(crc,(const Bytef*)data,size);
    b[0]=(uint8)(crc>>24); b[1]=(uint8)(crc>>16); b[2]=(uint8)(crc>>8); b[3]=(uint8)crc;
    return fwrite(b,1,4,fp)==4;
}

static bool PaletteEditorWritePNG(const char* filename)
{
    const int cell=32,w=16*cell,h=4*cell,stride=w*3+1;
    const unsigned long rawSize=(unsigned long)stride*h;
    uint8* raw=(uint8*)malloc(rawSize); if(!raw) return false;
    for(int y=0;y<h;++y) {
        uint8* row=raw+y*stride; row[0]=0;
        for(int x=0;x<w;++x) {
            int idx=(y/cell)*16+(x/cell); row[1+x*3]=paletteEditorColors[idx*3]; row[2+x*3]=paletteEditorColors[idx*3+1]; row[3+x*3]=paletteEditorColors[idx*3+2];
        }
    }
    uLongf compSize=(uLongf)(rawSize + rawSize/1000 + 13); uint8* comp=(uint8*)malloc(compSize); if(!comp) { free(raw); return false; }
    if(compress2(comp,&compSize,raw,rawSize,Z_BEST_COMPRESSION)!=Z_OK) { free(comp); free(raw); return false; }
    FILE* fp=FCEUD_UTF8fopen(filename,"wb"); if(!fp) { free(comp); free(raw); return false; }
    const uint8 sig[8]={137,80,78,71,13,10,26,10}; bool ok=fwrite(sig,1,8,fp)==8;
    uint8 ihdr[13]={0}; ihdr[0]=(uint8)(w>>24); ihdr[1]=(uint8)(w>>16); ihdr[2]=(uint8)(w>>8); ihdr[3]=(uint8)w; ihdr[4]=(uint8)(h>>24); ihdr[5]=(uint8)(h>>16); ihdr[6]=(uint8)(h>>8); ihdr[7]=(uint8)h; ihdr[8]=8; ihdr[9]=2;
    if(ok) ok=PaletteWritePNGChunk(fp,13,"IHDR",ihdr);
    if(ok) ok=PaletteWritePNGChunk(fp,(unsigned long)compSize,"IDAT",comp);
    if(ok) ok=PaletteWritePNGChunk(fp,0,"IEND",NULL);
    fclose(fp); free(comp); free(raw); return ok;
}

static bool PaletteEditorExportPNG(HWND hwndDlg)
{
    const char filter[]="PNG Image (*.png)\0*.png\0All Files (*.*)\0*.*\0\0";
    char filename[2048]={0}; OPENFILENAME ofn; memset(&ofn,0,sizeof(ofn));
    ofn.lStructSize=sizeof(ofn); ofn.hwndOwner=hwndDlg; ofn.hInstance=fceu_hInstance; ofn.lpstrTitle="Export Palette PNG"; ofn.lpstrFilter=filter; ofn.lpstrFile=filename; ofn.nMaxFile=sizeof(filename); ofn.lpstrDefExt="png"; ofn.Flags=OFN_EXPLORER|OFN_OVERWRITEPROMPT|OFN_HIDEREADONLY;
    if(!GetSaveFileName(&ofn)) return false;
    if(!PaletteEditorWritePNG(filename)) { MessageBox(hwndDlg,kPalPNGError,kPalEditorTitle,MB_OK|MB_ICONERROR); return false; }
    return true;
}

static bool PaletteEditorExportGPL(HWND hwndDlg)
{
    const char filter[]="GIMP Palette (*.gpl)\0*.gpl\0All Files (*.*)\0*.*\0\0";
    char filename[2048]={0}; OPENFILENAME ofn; memset(&ofn,0,sizeof(ofn));
    ofn.lStructSize=sizeof(ofn); ofn.hwndOwner=hwndDlg; ofn.hInstance=fceu_hInstance; ofn.lpstrTitle="Export GIMP Palette"; ofn.lpstrFilter=filter; ofn.lpstrFile=filename; ofn.nMaxFile=sizeof(filename); ofn.lpstrDefExt="gpl"; ofn.Flags=OFN_EXPLORER|OFN_OVERWRITEPROMPT|OFN_HIDEREADONLY;
    if(!GetSaveFileName(&ofn)) return false;
    FILE* fp=FCEUD_UTF8fopen(filename,"wb"); if(!fp) { MessageBox(hwndDlg,kPalGPLError,kPalEditorTitle,MB_OK|MB_ICONERROR); return false; }
    fprintf(fp,"GIMP Palette\nName: FCEUX NES Palette\nColumns: 16\n#\n");
    for(int i=0;i<64;++i) fprintf(fp,"%3d %3d %3d  NES $%02X\n",paletteEditorColors[i*3],paletteEditorColors[i*3+1],paletteEditorColors[i*3+2],i);
    bool ok=!ferror(fp); fclose(fp); if(!ok) MessageBox(hwndDlg,kPalGPLError,kPalEditorTitle,MB_OK|MB_ICONERROR); return ok;
}

static const int kPalEditPageIds[] = {
    GRP_PALEDIT_SELECTED,ST_PALEDIT_INDEX_LABEL,IDC_PALEDIT_INDEX,ST_PALEDIT_ORIGINAL_LABEL,IDC_PALEDIT_ORIGINAL_PREVIEW,ST_PALEDIT_EDITED_LABEL,IDC_PALEDIT_PREVIEW,
    ST_PALEDIT_R_LABEL,IDC_PALEDIT_R_TRACK,IDC_PALEDIT_R_VALUE,ST_PALEDIT_G_LABEL,IDC_PALEDIT_G_TRACK,IDC_PALEDIT_G_VALUE,ST_PALEDIT_B_LABEL,IDC_PALEDIT_B_TRACK,IDC_PALEDIT_B_VALUE,
    ST_PALEDIT_HEX_LABEL,IDC_PALEDIT_HEX_EDIT,BTN_PALEDIT_HEX_SET,BTN_PALEDIT_COPY,BTN_PALEDIT_PASTE,ST_PALEDIT_MODEL_LABEL,IDC_PALEDIT_COLOR_MODEL,ST_PALEDIT_H_LABEL,IDC_PALEDIT_H_TRACK,IDC_PALEDIT_H_VALUE,
    ST_PALEDIT_S_LABEL,IDC_PALEDIT_S_TRACK,IDC_PALEDIT_S_VALUE,IDC_PALEDIT_X_LABEL,IDC_PALEDIT_X_TRACK,IDC_PALEDIT_X_VALUE,CHECK_PALEDIT_COMPARE,
    GRP_PALEDIT_TOOLS,BTN_PALEDIT_UNDO,BTN_PALEDIT_REDO,ST_PALEDIT_PRESET_LABEL,IDC_PALEDIT_PRESET,BTN_PALEDIT_PRESET_LOAD,BTN_PALEDIT_PRESET_SAVE,BTN_PALEDIT_PRESET_CLEAR,
    ST_PALEDIT_HUE_LABEL,IDC_PALEDIT_BATCH_HUE,IDC_PALEDIT_BATCH_HUE_VALUE,ST_PALEDIT_SAT_LABEL,IDC_PALEDIT_BATCH_SAT,IDC_PALEDIT_BATCH_SAT_VALUE,ST_PALEDIT_BRIGHT_LABEL,IDC_PALEDIT_BATCH_BRIGHT,IDC_PALEDIT_BATCH_BRIGHT_VALUE,
    BTN_PALEDIT_BATCH_COMMIT,BTN_PALEDIT_BATCH_RESET,GRP_PALEDIT_FILE,BTN_PALEDIT_LOAD,BTN_PALEDIT_SAVE,BTN_PALEDIT_DEFAULT,ST_PALEDIT_PAL_FORMAT
};
static const int kPalLibraryPageIds[] = { GRP_PALEDIT_LIBRARY,IDC_PALEDIT_LIBRARY_LIST,ST_PALEDIT_LIBRARY_NAME_LABEL,IDC_PALEDIT_LIBRARY_NAME,ST_PALEDIT_LIBRARY_TAGS_LABEL,IDC_PALEDIT_LIBRARY_TAGS,BTN_PALEDIT_LIBRARY_SAVE,BTN_PALEDIT_LIBRARY_LOAD,BTN_PALEDIT_LIBRARY_DELETE,GRP_PALEDIT_RECENT,IDC_PALEDIT_RECENT_LIST,BTN_PALEDIT_RECENT_LOAD,BTN_PALEDIT_RECENT_CLEAR,ST_PALEDIT_LIBRARY_TIP };
static const int kPalComparePageIds[] = { GRP_PALEDIT_COMPARE,ST_PALEDIT_COMPARE_A,IDC_PALEDIT_COMPARE_A_COMBO,BTN_PALEDIT_COMPARE_A_PREVIEW,ST_PALEDIT_COMPARE_B,IDC_PALEDIT_COMPARE_B_COMBO,BTN_PALEDIT_COMPARE_B_PREVIEW,ST_PALEDIT_COMPARE_C,IDC_PALEDIT_COMPARE_C_COMBO,BTN_PALEDIT_COMPARE_C_PREVIEW,ST_PALEDIT_COMPARE_D,IDC_PALEDIT_COMPARE_D_COMBO,BTN_PALEDIT_COMPARE_D_PREVIEW,IDC_PALEDIT_COMPARE_VIEW,BTN_PALEDIT_COMPARE_EDITED,GRP_PALEDIT_EXPORT,BTN_PALEDIT_EXPORT_PNG,BTN_PALEDIT_EXPORT_GPL,ST_PALEDIT_EXPORT_HINT };

static void PaletteEditorShowIds(HWND hwndDlg, const int* ids, int count, bool show)
{
    for(int i=0;i<count;++i) { HWND h=GetDlgItem(hwndDlg,ids[i]); if(h) ShowWindow(h,show?SW_SHOW:SW_HIDE); }
}

static void PaletteEditorSetPage(HWND hwndDlg, int page)
{
    paletteEditorPage=page;
    PaletteEditorShowIds(hwndDlg,kPalEditPageIds,sizeof(kPalEditPageIds)/sizeof(kPalEditPageIds[0]),page==0);
    PaletteEditorShowIds(hwndDlg,kPalLibraryPageIds,sizeof(kPalLibraryPageIds)/sizeof(kPalLibraryPageIds[0]),page==1);
    PaletteEditorShowIds(hwndDlg,kPalComparePageIds,sizeof(kPalComparePageIds)/sizeof(kPalComparePageIds[0]),page==2);
    InvalidateRect(hwndDlg,NULL,TRUE);
}

static bool PaletteEditorLoadFile(HWND hwndDlg)
{
	const char filter[] = "NES Palette (*.pal)\0*.pal\0All Files (*.*)\0*.*\0\0";
	char filename[2048]={0}; OPENFILENAME ofn; memset(&ofn,0,sizeof(ofn));
	ofn.lStructSize=sizeof(ofn); ofn.hwndOwner=hwndDlg; ofn.hInstance=fceu_hInstance; ofn.lpstrTitle="Load 64-Color NES Palette";
	ofn.lpstrFilter=filter; ofn.lpstrFile=filename; ofn.nMaxFile=sizeof(filename); ofn.lpstrDefExt="pal";
	ofn.Flags=OFN_EXPLORER|OFN_FILEMUSTEXIST|OFN_HIDEREADONLY; if(!GetOpenFileName(&ofn)) return false;
	FILE* fp=FCEUD_UTF8fopen(filename,"rb");
	if(!fp) { MessageBox(hwndDlg,"Unable to open the palette file.",kPalEditorTitle,MB_OK|MB_ICONERROR); return false; }
	uint8 temp[64*3]; size_t got=fread(temp,1,sizeof(temp),fp); fclose(fp);
	if(got<sizeof(temp)) { MessageBox(hwndDlg,"The palette must contain at least 64 RGB colours (192 bytes).",kPalEditorTitle,MB_OK|MB_ICONERROR); return false; }
	PaletteEditorPushUndo(); memcpy(paletteEditorColors,temp,sizeof(temp)); PaletteEditorCancelBatchState(hwndDlg); PaletteEditorAfterChange(hwndDlg); PaletteEditorPushRecent(hwndDlg,PaletteEditorBaseName(filename),paletteEditorColors); return true;
}

static bool PaletteEditorSaveFile(HWND hwndDlg)
{
	const char filter[] = "NES Palette (*.pal)\0*.pal\0All Files (*.*)\0*.*\0\0";
	char filename[2048]={0}; OPENFILENAME ofn; memset(&ofn,0,sizeof(ofn));
	ofn.lStructSize=sizeof(ofn); ofn.hwndOwner=hwndDlg; ofn.hInstance=fceu_hInstance; ofn.lpstrTitle="Save 64-Color NES Palette";
	ofn.lpstrFilter=filter; ofn.lpstrFile=filename; ofn.nMaxFile=sizeof(filename); ofn.lpstrDefExt="pal";
	ofn.Flags=OFN_EXPLORER|OFN_OVERWRITEPROMPT|OFN_HIDEREADONLY; if(!GetSaveFileName(&ofn)) return false;
	FILE* fp=FCEUD_UTF8fopen(filename,"wb"); if(!fp) { MessageBox(hwndDlg,"Unable to create the palette file.",kPalEditorTitle,MB_OK|MB_ICONERROR); return false; }
	size_t put=fwrite(paletteEditorColors,1,64*3,fp); fclose(fp);
	if(put!=64*3) { MessageBox(hwndDlg,"The palette file could not be written completely.",kPalEditorTitle,MB_OK|MB_ICONERROR); return false; }
	return true;
}

static RECT PaletteEditorGridCellRect(HWND grid, int index)
{
	RECT client={0}; GetClientRect(grid,&client);
	const int cols=16, rows=4, gap=2;
	int col=index%cols, row=index/cols;
	int totalW=client.right-client.left, totalH=client.bottom-client.top;
	int cellW=(totalW-gap*(cols-1))/cols;
	int cellH=(totalH-gap*(rows-1))/rows;
	int usedW=cellW*cols+gap*(cols-1);
	int usedH=cellH*rows+gap*(rows-1);
	int ox=(totalW-usedW)/2, oy=(totalH-usedH)/2;
	RECT r={ox+col*(cellW+gap),oy+row*(cellH+gap),ox+col*(cellW+gap)+cellW,oy+row*(cellH+gap)+cellH};
	return r;
}

static void PaletteEditorPaintGrid(HWND grid)
{
	PAINTSTRUCT ps; HDC dc=BeginPaint(grid,&ps);
	RECT client; GetClientRect(grid,&client); FillRect(dc,&client,GetSysColorBrush(COLOR_BTNFACE));
	for(int i=0;i<64;++i) {
		RECT r=PaletteEditorGridCellRect(grid,i);
		HBRUSH fill=CreateSolidBrush(RGB(paletteEditorColors[i*3],paletteEditorColors[i*3+1],paletteEditorColors[i*3+2]));
		FillRect(dc,&r,fill); DeleteObject(fill);
		if(i==paletteEditorSelected) {
			HPEN pen=CreatePen(PS_SOLID,2,GetSysColor(COLOR_HIGHLIGHT)); HPEN oldPen=(HPEN)SelectObject(dc,pen);
			HBRUSH oldBrush=(HBRUSH)SelectObject(dc,GetStockObject(NULL_BRUSH));
			Rectangle(dc,r.left,r.top,r.right,r.bottom);
			SelectObject(dc,oldBrush); SelectObject(dc,oldPen); DeleteObject(pen);
		} else FrameRect(dc,&r,GetSysColorBrush(COLOR_WINDOWFRAME));
	}
	EndPaint(grid,&ps);
}

static int PaletteEditorGridHitTest(HWND grid, int x, int y)
{
	POINT pt={x,y};
	for(int i=0;i<64;++i) {
		RECT r=PaletteEditorGridCellRect(grid,i);
		if(PtInRect(&r,pt)) return i;
	}
	return -1;
}

static LRESULT CALLBACK PaletteEditorGridProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
	switch(msg) {
		case WM_PAINT: PaletteEditorPaintGrid(hwnd); return 0;
		case WM_LBUTTONDOWN:
		{
			int index=PaletteEditorGridHitTest(hwnd,(short)LOWORD(lParam),(short)HIWORD(lParam));
			if(index>=0) {
				paletteEditorSelected=index;
				PaletteEditorUpdateSelectedControls(GetParent(hwnd));
				InvalidateRect(hwnd,NULL,FALSE);
				SetFocus(hwnd);
			}
			return 0;
		}
	}
	return paletteEditorGridOldProc ? CallWindowProc(paletteEditorGridOldProc,hwnd,msg,wParam,lParam) : DefWindowProc(hwnd,msg,wParam,lParam);
}

static void PaletteEditorCreateGrid(HWND hwndDlg)
{
	HWND grid=GetDlgItem(hwndDlg,IDC_PALEDIT_GRID);
	if(grid && !paletteEditorGridOldProc) {
		paletteEditorGridOldProc=(WNDPROC)SetWindowLongPtr(grid,GWLP_WNDPROC,(LONG_PTR)PaletteEditorGridProc);
	}
	if(grid) InvalidateRect(grid,NULL,TRUE);
}

static void PaletteEditorDrawColour(const DRAWITEMSTRUCT* dis)
{
	int index=-1;
	if((int)dis->CtlID>=PALEDIT_COLOR_ID_BASE && (int)dis->CtlID<PALEDIT_COLOR_ID_BASE+64) index=(int)dis->CtlID-PALEDIT_COLOR_ID_BASE;
	int r=0,g=0,b=0;
	if(index>=0) { r=paletteEditorColors[index*3]; g=paletteEditorColors[index*3+1]; b=paletteEditorColors[index*3+2]; }
	else if(dis->CtlID==IDC_PALEDIT_PREVIEW) { int base=paletteEditorSelected*3; r=paletteEditorColors[base]; g=paletteEditorColors[base+1]; b=paletteEditorColors[base+2]; }
	else if(dis->CtlID==IDC_PALEDIT_ORIGINAL_PREVIEW) { int base=paletteEditorSelected*3; r=paletteEditorBaselineColors[base]; g=paletteEditorBaselineColors[base+1]; b=paletteEditorBaselineColors[base+2]; }
	RECT rc=dis->rcItem; HBRUSH fill=CreateSolidBrush(RGB(r,g,b)); FillRect(dis->hDC,&rc,fill); DeleteObject(fill);
	if(index==paletteEditorSelected) {
		HPEN pen=CreatePen(PS_SOLID,2,GetSysColor(COLOR_HIGHLIGHT)); HPEN oldPen=(HPEN)SelectObject(dis->hDC,pen); HBRUSH oldBrush=(HBRUSH)SelectObject(dis->hDC,GetStockObject(NULL_BRUSH));
		Rectangle(dis->hDC,rc.left,rc.top,rc.right,rc.bottom); SelectObject(dis->hDC,oldBrush); SelectObject(dis->hDC,oldPen); DeleteObject(pen);
	} else FrameRect(dis->hDC,&rc,GetSysColorBrush(COLOR_WINDOWFRAME));
}

static INT_PTR CALLBACK PaletteEditorCallB(HWND hwndDlg, UINT uMsg, WPARAM wParam, LPARAM lParam)
{
	switch(uMsg)
	{
		case WM_INITDIALOG:
		{
			PaletteEditorCaptureRestorePoint();
			for(int i=0;i<64;++i) FCEUD_GetPalette((uint8)(128+i),&paletteEditorColors[i*3],&paletteEditorColors[i*3+1],&paletteEditorColors[i*3+2]);
			memcpy(paletteEditorBaselineColors,paletteEditorColors,sizeof(paletteEditorColors));
			paletteEditorSelected=0; paletteEditorColorModel=0; PaletteEditorHistoryClear();
			SendDlgItemMessage(hwndDlg,IDC_PALEDIT_R_TRACK,TBM_SETRANGE,TRUE,MAKELONG(0,255));
			SendDlgItemMessage(hwndDlg,IDC_PALEDIT_G_TRACK,TBM_SETRANGE,TRUE,MAKELONG(0,255));
			SendDlgItemMessage(hwndDlg,IDC_PALEDIT_B_TRACK,TBM_SETRANGE,TRUE,MAKELONG(0,255));
			SendDlgItemMessage(hwndDlg,IDC_PALEDIT_H_TRACK,TBM_SETRANGE,TRUE,MAKELONG(0,359));
			SendDlgItemMessage(hwndDlg,IDC_PALEDIT_S_TRACK,TBM_SETRANGE,TRUE,MAKELONG(0,100));
			SendDlgItemMessage(hwndDlg,IDC_PALEDIT_X_TRACK,TBM_SETRANGE,TRUE,MAKELONG(0,100));
			SendDlgItemMessage(hwndDlg,IDC_PALEDIT_BATCH_HUE,TBM_SETRANGE,TRUE,MAKELONG(0,360));
			SendDlgItemMessage(hwndDlg,IDC_PALEDIT_BATCH_SAT,TBM_SETRANGE,TRUE,MAKELONG(0,200));
			SendDlgItemMessage(hwndDlg,IDC_PALEDIT_BATCH_BRIGHT,TBM_SETRANGE,TRUE,MAKELONG(0,200));
			SendDlgItemMessage(hwndDlg,IDC_PALEDIT_COLOR_MODEL,CB_ADDSTRING,0,(LPARAM)"HSV");
			SendDlgItemMessage(hwndDlg,IDC_PALEDIT_COLOR_MODEL,CB_ADDSTRING,0,(LPARAM)"HSL");
			SendDlgItemMessage(hwndDlg,IDC_PALEDIT_COLOR_MODEL,CB_SETCURSEL,0,0);
			PaletteEditorResetBatchControls(hwndDlg); PaletteEditorRefreshPresetCombo(hwndDlg);
			TCITEM tabItem; memset(&tabItem,0,sizeof(tabItem)); tabItem.mask=TCIF_TEXT;
			tabItem.pszText=(char*)"Edit"; TabCtrl_InsertItem(GetDlgItem(hwndDlg,IDC_PALEDIT_TAB),0,&tabItem);
			tabItem.pszText=(char*)"Library"; TabCtrl_InsertItem(GetDlgItem(hwndDlg,IDC_PALEDIT_TAB),1,&tabItem);
			tabItem.pszText=(char*)"Compare & Export"; TabCtrl_InsertItem(GetDlgItem(hwndDlg,IDC_PALEDIT_TAB),2,&tabItem);
			TabCtrl_SetCurSel(GetDlgItem(hwndDlg,IDC_PALEDIT_TAB),0);
			PaletteEditorCreateGrid(hwndDlg); PaletteEditorSetPage(hwndDlg,0); PaletteEditorUpdateSelectedControls(hwndDlg); CenterWindowOnScreen(hwndDlg);
			PostMessage(hwndDlg,WM_PALEDIT_DEFERRED_INIT,0,0);
			return TRUE;
		}
		case WM_PALEDIT_DEFERRED_INIT:
			PaletteEditorRefreshLibraryList(hwndDlg);
			PaletteEditorRefreshRecentList(hwndDlg);
			PaletteEditorRefreshCompareSources(hwndDlg);
			return TRUE;
		case WM_DRAWITEM:
		{
			const DRAWITEMSTRUCT* dis=(const DRAWITEMSTRUCT*)lParam;
			if(dis->CtlID==IDC_PALEDIT_COMPARE_VIEW) { PaletteEditorDrawCompare(dis); return TRUE; }
			if(dis->CtlID==IDC_PALEDIT_PREVIEW || dis->CtlID==IDC_PALEDIT_ORIGINAL_PREVIEW) { PaletteEditorDrawColour(dis); return TRUE; }
			break;
		}
		case WM_NOTIFY:
		{
			LPNMHDR hdr=(LPNMHDR)lParam;
			if(hdr && hdr->idFrom==IDC_PALEDIT_TAB && hdr->code==TCN_SELCHANGE) { PaletteEditorSetPage(hwndDlg,TabCtrl_GetCurSel(GetDlgItem(hwndDlg,IDC_PALEDIT_TAB))); return TRUE; }
			break;
		}
		case WM_HSCROLL:
		{
			HWND src=(HWND)lParam;
			if(src==GetDlgItem(hwndDlg,IDC_PALEDIT_R_TRACK)||src==GetDlgItem(hwndDlg,IDC_PALEDIT_G_TRACK)||src==GetDlgItem(hwndDlg,IDC_PALEDIT_B_TRACK)) { PaletteEditorSetSelectedFromRGB(hwndDlg); return TRUE; }
			if(src==GetDlgItem(hwndDlg,IDC_PALEDIT_H_TRACK)||src==GetDlgItem(hwndDlg,IDC_PALEDIT_S_TRACK)||src==GetDlgItem(hwndDlg,IDC_PALEDIT_X_TRACK)) { PaletteEditorSetSelectedFromModel(hwndDlg); return TRUE; }
			if(src==GetDlgItem(hwndDlg,IDC_PALEDIT_BATCH_HUE)||src==GetDlgItem(hwndDlg,IDC_PALEDIT_BATCH_SAT)||src==GetDlgItem(hwndDlg,IDC_PALEDIT_BATCH_BRIGHT)) { PaletteEditorApplyBatch(hwndDlg); return TRUE; }
			break;
		}
		case WM_COMMAND:
		{
			int id=LOWORD(wParam);
			if(id>=PALEDIT_COLOR_ID_BASE && id<PALEDIT_COLOR_ID_BASE+64 && HIWORD(wParam)==BN_CLICKED) { paletteEditorSelected=id-PALEDIT_COLOR_ID_BASE; PaletteEditorUpdateSelectedControls(hwndDlg); return TRUE; }
			switch(id)
			{
				case IDC_PALEDIT_COLOR_MODEL:
					if(HIWORD(wParam)==CBN_SELCHANGE) { paletteEditorColorModel=(int)SendDlgItemMessage(hwndDlg,IDC_PALEDIT_COLOR_MODEL,CB_GETCURSEL,0,0); PaletteEditorUpdateSelectedControls(hwndDlg); }
					return TRUE;
				case BTN_PALEDIT_HEX_SET: PaletteEditorApplyHex(hwndDlg); return TRUE;
				case BTN_PALEDIT_COPY: PaletteEditorCopyHex(hwndDlg); return TRUE;
				case BTN_PALEDIT_PASTE: PaletteEditorPasteHex(hwndDlg); return TRUE;
				case BTN_PALEDIT_UNDO: PaletteEditorUndoAction(hwndDlg); return TRUE;
				case BTN_PALEDIT_REDO: PaletteEditorRedoAction(hwndDlg); return TRUE;
				case CHECK_PALEDIT_COMPARE: PaletteEditorPreview(hwndDlg); return TRUE;
				case BTN_PALEDIT_BATCH_COMMIT: PaletteEditorCommitBatch(hwndDlg); return TRUE;
				case BTN_PALEDIT_BATCH_RESET: PaletteEditorResetBatch(hwndDlg); return TRUE;
				case IDC_PALEDIT_PRESET:
					if(HIWORD(wParam)==CBN_SELCHANGE) paletteEditorPresetSelected=(int)SendDlgItemMessage(hwndDlg,IDC_PALEDIT_PRESET,CB_GETCURSEL,0,0);
					return TRUE;
				case BTN_PALEDIT_PRESET_LOAD: PaletteEditorLoadPreset(hwndDlg); return TRUE;
				case BTN_PALEDIT_PRESET_SAVE: PaletteEditorSavePreset(hwndDlg); return TRUE;
				case BTN_PALEDIT_PRESET_CLEAR: PaletteEditorClearPreset(hwndDlg); return TRUE;
				case IDC_PALEDIT_LIBRARY_LIST: if(HIWORD(wParam)==LBN_SELCHANGE) PaletteEditorLibrarySelectionChanged(hwndDlg); return TRUE;
				case BTN_PALEDIT_LIBRARY_SAVE: PaletteEditorLibrarySave(hwndDlg); return TRUE;
				case BTN_PALEDIT_LIBRARY_LOAD: PaletteEditorLibraryLoad(hwndDlg); return TRUE;
				case BTN_PALEDIT_LIBRARY_DELETE: PaletteEditorLibraryDelete(hwndDlg); return TRUE;
				case BTN_PALEDIT_RECENT_LOAD: PaletteEditorRecentLoad(hwndDlg); return TRUE;
				case BTN_PALEDIT_RECENT_CLEAR: PaletteEditorRecentClear(hwndDlg); return TRUE;
				case IDC_PALEDIT_COMPARE_A_COMBO: if(HIWORD(wParam)==CBN_SELCHANGE) PaletteEditorCompareSelectionChanged(hwndDlg,0); return TRUE;
				case IDC_PALEDIT_COMPARE_B_COMBO: if(HIWORD(wParam)==CBN_SELCHANGE) PaletteEditorCompareSelectionChanged(hwndDlg,1); return TRUE;
				case IDC_PALEDIT_COMPARE_C_COMBO: if(HIWORD(wParam)==CBN_SELCHANGE) PaletteEditorCompareSelectionChanged(hwndDlg,2); return TRUE;
				case IDC_PALEDIT_COMPARE_D_COMBO: if(HIWORD(wParam)==CBN_SELCHANGE) PaletteEditorCompareSelectionChanged(hwndDlg,3); return TRUE;
				case BTN_PALEDIT_COMPARE_A_PREVIEW: PaletteEditorPreviewCompareSlot(hwndDlg,0); return TRUE;
				case BTN_PALEDIT_COMPARE_B_PREVIEW: PaletteEditorPreviewCompareSlot(hwndDlg,1); return TRUE;
				case BTN_PALEDIT_COMPARE_C_PREVIEW: PaletteEditorPreviewCompareSlot(hwndDlg,2); return TRUE;
				case BTN_PALEDIT_COMPARE_D_PREVIEW: PaletteEditorPreviewCompareSlot(hwndDlg,3); return TRUE;
				case BTN_PALEDIT_COMPARE_EDITED: PaletteEditorShowEdited(hwndDlg); PaletteEditorPreview(hwndDlg); return TRUE;
				case BTN_PALEDIT_EXPORT_PNG: PaletteEditorExportPNG(hwndDlg); return TRUE;
				case BTN_PALEDIT_EXPORT_GPL: PaletteEditorExportGPL(hwndDlg); return TRUE;
				case BTN_PALEDIT_LOAD: PaletteEditorLoadFile(hwndDlg); return TRUE;
				case BTN_PALEDIT_SAVE: PaletteEditorSaveFile(hwndDlg); return TRUE;
				case BTN_PALEDIT_DEFAULT:
					PaletteEditorPushUndo(); FCEUI_GetDefaultPaletteRGB(paletteEditorColors); PaletteEditorCancelBatchState(hwndDlg); PaletteEditorAfterChange(hwndDlg); return TRUE;
				case BTN_PALEDIT_APPLY:
					PaletteEditorCommitBatch(hwndDlg); PaletteEditorCommit(hwndDlg); return TRUE;
				case IDOK:
					PaletteEditorCommitBatch(hwndDlg); PaletteEditorCommit(hwndDlg); DestroyWindow(hwndDlg); return TRUE;
				case IDCANCEL:
					PaletteEditorRestorePoint(); DestroyWindow(hwndDlg); return TRUE;
			}
			break;
		}
		case WM_CLOSE: PaletteEditorRestorePoint(); DestroyWindow(hwndDlg); return TRUE;
		case WM_DESTROY: paletteEditorGridOldProc=NULL; hWndPaletteEditor=NULL; return TRUE;
	}
	return FALSE;
}

static void ConfigPaletteEditor()
{
	if(!hWndPaletteEditor) {
		hWndPaletteEditor=CreateDialog(fceu_hInstance,"PALETTEEDITOR",hAppWnd,PaletteEditorCallB);
		if(hWndPaletteEditor) { ShowWindow(hWndPaletteEditor,SW_SHOW); UpdateWindow(hWndPaletteEditor); SetForegroundWindow(hWndPaletteEditor); }
	}
	else { ShowWindow(hWndPaletteEditor,SW_SHOW); SetForegroundWindow(hWndPaletteEditor); }
}


/**
* Callback function for the palette configuration dialog.
**/
INT_PTR CALLBACK PaletteConCallB(HWND hwndDlg, UINT uMsg, WPARAM wParam, LPARAM lParam)
{
	char text[40];
	switch(uMsg)
	{
		case WM_INITDIALOG:

			if(ntsccol_enable)
				CheckDlgButton(hwndDlg, CHECK_PALETTE_ENABLED, BST_CHECKED);

			if(paldeemphswap)
				CheckDlgButton(hwndDlg, CHECK_DEEMPH_SWAP, BST_CHECKED);

			if(force_grayscale)
				CheckDlgButton(hwndDlg, CHECK_PALETTE_GRAYSCALE, BST_CHECKED);

			if (eoptions & EO_CPALETTE)
				CheckDlgButton(hwndDlg, CHECK_PALETTE_CUSTOM, BST_CHECKED);

			SendDlgItemMessage(hwndDlg, CTL_TINT_TRACKBAR,       TBM_SETRANGE, 1, MAKELONG(0, 128));
			SendDlgItemMessage(hwndDlg, CTL_HUE_TRACKBAR,        TBM_SETRANGE, 1, MAKELONG(0, 128));
			SendDlgItemMessage(hwndDlg, CTL_PALNOTCH_TRACKBAR,   TBM_SETRANGE, 1, MAKELONG(0, 100));
			SendDlgItemMessage(hwndDlg, CTL_PALSAT_TRACKBAR,     TBM_SETRANGE, 1, MAKELONG(0, 200));
			SendDlgItemMessage(hwndDlg, CTL_PALSHARP_TRACKBAR,   TBM_SETRANGE, 1, MAKELONG(0,  50));
			SendDlgItemMessage(hwndDlg, CTL_PALCONTRAST_TRACKBAR,TBM_SETRANGE, 1, MAKELONG(0, 200));
			SendDlgItemMessage(hwndDlg, CTL_PALBRIGHT_TRACKBAR,  TBM_SETRANGE, 1, MAKELONG(0, 100));

			FCEUI_GetNTSCTH(&ntsctint, &ntschue);
			sprintf(text, "Notch: %d%%", palnotch);
			SendDlgItemMessage(hwndDlg, STATIC_NOTCHVALUE,   WM_SETTEXT, 0, (LPARAM) text);
			sprintf(text, "Saturation: %d%%", palsaturation);
			SendDlgItemMessage(hwndDlg, STATIC_SATVALUE,     WM_SETTEXT, 0, (LPARAM) text);
			sprintf(text, "Sharpness: %d%%", palsharpness);
			SendDlgItemMessage(hwndDlg, STATIC_SHARPVALUE,   WM_SETTEXT, 0, (LPARAM) text);
			sprintf(text, "Contrast: %d%%", palcontrast);
			SendDlgItemMessage(hwndDlg, STATIC_CONTRASTVALUE,WM_SETTEXT, 0, (LPARAM) text);
			sprintf(text, "Brightness: %d%%", palbrightness);
			SendDlgItemMessage(hwndDlg, STATIC_BRIGHTVALUE,  WM_SETTEXT, 0, (LPARAM) text);

			SendDlgItemMessage(hwndDlg, CTL_TINT_TRACKBAR,       TBM_SETPOS, 1, ntsctint);
			SendDlgItemMessage(hwndDlg, CTL_HUE_TRACKBAR,        TBM_SETPOS, 1, ntschue);
			SendDlgItemMessage(hwndDlg, CTL_PALNOTCH_TRACKBAR,   TBM_SETPOS, 1, palnotch);
			SendDlgItemMessage(hwndDlg, CTL_PALSAT_TRACKBAR,     TBM_SETPOS, 1, palsaturation);
			SendDlgItemMessage(hwndDlg, CTL_PALSHARP_TRACKBAR,   TBM_SETPOS, 1, palsharpness);
			SendDlgItemMessage(hwndDlg, CTL_PALCONTRAST_TRACKBAR,TBM_SETPOS, 1, palcontrast);
			SendDlgItemMessage(hwndDlg, CTL_PALBRIGHT_TRACKBAR,  TBM_SETPOS, 1, palbrightness);

			CenterWindowOnScreen(hwndDlg);

			EnableWindow(GetDlgItem(hwndDlg, 65463), ntsccol_enable);
			EnableWindow(GetDlgItem(hwndDlg, 64395), ntsccol_enable);
			EnableWindow(GetDlgItem(hwndDlg, CTL_HUE_TRACKBAR), ntsccol_enable);
			EnableWindow(GetDlgItem(hwndDlg, CTL_TINT_TRACKBAR), ntsccol_enable);

			break;

		case WM_NOTIFY:
		{
			LPNMHDR hdr=(LPNMHDR)lParam;
			if(hdr && hdr->idFrom==IDC_PALEDIT_TAB && hdr->code==TCN_SELCHANGE) { PaletteEditorSetPage(hwndDlg,TabCtrl_GetCurSel(GetDlgItem(hwndDlg,IDC_PALEDIT_TAB))); return TRUE; }
			break;
		}
		case WM_HSCROLL:
			ntsctint      = SendDlgItemMessage(hwndDlg, CTL_TINT_TRACKBAR,       TBM_GETPOS, 0, (LPARAM)(LPSTR)0);
			ntschue       = SendDlgItemMessage(hwndDlg, CTL_HUE_TRACKBAR,        TBM_GETPOS, 0, (LPARAM)(LPSTR)0);
			palnotch      = SendDlgItemMessage(hwndDlg, CTL_PALNOTCH_TRACKBAR,   TBM_GETPOS, 0, (LPARAM)(LPSTR)0);
			palsaturation = SendDlgItemMessage(hwndDlg, CTL_PALSAT_TRACKBAR,     TBM_GETPOS, 0, (LPARAM)(LPSTR)0);
			palsharpness  = SendDlgItemMessage(hwndDlg, CTL_PALSHARP_TRACKBAR,   TBM_GETPOS, 0, (LPARAM)(LPSTR)0);
			palcontrast   = SendDlgItemMessage(hwndDlg, CTL_PALCONTRAST_TRACKBAR,TBM_GETPOS, 0, (LPARAM)(LPSTR)0);
			palbrightness = SendDlgItemMessage(hwndDlg, CTL_PALBRIGHT_TRACKBAR,  TBM_GETPOS, 0, (LPARAM)(LPSTR)0);
			FCEUI_SetNTSCTH(ntsccol_enable, ntsctint, ntschue);

			sprintf(text, "Notch: %d%%", palnotch);
			SendDlgItemMessage(hwndDlg, STATIC_NOTCHVALUE,   WM_SETTEXT, 0, (LPARAM) text);
			sprintf(text, "Saturation: %d%%", palsaturation);
			SendDlgItemMessage(hwndDlg, STATIC_SATVALUE,     WM_SETTEXT, 0, (LPARAM) text);
			sprintf(text, "Sharpness: %d%%", palsharpness);
			SendDlgItemMessage(hwndDlg, STATIC_SHARPVALUE,   WM_SETTEXT, 0, (LPARAM) text);
			sprintf(text, "Contrast: %d%%", palcontrast);
			SendDlgItemMessage(hwndDlg, STATIC_CONTRASTVALUE,WM_SETTEXT, 0, (LPARAM) text);
			sprintf(text, "Brightness: %d%%", palbrightness);
			SendDlgItemMessage(hwndDlg, STATIC_BRIGHTVALUE,  WM_SETTEXT, 0, (LPARAM) text);
			break;

		case WM_CLOSE:
		case WM_QUIT:
			goto gornk;

		case WM_COMMAND:
			if(!(wParam>>16))
			{
				switch(wParam&0xFFFF)
				{
					case CHECK_PALETTE_ENABLED:
						ntsccol_enable ^= 1;
						FCEUI_SetNTSCTH(ntsccol_enable, ntsctint, ntschue); // it recalculates everything, use it for PAL block too!
						EnableWindow(GetDlgItem(hwndDlg, 65463), ntsccol_enable);
						EnableWindow(GetDlgItem(hwndDlg, 64395), ntsccol_enable);
						EnableWindow(GetDlgItem(hwndDlg, CTL_HUE_TRACKBAR), ntsccol_enable);
						EnableWindow(GetDlgItem(hwndDlg, CTL_TINT_TRACKBAR), ntsccol_enable);

						break;

					case CHECK_PALETTE_GRAYSCALE:
						force_grayscale ^= 1;
						FCEUI_SetNTSCTH(ntsccol_enable, ntsctint, ntschue);
						break;

					case CHECK_DEEMPH_SWAP:
						paldeemphswap ^= 1;
						FCEUI_SetNTSCTH(ntsccol_enable, ntsctint, ntschue);
						break;

					case CHECK_PALETTE_CUSTOM:
					{
						if (eoptions & EO_CPALETTE)
						{
							//disable user palette
							FCEUI_SetUserPalette(0,0);
							eoptions &= ~EO_CPALETTE;
						} else
						{
							//switch to user palette (even if it isn't loaded yet!?)
							FCEUI_SetUserPalette(cpalette,64); //just have to guess the size I guess
							eoptions |= EO_CPALETTE;
						}
						break;
					}

					case BTN_PALETTE_LOAD:
						if(LoadPaletteFile())
							CheckDlgButton(hwndDlg, CHECK_PALETTE_CUSTOM, BST_CHECKED);
						break;

					case BTN_PALETTE_EDITOR:
						ConfigPaletteEditor();
						break;

					case BTN_PALETTE_RESET:
						palnotch      = 100;
						palsaturation = 100;
						palsharpness  = 0;
						palcontrast   = 100;
						palbrightness = 50;

						sprintf(text, "Notch: %d%%", palnotch);
						SendDlgItemMessage(hwndDlg, STATIC_NOTCHVALUE, WM_SETTEXT, 0, (LPARAM) text);
						sprintf(text, "Saturation: %d%%", palsaturation);
						SendDlgItemMessage(hwndDlg, STATIC_SATVALUE, WM_SETTEXT, 0, (LPARAM) text);
						sprintf(text, "Sharpness: %d%%", palsharpness);
						SendDlgItemMessage(hwndDlg, STATIC_SHARPVALUE, WM_SETTEXT, 0, (LPARAM) text);
						sprintf(text, "Contrast: %d%%", palcontrast);
						SendDlgItemMessage(hwndDlg, STATIC_CONTRASTVALUE,WM_SETTEXT, 0, (LPARAM) text);
						sprintf(text, "Brightness: %d%%", palbrightness);
						SendDlgItemMessage(hwndDlg, STATIC_BRIGHTVALUE,  WM_SETTEXT, 0, (LPARAM) text);

						SendDlgItemMessage(hwndDlg, CTL_PALNOTCH_TRACKBAR,   TBM_SETPOS, 1, palnotch);
						SendDlgItemMessage(hwndDlg, CTL_PALSAT_TRACKBAR,     TBM_SETPOS, 1, palsaturation);
						SendDlgItemMessage(hwndDlg, CTL_PALSHARP_TRACKBAR,   TBM_SETPOS, 1, palsharpness);
						SendDlgItemMessage(hwndDlg, CTL_PALCONTRAST_TRACKBAR,TBM_SETPOS, 1, palcontrast);
						SendDlgItemMessage(hwndDlg, CTL_PALBRIGHT_TRACKBAR,  TBM_SETPOS, 1, palbrightness);

						FCEUI_SetNTSCTH(ntsccol_enable, ntsctint, ntschue);
						break;

					case BUTTON_CLOSE:
gornk:
						DestroyWindow(hwndDlg);
						hWndPal = 0; // Yay for user race conditions.
						break;
				}
			}
	}

	return 0;
}

/**
* Shows palette configuration dialog.
**/
void ConfigPalette()
{
	if(!hWndPal)
		hWndPal = CreateDialog(fceu_hInstance, "PALCONFIG", hAppWnd, PaletteConCallB);
	else
		SetFocus(hWndPal);
}

