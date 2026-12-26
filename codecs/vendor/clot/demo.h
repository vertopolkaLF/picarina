// Draw once into a private bitmap. Demo never requests a desktop DC or polls input.
static COLORREF blend(COLORREF a, COLORREF b, int t) {
    return RGB((GetRValue(a) * (256 - t) + GetRValue(b) * t) / 256,
               (GetGValue(a) * (256 - t) + GetGValue(b) * t) / 256,
               (GetBValue(a) * (256 - t) + GetBValue(b) * t) / 256);
}

static void draw_landscape(HDC dc) {
    HGDIOBJ pen = SelectObject(dc, GetStockObject(NULL_PEN));
    HGDIOBJ brush = SelectObject(dc, GetStockObject(DC_BRUSH));
    for (int y = 0; y < 1080; ++y) {
        COLORREF c = y < 670 ? blend(RGB(57, 45, 110), RGB(255, 139, 95), y * 256 / 670)
                             : blend(RGB(202, 96, 108), RGB(42, 28, 87), (y - 670) * 256 / 410);
        SetDCBrushColor(dc, c);
        RECT row = {0, y, 1920, y + 1};
        FillRect(dc, &row, GetStockObject(DC_BRUSH));
    }
    SetDCBrushColor(dc, RGB(255, 231, 167));
    for (int i = 1; i < 99; ++i) {
        int x = i * 1171 % 1920, y = i * i * 29 % 340;
        Ellipse(dc, x, y, x + 2 + i % 4, y + 2 + i % 4);
    }
    Ellipse(dc, 1170, 270, 1530, 630);
    for (int i = 0; i < 60; ++i) {
        int x = 1350 + i * 83 % 181 - 90, y = 675 + i * 5;
        int w = (60 - i) * 2;
        SetDCBrushColor(dc, blend(RGB(255, 211, 135), RGB(109, 56, 102), i * 4));
        RoundRect(dc, x - w, y, x + w, y + 4, 4, 4);
    }
    POINT far_ridge[] = {{0, 400},    {231, 476},  {556, 325},  {811, 550},  {911, 496}, {1200, 670},
                         {1460, 670}, {1740, 514}, {1920, 566}, {1920, 674}, {0, 674}};
    POINT near_ridge[] = {{0, 470}, {290, 585}, {450, 493}, {707, 677}, {864, 703}, {1060, 776}, {0, 780}};
    POINT front[] = {{0, 655}, {342, 785}, {614, 797}, {930, 928}, {1260, 1080}, {0, 1080}};
    POINT right[] = {{1920, 453}, {1780, 570}, {1720, 568}, {1450, 736}, {1920, 739}};
    SetDCBrushColor(dc, RGB(114, 64, 123));
    Polygon(dc, far_ridge, ARRAYSIZE(far_ridge));
    SetDCBrushColor(dc, RGB(63, 43, 97));
    Polygon(dc, near_ridge, ARRAYSIZE(near_ridge));
    Polygon(dc, right, ARRAYSIZE(right));
    SetDCBrushColor(dc, RGB(30, 24, 61));
    Polygon(dc, front, ARRAYSIZE(front));
    SelectObject(dc, brush);
    SelectObject(dc, pen);
}
