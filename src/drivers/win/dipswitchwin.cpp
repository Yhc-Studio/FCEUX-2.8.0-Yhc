#include "common.h"
#include "main.h"
#include "resource.h"
#include "dipswitchwin.h"
#include "../../dipswitch.h"
#include "../../driver.h"

#include <cstdio>
#include <cstdarg>
#include <cstdlib>
#include <string>

#define DIP_MAX_DYNAMIC_SETTINGS 11
#define IDC_DIP_SETTING_LABEL_BASE  1580
#define IDC_DIP_SETTING_COMBO_BASE  1600


static std::wstring Utf8ToWide(const std::string& text) {
	if (text.empty()) return std::wstring();
	int n = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, NULL, 0);
	if (n <= 1) return std::wstring();
	std::wstring out((size_t)n, L'\0');
	MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, &out[0], n);
	if (!out.empty() && out.back() == L'\0') out.pop_back();
	return out;
}

static uint32 pendingDIPValue = 0;
static int dynamicSettingCount = 0;

static RECT DIPDluRect(HWND hDlg, int x, int y, int w, int h) {
	RECT r = { x, y, x + w, y + h };
	MapDialogRect(hDlg, &r);
	return r;
}

static void DIPMoveItemDLU(HWND hDlg, int id, int x, int y, int w, int h) {
	HWND item = GetDlgItem(hDlg, id);
	if (!item) return;
	RECT r = DIPDluRect(hDlg, x, y, w, h);
	MoveWindow(item, r.left, r.top, r.right - r.left, r.bottom - r.top, TRUE);
}

static void DIPResizeAndCenter(HWND hDlg, int widthDLU, int heightDLU) {
	RECT client = DIPDluRect(hDlg, 0, 0, widthDLU, heightDLU);
	RECT wnd = { 0, 0, client.right - client.left, client.bottom - client.top };
	DWORD style = (DWORD)GetWindowLongPtr(hDlg, GWL_STYLE);
	DWORD exStyle = (DWORD)GetWindowLongPtr(hDlg, GWL_EXSTYLE);
	AdjustWindowRectEx(&wnd, style, FALSE, exStyle);
	int width = wnd.right - wnd.left;
	int height = wnd.bottom - wnd.top;

	RECT anchor = { 0, 0, 0, 0 };
	RECT work = { 0, 0, 0, 0 };
	HWND parent = GetParent(hDlg);
	BOOL haveParent = parent && GetWindowRect(parent, &anchor);

	/* Keep compatibility with the old Win32 SDK target used by this FCEUX
	 * project.  MonitorFromRect/MONITORINFO are intentionally avoided here:
	 * the dialog only needs to be centered and kept on the primary work area. */
	if (!SystemParametersInfo(SPI_GETWORKAREA, 0, &work, 0)) {
		work.left = 0;
		work.top = 0;
		work.right = GetSystemMetrics(SM_CXSCREEN);
		work.bottom = GetSystemMetrics(SM_CYSCREEN);
	}
	if (!haveParent) anchor = work;

	int x = anchor.left + ((anchor.right - anchor.left) - width) / 2;
	int y = anchor.top + ((anchor.bottom - anchor.top) - height) / 2;
	if (!haveParent) {
		if (x < work.left) x = work.left;
		if (y < work.top) y = work.top;
		if (x + width > work.right) x = work.right - width;
		if (y + height > work.bottom) y = work.bottom - height;
	}
	SetWindowPos(hDlg, NULL, x, y, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
}

static void LayoutDIPDialog(HWND hDlg) {
	/* Phase 1.2: keep the NRS-style dynamic height, but use a narrower
	 * two-column layout. Header fields are stacked so long mapper/game text
	 * no longer forces a 420-DLU-wide window. */
	const int dialogWidth = 350;
	const int rowStart = 101;
	const int rowStep = 18;
	const int labelX = 18;
	const int labelW = 108;
	const int comboX = 132;
	const int comboW = 206;

	DIPMoveItemDLU(hDlg, IDC_DIP_ENABLE_STATUS, 12, 10, 326, 12);
	DIPMoveItemDLU(hDlg, IDC_DIP_GAME_NAME, 12, 25, 326, 12);
	DIPMoveItemDLU(hDlg, IDC_DIP_CRC, 12, 40, 326, 12);
	DIPMoveItemDLU(hDlg, IDC_DIP_ADAPTER, 12, 55, 326, 12);
	DIPMoveItemDLU(hDlg, IDC_DIP_RAW_VALUE, 62, 70, 74, 14);
	DIPMoveItemDLU(hDlg, IDC_DIP_CURRENT_VALUE, 144, 73, 112, 12);
	DIPMoveItemDLU(hDlg, IDC_DIP_RESTORE_DEFAULT, 264, 69, 74, 16);

	for (int i = 0; i < dynamicSettingCount; ++i) {
		DIPMoveItemDLU(hDlg, IDC_DIP_SETTING_LABEL_BASE + i,
			labelX, rowStart + i * rowStep + 3, labelW, 12);
		DIPMoveItemDLU(hDlg, IDC_DIP_SETTING_COMBO_BASE + i,
			comboX, rowStart + i * rowStep, comboW, 110);
	}

	int contentBottom = dynamicSettingCount > 0 ? rowStart + dynamicSettingCount * rowStep : 99;
	int noteY = contentBottom + 8;
	int buttonY = noteY + 30;
	int dialogHeight = buttonY + 26;

	DIPMoveItemDLU(hDlg, IDC_DIP_NOTE, 12, noteY, 326, 24);
	DIPMoveItemDLU(hDlg, IDC_DIP_APPLY, 104, buttonY, 50, 18);
	DIPMoveItemDLU(hDlg, IDC_DIP_APPLY_RESET, 158, buttonY, 68, 18);
	DIPMoveItemDLU(hDlg, IDOK, 232, buttonY, 48, 18);
	DIPMoveItemDLU(hDlg, IDCANCEL, 284, buttonY, 54, 18);

	DIPResizeAndCenter(hDlg, dialogWidth, dialogHeight);
}

static void SetTextF(HWND hDlg, int id, const char* fmt, ...) {
	char buf[512];
	va_list ap;
	va_start(ap, fmt);
	_vsnprintf(buf, sizeof(buf) - 1, fmt, ap);
	va_end(ap);
	buf[sizeof(buf) - 1] = 0;
	SetDlgItemTextA(hDlg, id, buf);
}

static void UpdateRawEdit(HWND hDlg) {
	SetTextF(hDlg, IDC_DIP_RAW_VALUE, "0x%08X", (unsigned)pendingDIPValue);
}

static void UpdateSettingCombos(HWND hDlg) {
	const FCEUDIPGame* game = FCEU_DIP_GetGame();
	if (!game) return;
	for (int i = 0; i < dynamicSettingCount && i < (int)game->settings.size(); ++i) {
		const FCEUDIPSetting& st = game->settings[i];
		HWND combo = GetDlgItem(hDlg, IDC_DIP_SETTING_COMBO_BASE + i);
		int sel = -1;
		for (int c = 0; c < (int)st.choices.size(); ++c) {
			if ((pendingDIPValue & st.mask) == (st.choices[c].value & st.mask)) {
				sel = c;
				break;
			}
		}
		SendMessage(combo, CB_SETCURSEL, sel, 0);
	}
	UpdateRawEdit(hDlg);
}

static void CreateSettingRows(HWND hDlg) {
	const FCEUDIPGame* game = FCEU_DIP_GetGame();
	if (!game) return;
	HFONT font = (HFONT)SendMessage(hDlg, WM_GETFONT, 0, 0);
	dynamicSettingCount = (int)game->settings.size();
	if (dynamicSettingCount > DIP_MAX_DYNAMIC_SETTINGS) dynamicSettingCount = DIP_MAX_DYNAMIC_SETTINGS;

	for (int i = 0; i < dynamicSettingCount; ++i) {
		const FCEUDIPSetting& st = game->settings[i];
		std::wstring stName = Utf8ToWide(st.name);
		RECT labelRect = DIPDluRect(hDlg, 18, 101 + i * 18 + 3, 108, 12);
		RECT comboRect = DIPDluRect(hDlg, 132, 101 + i * 18, 206, 110);
		HWND label = CreateWindowExW(0, L"STATIC", stName.c_str(),
			WS_CHILD | WS_VISIBLE | SS_LEFT,
			labelRect.left, labelRect.top, labelRect.right - labelRect.left, labelRect.bottom - labelRect.top,
			hDlg, (HMENU)(INT_PTR)(IDC_DIP_SETTING_LABEL_BASE + i), fceu_hInstance, NULL);
		HWND combo = CreateWindowExW(0, L"COMBOBOX", L"",
			WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL,
			comboRect.left, comboRect.top, comboRect.right - comboRect.left, comboRect.bottom - comboRect.top,
			hDlg, (HMENU)(INT_PTR)(IDC_DIP_SETTING_COMBO_BASE + i), fceu_hInstance, NULL);
		if (font) {
			SendMessage(label, WM_SETFONT, (WPARAM)font, TRUE);
			SendMessage(combo, WM_SETFONT, (WPARAM)font, TRUE);
		}
		for (int c = 0; c < (int)st.choices.size(); ++c) {
			std::wstring choiceName = Utf8ToWide(st.choices[c].name);
			SendMessageW(combo, CB_ADDSTRING, 0, (LPARAM)choiceName.c_str());
		}
	}
	UpdateSettingCombos(hDlg);
}

static uint32 ReadRawValue(HWND hDlg, uint32 fallback) {
	char buf[64] = { 0 };
	GetDlgItemTextA(hDlg, IDC_DIP_RAW_VALUE, buf, sizeof(buf));
	char* endp = NULL;
	unsigned long v = strtoul(buf, &endp, 0);
	return (endp && endp != buf) ? (uint32)v : fallback;
}

static void ApplyPending(HWND hDlg, bool resetAfter) {
	if (!FCEU_DIP_IsEnabled()) {
		MessageBoxA(hDlg, "Enable Config > Enable > DIP Switch first.", "DIP Switch", MB_OK | MB_ICONINFORMATION);
		return;
	}
	if (!FCEU_DIP_HasAdapter()) {
		MessageBoxA(hDlg,
			"This mapper does not expose a unified DIP adapter yet.\nThe database entry can be viewed, but cannot be applied safely.",
			"DIP Switch", MB_OK | MB_ICONWARNING);
		return;
	}
	pendingDIPValue = ReadRawValue(hDlg, pendingDIPValue);
	FCEU_DIP_SetValue(pendingDIPValue);
	pendingDIPValue = FCEU_DIP_GetValue();
	if (resetAfter) {
		FCEUI_ResetNES();
		pendingDIPValue = FCEU_DIP_GetValue();
	}
	SetTextF(hDlg, IDC_DIP_CURRENT_VALUE, "Current: 0x%08X", (unsigned)FCEU_DIP_GetValue());
	UpdateSettingCombos(hDlg);
}

static INT_PTR CALLBACK DIPSwitchDlgProc(HWND hDlg, UINT msg, WPARAM wParam, LPARAM lParam) {
	switch (msg) {
	case WM_INITDIALOG:
	{
		const FCEUDIPGame* game = FCEU_DIP_GetGame();
		pendingDIPValue = FCEU_DIP_GetValue();
		dynamicSettingCount = 0;
		SetTextF(hDlg, IDC_DIP_ENABLE_STATUS, "Enable lock: %s", FCEU_DIP_IsEnabled() ? "ON" : "OFF");
		SetTextF(hDlg, IDC_DIP_ADAPTER, "Mapper adapter: %s", FCEU_DIP_HasAdapter() ? FCEU_DIP_GetAdapterName() : "Not available");
		if (game) {
			std::wstring gameName = Utf8ToWide(game->name);
			SetDlgItemTextW(hDlg, IDC_DIP_GAME_NAME, (std::wstring(L"Game: ") + gameName).c_str());
			SetTextF(hDlg, IDC_DIP_CRC, "PRG CRC32: %08X", (unsigned)game->prgCRC32);
			CreateSettingRows(hDlg);
		} else {
			SetDlgItemTextA(hDlg, IDC_DIP_GAME_NAME, "Game: no dip.cfg database match");
			SetDlgItemTextA(hDlg, IDC_DIP_CRC, "Use Raw Value for legacy mapper DIP locking.");
			UpdateRawEdit(hDlg);
		}
		SetTextF(hDlg, IDC_DIP_CURRENT_VALUE, "Current: 0x%08X", (unsigned)FCEU_DIP_GetValue());
		SetDlgItemTextA(hDlg, IDC_DIP_NOTE,
			"When Config > Enable > DIP Switch is ON, Reset and Power preserve this value.\r\n"
			"Database settings use dip.cfg PRG-CRC entries; unmatched boards use the mapper's legacy raw value.");
		EnableWindow(GetDlgItem(hDlg, IDC_DIP_APPLY), FCEU_DIP_HasAdapter() && FCEU_DIP_IsEnabled());
		EnableWindow(GetDlgItem(hDlg, IDC_DIP_APPLY_RESET), FCEU_DIP_HasAdapter() && FCEU_DIP_IsEnabled());
		LayoutDIPDialog(hDlg);
		return TRUE;
	}
	case WM_COMMAND:
	{
		int id = LOWORD(wParam);
		int code = HIWORD(wParam);
		if (id >= IDC_DIP_SETTING_COMBO_BASE && id < IDC_DIP_SETTING_COMBO_BASE + dynamicSettingCount && code == CBN_SELCHANGE) {
			const FCEUDIPGame* game = FCEU_DIP_GetGame();
			int i = id - IDC_DIP_SETTING_COMBO_BASE;
			if (game && i < (int)game->settings.size()) {
				int sel = (int)SendDlgItemMessage(hDlg, id, CB_GETCURSEL, 0, 0);
				const FCEUDIPSetting& st = game->settings[i];
				if (sel >= 0 && sel < (int)st.choices.size()) {
					pendingDIPValue = (pendingDIPValue & ~st.mask) | (st.choices[sel].value & st.mask);
					UpdateRawEdit(hDlg);
				}
			}
			return TRUE;
		}
		switch (id) {
		case IDC_DIP_RESTORE_DEFAULT:
			pendingDIPValue = FCEU_DIP_GetDefaultValue();
			UpdateSettingCombos(hDlg);
			return TRUE;
		case IDC_DIP_APPLY:
			ApplyPending(hDlg, false);
			return TRUE;
		case IDC_DIP_APPLY_RESET:
			ApplyPending(hDlg, true);
			return TRUE;
		case IDOK:
			if (FCEU_DIP_IsEnabled()) ApplyPending(hDlg, false);
			EndDialog(hDlg, IDOK);
			return TRUE;
		case IDCANCEL:
			EndDialog(hDlg, IDCANCEL);
			return TRUE;
		}
		break;
	}
	}
	return FALSE;
}

void OpenDIPSwitchDialog(HWND parent) {
	DialogBox(fceu_hInstance, "DIPSWITCHCONFIG", parent, DIPSwitchDlgProc);
}
