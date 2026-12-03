#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <objbase.h>

#include <algorithm>
#include <cstdio>
#include <thread>

#include "pipeline.h"

namespace {

enum Id { kOpen = 100, kPaste, kDemo, kEnhance, kSavePng, kSaveJpg, kBoxes, kFaceList, kStrength, kAll };
constexpr UINT WM_APP_PROGRESS = WM_APP + 1;  // lParam: std::wstring*
constexpr UINT WM_APP_DETECTED = WM_APP + 2;  // lParam: std::vector<Face>*
constexpr UINT WM_APP_DONE = WM_APP + 3;      // lParam: Done*

struct Done {
    Result result;
    Image composite;
    std::wstring error;
    bool cancelled = false;
};

struct App {
    HWND wnd = nullptr, status, bar, list, strength, label, boxes, all;
    HWND buttons[6] = {};
    HFONT font = nullptr;
    int dpi = 96;

    std::unique_ptr<Pipeline> pipeline;
    std::thread worker;
    std::atomic<bool> cancel{false};
    bool busy = false;

    Image photo;        // as opened
    Result result;      // valid once enhanced
    Image composite;    // HD result
    std::vector<Face> detected;
    float split = 0.5f; // before/after divider, 0..1 of the picture
    bool dragging = false;
    RECT picture{};     // where the photo is drawn
    bool enhancing = false;
    HBITMAP before = nullptr, after = nullptr;  // screen-sized previews
    SIZE previewSize{};
} app;

void DropPreviews() {
    if (app.before) DeleteObject(app.before);
    if (app.after) DeleteObject(app.after);
    app.before = app.after = nullptr;
}

int S(int v) { return MulDiv(v, app.dpi, 96); }

std::wstring ExeDir() {
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring s = path;
    return s.substr(0, s.find_last_of(L'\\'));
}

// Looks next to the executable, then in parent folders (development layout).
std::wstring FindUp(const std::wstring& relative) {
    std::wstring dir = ExeDir();
    for (int i = 0; i < 4; ++i) {
        const std::wstring p = dir + L"\\" + relative;
        if (GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES) return p;
        dir = dir.substr(0, dir.find_last_of(L'\\'));
    }
    return ExeDir() + L"\\" + relative;
}

std::wstring Widen(const char* s) {
    const int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0);
    std::wstring w(n > 0 ? n - 1 : 0, L'\0');
    if (n > 1) MultiByteToWideChar(CP_UTF8, 0, s, -1, w.data(), n);
    return w;
}

void SetStatus(const std::wstring& s) { SetWindowTextW(app.status, s.c_str()); }

void Error(const std::wstring& s) {
    SetStatus(s);
    MessageBoxW(app.wnd, s.c_str(), L"FaceRestore", MB_ICONERROR);
}

std::vector<Face>& Faces() { return app.composite.empty() ? app.detected : app.result.faces; }

void UpdateControls() {
    const bool has = !app.photo.empty(), done = !app.composite.empty();
    for (int i = 0; i < 3; ++i) EnableWindow(app.buttons[i], !app.busy);
    const bool running = app.busy && app.enhancing;
    SetWindowTextW(app.buttons[3], running ? L"Cancel" : L"Enhance");
    EnableWindow(app.buttons[3], running || (has && !app.busy));
    EnableWindow(app.buttons[4], done && !app.busy);
    EnableWindow(app.buttons[5], done && !app.busy);
    const bool sel = done && !app.busy && ListBox_GetCurSel(app.list) >= 0;
    EnableWindow(app.strength, sel);
    EnableWindow(app.all, sel);
    ShowWindow(app.bar, app.busy ? SW_SHOW : SW_HIDE);
}

void ShowSelectedStrength() {
    const int i = ListBox_GetCurSel(app.list);
    std::wstring text = L"Face strength";
    if (i >= 0 && i < int(Faces().size())) {
        const int pct = int(Faces()[i].strength * 100 + 0.5f);
        SendMessageW(app.strength, TBM_SETPOS, TRUE, pct);
        text += L" (face " + std::to_wstring(i + 1) + L"): " + std::to_wstring(pct) + L" %";
    }
    SetWindowTextW(app.label, text.c_str());
}

void FillFaceList() {
    ListBox_ResetContent(app.list);
    for (size_t i = 0; i < Faces().size(); ++i) {
        wchar_t line[64];
        swprintf_s(line, L"Face %zu  -  score %.0f %%", i + 1, Faces()[i].score * 100);
        ListBox_AddString(app.list, line);
    }
    if (!Faces().empty()) ListBox_SetCurSel(app.list, 0);
    ShowSelectedStrength();
}

void Recomposite() {
    SetCursor(LoadCursorW(nullptr, IDC_WAIT));
    app.composite = Composite(app.result);
    DropPreviews();
    InvalidateRect(app.wnd, &app.picture, FALSE);
}

void JoinWorker() {
    if (app.worker.joinable()) app.worker.join();
}

// Runs detection (enhance = false) or the full pipeline on a background thread.
void Start(bool enhance) {
    JoinWorker();
    app.busy = true;
    app.enhancing = enhance;
    app.cancel = false;
    UpdateControls();
    SendMessageW(app.bar, PBM_SETPOS, 0, 0);
    app.worker = std::thread([enhance, photo = app.photo, wnd = app.wnd] {
        auto done = std::make_unique<Done>();
        try {
            if (!enhance) {
                auto faces = std::make_unique<std::vector<Face>>(app.pipeline->Detect(photo));
                PostMessageW(wnd, WM_APP_DETECTED, 0, reinterpret_cast<LPARAM>(faces.release()));
                return;
            }
            done->result = app.pipeline->Enhance(photo, [wnd](const std::wstring& s, int pct) {
                PostMessageW(wnd, WM_APP_PROGRESS, pct, reinterpret_cast<LPARAM>(new std::wstring(s)));
            }, app.cancel);
            done->composite = Composite(done->result);
        } catch (const Cancelled&) {
            done->cancelled = true;
        } catch (const std::exception& e) {
            done->error = Widen(e.what());
        }
        PostMessageW(wnd, WM_APP_DONE, 0, reinterpret_cast<LPARAM>(done.release()));
    });
}

void SetPhoto(Image img) {
    app.photo = std::move(img);
    DropPreviews();
    app.result = {};
    app.composite = {};
    app.detected.clear();
    app.split = 0.5f;
    FillFaceList();
    InvalidateRect(app.wnd, nullptr, TRUE);
    SetStatus(L"Detecting faces...");
    Start(false);
}

void OpenPath(const std::wstring& path) {
    if (app.busy) return;
    try {
        SetPhoto(LoadImageFile(path));
    } catch (const std::exception& e) {
        Error(Widen(e.what()));
    }
}

void OpenDialog() {
    wchar_t file[MAX_PATH] = L"";
    OPENFILENAMEW o{sizeof o};
    o.hwndOwner = app.wnd;
    o.lpstrFilter = L"Images\0*.jpg;*.jpeg;*.png;*.bmp;*.gif;*.tif;*.tiff;*.webp\0All files\0*.*\0";
    o.lpstrFile = file;
    o.nMaxFile = MAX_PATH;
    o.Flags = OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetOpenFileNameW(&o)) OpenPath(file);
}

void Paste() {
    if (app.busy) return;
    try {
        Image img = ImageFromClipboard(app.wnd);
        if (img.empty()) SetStatus(L"The clipboard holds no picture.");
        else SetPhoto(std::move(img));
    } catch (const std::exception& e) {
        Error(Widen(e.what()));
    }
}

// The demo is a public-domain portrait, deliberately degraded.
void Demo() {
    try {
        const Image full = LoadImageFile(FindUp(L"assets\\demo.png"));
        const Image reduced = ResizeLanczos(full, full.w / 2, full.h / 2);
        SetPhoto(reduced);
    } catch (const std::exception& e) {
        Error(Widen(e.what()));
    }
}

void Save(bool jpg) {
    wchar_t file[MAX_PATH];
    wcscpy_s(file, jpg ? L"restored.jpg" : L"restored.png");
    OPENFILENAMEW o{sizeof o};
    o.hwndOwner = app.wnd;
    o.lpstrFilter = jpg ? L"JPEG\0*.jpg;*.jpeg\0" : L"PNG\0*.png\0";
    o.lpstrDefExt = jpg ? L"jpg" : L"png";
    o.lpstrFile = file;
    o.nMaxFile = MAX_PATH;
    o.Flags = OFN_OVERWRITEPROMPT | OFN_NOCHANGEDIR;
    if (!GetSaveFileNameW(&o)) return;
    try {
        SetCursor(LoadCursorW(nullptr, IDC_WAIT));
        SaveImageFile(app.composite, file);
        SetStatus(std::wstring(L"Saved ") + file);
    } catch (const std::exception& e) {
        Error(Widen(e.what()));
    }
}

void Layout() {
    RECT rc;
    GetClientRect(app.wnd, &rc);
    int x = S(8);
    const int widths[6] = {90, 90, 80, 100, 100, 100};
    for (int i = 0; i < 6; ++i) {
        MoveWindow(app.buttons[i], x, S(8), S(widths[i]), S(30), TRUE);
        x += S(widths[i] + 6);
    }
    const int side = S(240), left = rc.right - side - S(8);
    MoveWindow(app.boxes, left, S(48), side, S(24), TRUE);
    MoveWindow(app.list, left, S(78), side, S(180), TRUE);
    MoveWindow(app.label, left, S(266), side, S(20), TRUE);
    MoveWindow(app.strength, left, S(288), side, S(32), TRUE);
    MoveWindow(app.all, left, S(324), side, S(28), TRUE);
    MoveWindow(app.bar, S(8), rc.bottom - S(26), S(200), S(18), TRUE);
    const int sx = app.busy ? S(216) : S(8);
    MoveWindow(app.status, sx, rc.bottom - S(26), std::max(0, int(rc.right) - sx - S(8)), S(20), TRUE);
    InvalidateRect(app.wnd, nullptr, TRUE);
}

// Scales an image once to the on-screen size; repaints then only blit it.
void DrawPreview(HDC dc, const Image& img, HBITMAP& cache, const RECT& dst) {
    const int w = dst.right - dst.left, h = dst.bottom - dst.top;
    HDC mem = CreateCompatibleDC(dc);
    const bool fresh = !cache;
    if (fresh) cache = CreateCompatibleBitmap(dc, w, h);
    HGDIOBJ old = SelectObject(mem, cache);
    if (fresh) {
        BITMAPINFO bi{};
        bi.bmiHeader = {sizeof(BITMAPINFOHEADER), img.w, -img.h, 1, 32, BI_RGB};
        SetStretchBltMode(mem, HALFTONE);
        SetBrushOrgEx(mem, 0, 0, nullptr);
        StretchDIBits(mem, 0, 0, w, h, 0, 0, img.w, img.h, img.px.data(), &bi, DIB_RGB_COLORS, SRCCOPY);
    }
    BitBlt(dc, dst.left, dst.top, w, h, mem, 0, 0, SRCCOPY);
    SelectObject(mem, old);
    DeleteDC(mem);
}

void Paint(HDC dc, const RECT& client) {
    FillRect(dc, &client, GetSysColorBrush(COLOR_BTNFACE));
    RECT area{S(8), S(48), client.right - S(256), client.bottom - S(34)};
    FillRect(dc, &area, static_cast<HBRUSH>(GetStockObject(DKGRAY_BRUSH)));
    SelectObject(dc, app.font);
    SetBkMode(dc, TRANSPARENT);
    app.picture = {};
    if (app.photo.empty()) {
        SetTextColor(dc, RGB(230, 230, 230));
        DrawTextW(dc, L"Open a photo, drop it here, paste it (Ctrl+V) or try the demo.\nThe photo never leaves this computer.",
                  -1, &(area.top += (area.bottom - area.top) / 2 - S(20), area), DT_CENTER);
        return;
    }
    const float aw = float(area.right - area.left), ah = float(area.bottom - area.top);
    if (aw < 1 || ah < 1) return;
    const float k = std::min(aw / app.photo.w, ah / app.photo.h);
    const int w = std::max(1, int(app.photo.w * k)), h = std::max(1, int(app.photo.h * k));
    RECT p{area.left + (int(aw) - w) / 2, area.top + (int(ah) - h) / 2};
    p.right = p.left + w;
    p.bottom = p.top + h;
    app.picture = p;

    if (w != app.previewSize.cx || h != app.previewSize.cy) {
        DropPreviews();
        app.previewSize = {w, h};
    }
    DrawPreview(dc, app.photo, app.before, p);
    const bool done = !app.composite.empty();
    const int splitX = p.left + int(app.split * w);
    if (done) {
        const int saved = SaveDC(dc);
        IntersectClipRect(dc, splitX, p.top, p.right, p.bottom);
        DrawPreview(dc, app.composite, app.after, p);
        RestoreDC(dc, saved);
    }

    if (Button_GetCheck(app.boxes) == BST_CHECKED) {
        // Face coordinates refer to the processed input, which may be reduced.
        const float fx = float(w) / (done ? app.result.input.w : app.photo.w);
        const float fy = float(h) / (done ? app.result.input.h : app.photo.h);
        const int selected = ListBox_GetCurSel(app.list);
        SelectObject(dc, GetStockObject(NULL_BRUSH));
        for (size_t i = 0; i < Faces().size(); ++i) {
            const Face& f = Faces()[i];
            HPEN pen = CreatePen(PS_SOLID, S(2), int(i) == selected ? RGB(255, 200, 0) : RGB(0, 220, 120));
            HGDIOBJ old = SelectObject(dc, pen);
            const int x = p.left + int(f.x * fx), y = p.top + int(f.y * fy);
            Rectangle(dc, x, y, x + int(f.w * fx), y + int(f.h * fy));
            for (auto& l : f.lm) {
                const int lx = p.left + int(l[0] * fx), ly = p.top + int(l[1] * fy), r = S(3);
                Ellipse(dc, lx - r, ly - r, lx + r, ly + r);
            }
            SetTextColor(dc, RGB(255, 255, 255));
            const std::wstring n = std::to_wstring(i + 1);
            TextOutW(dc, x + S(4), y + S(2), n.c_str(), int(n.size()));
            SelectObject(dc, old);
            DeleteObject(pen);
        }
    }

    if (done) {
        RECT line{splitX - S(1), p.top, splitX + S(1), p.bottom};
        FillRect(dc, &line, static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH)));
        SelectObject(dc, GetStockObject(WHITE_BRUSH));
        SelectObject(dc, GetStockObject(BLACK_PEN));
        const int cy = (p.top + p.bottom) / 2, r = S(10);
        Ellipse(dc, splitX - r, cy - r, splitX + r, cy + r);
        SetBkMode(dc, OPAQUE);
        SetBkColor(dc, RGB(0, 0, 0));
        SetTextColor(dc, RGB(255, 255, 255));
        TextOutW(dc, p.left + S(6), p.bottom - S(22), L"Before", 6);
        RECT after{p.left, p.bottom - S(22), p.right - S(6), p.bottom};
        DrawTextW(dc, L"After", -1, &after, DT_RIGHT);
    }
}

void MoveSplit(int x) {
    const int w = app.picture.right - app.picture.left;
    if (w <= 0) return;
    app.split = std::clamp(float(x - app.picture.left) / w, 0.f, 1.f);
    InvalidateRect(app.wnd, &app.picture, FALSE);
}

// Selects the face under the cursor, if any.
bool ClickFace(POINT pt) {
    if (Button_GetCheck(app.boxes) != BST_CHECKED || !PtInRect(&app.picture, pt)) return false;
    const int base = app.composite.empty() ? app.photo.w : app.result.input.w;
    const float k = float(base) / (app.picture.right - app.picture.left);
    const float x = (pt.x - app.picture.left) * k, y = (pt.y - app.picture.top) * k;
    for (size_t i = 0; i < Faces().size(); ++i) {
        const Face& f = Faces()[i];
        if (x >= f.x && y >= f.y && x < f.x + f.w && y < f.y + f.h) {
            ListBox_SetCurSel(app.list, int(i));
            ShowSelectedStrength();
            UpdateControls();
            InvalidateRect(app.wnd, &app.picture, FALSE);
            return true;
        }
    }
    return false;
}

HWND Child(const wchar_t* cls, const wchar_t* text, DWORD style, int id = 0) {
    HWND h = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0, app.wnd,
                             reinterpret_cast<HMENU>(INT_PTR(id)), GetModuleHandleW(nullptr), nullptr);
    SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(app.font), TRUE);
    return h;
}

void CreateControls() {
    const wchar_t* names[6] = {L"Open...", L"Paste", L"Demo", L"Enhance", L"Save PNG", L"Save JPG"};
    for (int i = 0; i < 6; ++i) app.buttons[i] = Child(L"BUTTON", names[i], WS_TABSTOP, kOpen + i);
    app.boxes = Child(L"BUTTON", L"Show faces and landmarks", BS_AUTOCHECKBOX | WS_TABSTOP, kBoxes);
    Button_SetCheck(app.boxes, BST_CHECKED);
    app.list = Child(L"LISTBOX", L"", WS_BORDER | WS_VSCROLL | LBS_NOTIFY | WS_TABSTOP, kFaceList);
    app.label = Child(L"STATIC", L"Face strength", 0);
    app.strength = Child(TRACKBAR_CLASSW, L"", TBS_HORZ | TBS_NOTICKS | WS_TABSTOP, kStrength);
    SendMessageW(app.strength, TBM_SETRANGE, TRUE, MAKELPARAM(0, 100));
    SendMessageW(app.strength, TBM_SETPOS, TRUE, 100);
    app.all = Child(L"BUTTON", L"Apply to all faces", WS_TABSTOP, kAll);
    app.bar = Child(PROGRESS_CLASSW, L"", 0);
    app.status = Child(L"STATIC", L"Ready.", SS_NOPREFIX | SS_ENDELLIPSIS);
    UpdateControls();
}

LRESULT CALLBACK WndProc(HWND wnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE:
        app.wnd = wnd;
        CreateControls();
        DragAcceptFiles(wnd, TRUE);
        return 0;
    case WM_SIZE:
        Layout();
        return 0;
    case WM_GETMINMAXINFO:
        reinterpret_cast<MINMAXINFO*>(lp)->ptMinTrackSize = {S(860), S(520)};
        return 0;
    case WM_DROPFILES: {
        HDROP drop = reinterpret_cast<HDROP>(wp);
        wchar_t path[MAX_PATH];
        if (DragQueryFileW(drop, 0, path, MAX_PATH)) OpenPath(path);
        DragFinish(drop);
        return 0;
    }
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case kOpen: if (!app.busy) OpenDialog(); break;
        case kPaste: Paste(); break;
        case kDemo: if (!app.busy) Demo(); break;
        case kEnhance:
            if (app.busy) {
                app.cancel = true;
                if (app.enhancing) SetStatus(L"Cancelling after the current step...");
            } else if (!app.photo.empty()) {
                Start(true);
                Layout();
            }
            break;
        case kSavePng:
        case kSaveJpg:
            if (!app.busy && !app.composite.empty()) Save(LOWORD(wp) == kSaveJpg);
            break;
        case IDCANCEL:
            if (app.busy && app.enhancing) app.cancel = true;
            break;
        case kBoxes: InvalidateRect(wnd, &app.picture, FALSE); break;
        case kFaceList:
            if (HIWORD(wp) == LBN_SELCHANGE) {
                ShowSelectedStrength();
                UpdateControls();
                InvalidateRect(wnd, &app.picture, FALSE);
            }
            break;
        case kAll: {
            const int i = ListBox_GetCurSel(app.list);
            if (i < 0 || app.composite.empty()) break;
            const float s = app.result.faces[i].strength;
            for (auto& f : app.result.faces) f.strength = s;
            Recomposite();
            break;
        }
        }
        return 0;
    case WM_HSCROLL:
        if (reinterpret_cast<HWND>(lp) == app.strength) {
            const int i = ListBox_GetCurSel(app.list);
            if (i < 0 || app.composite.empty()) return 0;
            app.result.faces[i].strength = SendMessageW(app.strength, TBM_GETPOS, 0, 0) / 100.f;
            ShowSelectedStrength();
            // Blending is expensive on big photos: do it when the thumb is released.
            if (LOWORD(wp) != TB_THUMBTRACK) Recomposite();
        }
        return 0;
    case WM_LBUTTONDOWN: {
        SetFocus(wnd);
        POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        const int splitX = app.picture.left + int(app.split * (app.picture.right - app.picture.left));
        const bool onHandle = !app.composite.empty() && abs(pt.x - splitX) <= S(12) && PtInRect(&app.picture, pt);
        if (!onHandle && ClickFace(pt)) return 0;
        if (!app.composite.empty() && PtInRect(&app.picture, pt)) {
            app.dragging = true;
            SetCapture(wnd);
            MoveSplit(pt.x);
        }
        return 0;
    }
    case WM_MOUSEMOVE:
        if (app.dragging) MoveSplit(GET_X_LPARAM(lp));
        return 0;
    case WM_LBUTTONUP:
        if (app.dragging) ReleaseCapture();
        return 0;
    case WM_CAPTURECHANGED:
        app.dragging = false;
        return 0;
    case WM_APP_PROGRESS: {
        std::unique_ptr<std::wstring> text(reinterpret_cast<std::wstring*>(lp));
        SetStatus(*text);
        SendMessageW(app.bar, PBM_SETPOS, wp, 0);
        return 0;
    }
    case WM_APP_DETECTED: {
        std::unique_ptr<std::vector<Face>> faces(reinterpret_cast<std::vector<Face>*>(lp));
        app.busy = false;
        app.detected = std::move(*faces);
        FillFaceList();
        UpdateControls();
        Layout();
        SetStatus(std::to_wstring(app.photo.w) + L" x " + std::to_wstring(app.photo.h) + L" - " +
                  std::to_wstring(app.detected.size()) + L" face(s) found. Press Enhance.");
        return 0;
    }
    case WM_APP_DONE: {
        std::unique_ptr<Done> done(reinterpret_cast<Done*>(lp));
        app.busy = false;
        if (!done->error.empty()) {
            UpdateControls();
            Layout();
            Error(done->error);
            return 0;
        }
        if (done->cancelled) {
            SetStatus(L"Cancelled.");
        } else {
            DropPreviews();
            app.result = std::move(done->result);
            app.composite = std::move(done->composite);
            app.split = 0.5f;
            FillFaceList();
            SetStatus(std::to_wstring(app.composite.w) + L" x " + std::to_wstring(app.composite.h) + L" - " +
                      app.result.notes);
        }
        UpdateControls();
        Layout();
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(wnd, &ps);
        RECT rc;
        GetClientRect(wnd, &rc);
        HDC mem = CreateCompatibleDC(dc);
        HBITMAP bmp = CreateCompatibleBitmap(dc, std::max(1L, rc.right), std::max(1L, rc.bottom));
        HGDIOBJ old = SelectObject(mem, bmp);
        Paint(mem, rc);
        BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
        SelectObject(mem, old);
        DeleteObject(bmp);
        DeleteDC(mem);
        EndPaint(wnd, &ps);
        return 0;
    }
    case WM_DESTROY:
        app.cancel = true;
        DropPreviews();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(wnd, msg, wp, lp);
}

// Headless mode: FaceRestore.exe --input in.jpg --output out.png [--cpu] [--log log.txt]
int RunCli(const std::wstring& input, const std::wstring& output, const std::wstring& log) {
    FILE* f = nullptr;
    if (!log.empty()) _wfopen_s(&f, log.c_str(), L"w, ccs=UTF-8");
    int code = 0;
    try {
        std::atomic<bool> cancel{false};
        const ULONGLONG start = GetTickCount64();
        Result r = app.pipeline->Enhance(LoadImageFile(input), [](const std::wstring&, int) {}, cancel);
        SaveImageFile(Composite(r), output);
        if (f) {
            for (auto& face : r.faces)
                fwprintf(f, L"face box=%.0f,%.0f,%.0f,%.0f score=%.2f\n", face.x, face.y, face.w, face.h, face.score);
            fwprintf(f, L"%ls\ntime=%llu ms\n", r.notes.c_str(), GetTickCount64() - start);
        }
    } catch (const std::exception& e) {
        if (f) fwprintf(f, L"ERROR: %ls\n", Widen(e.what()).c_str());
        code = 1;
    }
    if (f) fclose(f);
    return code;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show) {
    if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) return 1;

    std::wstring input, output, log, openAtStart;
    bool cpu = false, demo = false, enhance = false;
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; i < argc; ++i) {
        const std::wstring a = argv[i];
        if (a == L"--cpu") cpu = true;
        else if (a == L"--demo") demo = true;
        else if (a == L"--enhance") enhance = true;
        else if (a == L"--input" && i + 1 < argc) input = argv[++i];
        else if (a == L"--output" && i + 1 < argc) output = argv[++i];
        else if (a == L"--log" && i + 1 < argc) log = argv[++i];
        else openAtStart = a;
    }
    LocalFree(argv);

    try {
        app.pipeline = std::make_unique<Pipeline>(FindUp(L"models"), cpu);
    } catch (const std::exception& e) {
        MessageBoxW(nullptr, Widen(e.what()).c_str(), L"FaceRestore", MB_ICONERROR);
        return 1;
    }
    if (!input.empty() && !output.empty()) return RunCli(input, output, log);

    INITCOMMONCONTROLSEX icc{sizeof icc, ICC_BAR_CLASSES | ICC_PROGRESS_CLASS | ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);
    app.dpi = GetDpiForSystem();
    NONCLIENTMETRICSW ncm{sizeof ncm};
    SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof ncm, &ncm, 0, app.dpi);
    app.font = CreateFontIndirectW(&ncm.lfMessageFont);

    WNDCLASSEXW wc{sizeof wc};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    wc.hIconSm = static_cast<HICON>(LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR));
    wc.lpszClassName = L"FaceRestoreWindow";
    RegisterClassExW(&wc);
    HWND wnd = CreateWindowExW(0, wc.lpszClassName, L"FaceRestore", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                               CW_USEDEFAULT, CW_USEDEFAULT, S(1100), S(760), nullptr, nullptr, inst, nullptr);
    ShowWindow(wnd, show);
    if (!app.pipeline->HasGpu()) SetStatus(L"No DirectML GPU: upscaling will fall back to Lanczos resampling.");
    if (demo) Demo();
    else if (!openAtStart.empty()) OpenPath(openAtStart);

    ACCEL keys[] = {{FCONTROL | FVIRTKEY, 'O', kOpen}, {FCONTROL | FVIRTKEY, 'V', kPaste},
                    {FCONTROL | FVIRTKEY, 'S', kSavePng}, {FVIRTKEY, VK_F5, kEnhance}};
    HACCEL accel = CreateAcceleratorTableW(keys, 4);
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (enhance && !app.busy && !app.photo.empty() && app.composite.empty()) {
            enhance = false;
            PostMessageW(wnd, WM_COMMAND, kEnhance, 0);
        }
        if (TranslateAcceleratorW(wnd, accel, &msg)) continue;
        if (IsDialogMessageW(wnd, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    app.cancel = true;
    JoinWorker();
    app.pipeline.reset();
    CoUninitialize();
    return 0;
}
