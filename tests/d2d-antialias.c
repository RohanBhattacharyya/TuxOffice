/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* Direct2D antialiases geometry (D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, the
 * default) by how much of each pixel it covers. Wine drew every geometry with
 * one sample a pixel, so Excel's 2.25 pt chart lines at 125% filled whole rows
 * of 3 or 4 pixels with stairs along each slope, and 0.75 pt gridlines a whole
 * row. Draws shapes whose coverage is known exactly on a white target and
 * checks the pixels against it, to within the 1/8 steps of the coverage mask
 * (along a slope, its eight samples a pixel average out to within 2%).
 * Also draws an ellipse of four cubic Béziers, as Office draws ellipses and
 * smoothed chart lines: Wine drew each cubic as one quadratic, with points at
 * an ellipse's ends, and stroked straight joins with a spur 25 units long.
 * Build: winegcc -b x86_64-windows -mconsole -I$BD/include -I wine/include
 *        -o d2d-antialias.exe d2d-antialias.c -ld2d1 -lole32 -lwindowscodecs */
#define COBJMACROS
#include <initguid.h>
#include <windows.h>
#include <stdio.h>
#include <math.h>
#include <d2d1_1.h>
#include <wincodec.h>

#define W 160
#define H 96

static IWICImagingFactory *wic;
static ID2D1Factory *factory;
static int failures;

static void check(BOOL ok, const char *what)
{
    printf("%s: %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) ++failures;
}

/* Coverage of a pixel: 0 white, 1 black. */
static float cov(const BYTE *data, UINT stride, int x, int y)
{
    return (255 - data[y * stride + x * 4 + 1]) / 255.0f;
}

typedef void (*draw_func)(ID2D1RenderTarget *rt, ID2D1SolidColorBrush *brush);

static BYTE *render(draw_func draw, float dpi, UINT *stride)
{
    D2D1_RENDER_TARGET_PROPERTIES rt_desc = {0};
    D2D1_COLOR_F white = {1.0f, 1.0f, 1.0f, 1.0f}, black = {0.0f, 0.0f, 0.0f, 1.0f};
    ID2D1SolidColorBrush *brush;
    IWICBitmap *bitmap;
    IWICBitmapLock *lock;
    ID2D1RenderTarget *rt;
    WICRect rect = {0, 0, W, H};
    UINT len;
    BYTE *data, *copy;
    HRESULT hr;

    IWICImagingFactory_CreateBitmap(wic, W, H, &GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnDemand, &bitmap);
    rt_desc.pixelFormat.format = DXGI_FORMAT_B8G8R8A8_UNORM;
    rt_desc.pixelFormat.alphaMode = D2D1_ALPHA_MODE_PREMULTIPLIED;
    rt_desc.dpiX = rt_desc.dpiY = dpi;
    if (FAILED(hr = ID2D1Factory_CreateWicBitmapRenderTarget(factory, bitmap, &rt_desc, &rt)))
    {
        printf("render target %#lx\n", hr);
        exit(1);
    }
    ID2D1RenderTarget_CreateSolidColorBrush(rt, &black, NULL, &brush);
    ID2D1RenderTarget_BeginDraw(rt);
    ID2D1RenderTarget_Clear(rt, &white);
    draw(rt, brush);
    if (FAILED(hr = ID2D1RenderTarget_EndDraw(rt, NULL, NULL)))
        printf("EndDraw %#lx\n", hr);
    ID2D1SolidColorBrush_Release(brush);
    ID2D1RenderTarget_Release(rt);

    IWICBitmap_Lock(bitmap, &rect, WICBitmapLockRead, &lock);
    IWICBitmapLock_GetStride(lock, stride);
    IWICBitmapLock_GetDataPointer(lock, &len, &data);
    copy = malloc(len);
    memcpy(copy, data, len);
    IWICBitmapLock_Release(lock);
    IWICBitmap_Release(bitmap);
    return copy;
}

static void draw_rect(ID2D1RenderTarget *rt, ID2D1SolidColorBrush *brush)
{
    D2D1_RECT_F r = {10.0f, 10.25f, 150.0f, 13.75f};
    ID2D1RenderTarget_FillRectangle(rt, &r, (ID2D1Brush *)brush);
}

static void draw_rect_aliased(ID2D1RenderTarget *rt, ID2D1SolidColorBrush *brush)
{
    ID2D1RenderTarget_SetAntialiasMode(rt, D2D1_ANTIALIAS_MODE_ALIASED);
    draw_rect(rt, brush);
}

static void draw_aligned(ID2D1RenderTarget *rt, ID2D1SolidColorBrush *brush)
{
    D2D1_RECT_F r = {10.0f, 10.0f, 150.0f, 14.0f};
    ID2D1RenderTarget_FillRectangle(rt, &r, (ID2D1Brush *)brush);
}

/* A 0.75 px line across row 20, and a 3.75 px one. */
static void draw_lines(ID2D1RenderTarget *rt, ID2D1SolidColorBrush *brush)
{
    D2D1_POINT_2F a = {10.0f, 20.5f}, b = {150.0f, 20.5f}, c = {10.0f, 40.0f}, d = {150.0f, 40.0f};
    ID2D1RenderTarget_DrawLine(rt, a, b, (ID2D1Brush *)brush, 0.75f, NULL);
    ID2D1RenderTarget_DrawLine(rt, c, d, (ID2D1Brush *)brush, 3.75f, NULL);
}

/* A 3.75 px line rising 1 in 4: each column crosses 3.75 / cos(atan(1/4)) of it. */
static void draw_slope(ID2D1RenderTarget *rt, ID2D1SolidColorBrush *brush)
{
    D2D1_POINT_2F a = {10.0f, 70.0f}, b = {150.0f, 35.0f};
    ID2D1RenderTarget_DrawLine(rt, a, b, (ID2D1Brush *)brush, 3.75f, NULL);
}

static void draw_ellipse(ID2D1RenderTarget *rt, ID2D1SolidColorBrush *brush)
{
    D2D1_ELLIPSE e = {{50.3f, 48.6f}, 30.0f, 30.0f};
    ID2D1RenderTarget_FillEllipse(rt, &e, (ID2D1Brush *)brush);
}

/* A polyline with a sharp join in a translucent brush: one even coat. */
static void draw_translucent_join(ID2D1RenderTarget *rt, ID2D1SolidColorBrush *brush)
{
    ID2D1PathGeometry *path;
    ID2D1GeometrySink *sink;
    D2D1_POINT_2F p0 = {10.0f, 80.0f}, p1 = {80.0f, 20.0f}, p2 = {150.0f, 80.0f};

    ID2D1SolidColorBrush_SetOpacity(brush, 0.5f);
    ID2D1Factory_CreatePathGeometry(factory, &path);
    ID2D1PathGeometry_Open(path, &sink);
    ID2D1GeometrySink_BeginFigure(sink, p0, D2D1_FIGURE_BEGIN_HOLLOW);
    ID2D1GeometrySink_AddLine(sink, p1);
    ID2D1GeometrySink_AddLine(sink, p2);
    ID2D1GeometrySink_EndFigure(sink, D2D1_FIGURE_END_OPEN);
    ID2D1GeometrySink_Close(sink);
    ID2D1RenderTarget_DrawGeometry(rt, (ID2D1Geometry *)path, (ID2D1Brush *)brush, 6.0f, NULL);
    ID2D1GeometrySink_Release(sink);
    ID2D1PathGeometry_Release(path);
}

#define BX 80.3f
#define BY 48.2f
#define BRX 70.0f
#define BRY 40.0f

static ID2D1PathGeometry *bezier_ellipse(void)
{
    static const float k = 0.5522848f;
    ID2D1PathGeometry *path;
    ID2D1GeometrySink *sink;
    D2D1_BEZIER_SEGMENT b[4] =
    {
        {{BX + BRX, BY + k * BRY}, {BX + k * BRX, BY + BRY}, {BX, BY + BRY}},
        {{BX - k * BRX, BY + BRY}, {BX - BRX, BY + k * BRY}, {BX - BRX, BY}},
        {{BX - BRX, BY - k * BRY}, {BX - k * BRX, BY - BRY}, {BX, BY - BRY}},
        {{BX + k * BRX, BY - BRY}, {BX + BRX, BY - k * BRY}, {BX + BRX, BY}},
    };
    D2D1_POINT_2F start = {BX + BRX, BY};

    ID2D1Factory_CreatePathGeometry(factory, &path);
    ID2D1PathGeometry_Open(path, &sink);
    ID2D1GeometrySink_BeginFigure(sink, start, D2D1_FIGURE_BEGIN_FILLED);
    ID2D1GeometrySink_AddBeziers(sink, b, 4);
    ID2D1GeometrySink_EndFigure(sink, D2D1_FIGURE_END_CLOSED);
    ID2D1GeometrySink_Close(sink);
    ID2D1GeometrySink_Release(sink);
    return path;
}

static void draw_bezier_fill(ID2D1RenderTarget *rt, ID2D1SolidColorBrush *brush)
{
    ID2D1PathGeometry *path = bezier_ellipse();
    ID2D1RenderTarget_FillGeometry(rt, (ID2D1Geometry *)path, (ID2D1Brush *)brush, NULL);
    ID2D1PathGeometry_Release(path);
}

static void draw_bezier_stroke(ID2D1RenderTarget *rt, ID2D1SolidColorBrush *brush)
{
    ID2D1PathGeometry *path = bezier_ellipse();
    ID2D1RenderTarget_DrawGeometry(rt, (ID2D1Geometry *)path, (ID2D1Brush *)brush, 4.0f, NULL);
    ID2D1PathGeometry_Release(path);
}

/* Three points in a line, the last one 10 units on: a spur would reach 25. */
static void draw_straight_join(ID2D1RenderTarget *rt, ID2D1SolidColorBrush *brush)
{
    ID2D1PathGeometry *path;
    ID2D1GeometrySink *sink;
    D2D1_POINT_2F p0 = {10.0f, 48.0f}, p1 = {60.0f, 48.0f}, p2 = {70.0f, 48.0f};

    ID2D1Factory_CreatePathGeometry(factory, &path);
    ID2D1PathGeometry_Open(path, &sink);
    ID2D1GeometrySink_BeginFigure(sink, p0, D2D1_FIGURE_BEGIN_HOLLOW);
    ID2D1GeometrySink_AddLine(sink, p1);
    ID2D1GeometrySink_AddLine(sink, p2);
    ID2D1GeometrySink_EndFigure(sink, D2D1_FIGURE_END_OPEN);
    ID2D1GeometrySink_Close(sink);
    ID2D1RenderTarget_DrawGeometry(rt, (ID2D1Geometry *)path, (ID2D1Brush *)brush, 4.0f, NULL);
    ID2D1GeometrySink_Release(sink);
    ID2D1PathGeometry_Release(path);
}

static void draw_dashed_square(ID2D1RenderTarget *rt, ID2D1SolidColorBrush *brush,
        float x, float y, float size, const float dashes[2], D2D1_CAP_STYLE cap, D2D1_FIGURE_END end)
{
    const D2D1_POINT_2F points[] = {{x, y}, {x + size, y}, {x + size, y + size}, {x, y + size}, {x, y}};
    const D2D1_STROKE_STYLE_PROPERTIES desc = {D2D1_CAP_STYLE_FLAT, D2D1_CAP_STYLE_FLAT, cap,
            D2D1_LINE_JOIN_MITER, 10.0f, D2D1_DASH_STYLE_CUSTOM, 0.0f};
    ID2D1StrokeStyle *style;
    ID2D1PathGeometry *path;
    ID2D1GeometrySink *sink;

    ID2D1Factory_CreateStrokeStyle(factory, &desc, dashes, 2, &style);
    ID2D1Factory_CreatePathGeometry(factory, &path);
    ID2D1PathGeometry_Open(path, &sink);
    ID2D1GeometrySink_BeginFigure(sink, points[0], D2D1_FIGURE_BEGIN_HOLLOW);
    ID2D1GeometrySink_AddLines(sink, points + 1, end == D2D1_FIGURE_END_CLOSED ? 3 : 4);
    ID2D1GeometrySink_EndFigure(sink, end);
    ID2D1GeometrySink_Close(sink);
    ID2D1RenderTarget_DrawGeometry(rt, (ID2D1Geometry *)path, (ID2D1Brush *)brush, 6.0f, style);
    ID2D1GeometrySink_Release(sink);
    ID2D1PathGeometry_Release(path);
    ID2D1StrokeStyle_Release(style);
}

static void draw_dash_closure(ID2D1RenderTarget *rt, ID2D1SolidColorBrush *brush)
{
    const float dashes[] = {4.0f, 1.0f}, long_dash[] = {30.0f, 1.0f}, dots[] = {0.0f, 2.0f};

    /* At width 6, the 24-pixel dash and 6-pixel gap leave ink at the end
     * of a 72-pixel perimeter and a gap at the end of an 88-pixel one. */
    draw_dashed_square(rt, brush, 20, 20, 18, dashes, D2D1_CAP_STYLE_FLAT, D2D1_FIGURE_END_CLOSED);
    draw_dashed_square(rt, brush, 72, 20, 22, dashes, D2D1_CAP_STYLE_FLAT, D2D1_FIGURE_END_CLOSED);
    draw_dashed_square(rt, brush, 122, 20, 18, long_dash, D2D1_CAP_STYLE_FLAT, D2D1_FIGURE_END_CLOSED);
    draw_dashed_square(rt, brush, 20, 65, 18, dashes, D2D1_CAP_STYLE_FLAT, D2D1_FIGURE_END_OPEN);
    draw_dashed_square(rt, brush, 72, 65, 19, dots, D2D1_CAP_STYLE_ROUND, D2D1_FIGURE_END_CLOSED);
    ID2D1SolidColorBrush_SetOpacity(brush, 0.5f);
    draw_dashed_square(rt, brush, 122, 65, 18, dashes, D2D1_CAP_STYLE_FLAT, D2D1_FIGURE_END_CLOSED);
}

/* Dpi 120 as at 125%: 2.25 pt = 3 DIPs wide = 3.75 px; 0.75 pt = 1.25 px. */
static void draw_dpi(ID2D1RenderTarget *rt, ID2D1SolidColorBrush *brush)
{
    D2D1_POINT_2F a = {5.0f, 20.0f}, b = {120.0f, 20.0f}, c = {5.0f, 50.0f}, d = {120.0f, 50.0f};
    ID2D1RenderTarget_DrawLine(rt, a, b, (ID2D1Brush *)brush, 3.0f, NULL);
    ID2D1RenderTarget_DrawLine(rt, c, d, (ID2D1Brush *)brush, 1.0f, NULL);
}

static float column(const BYTE *data, UINT stride, int x, int y0, int y1)
{
    float sum = 0.0f;
    int y;
    for (y = y0; y < y1; ++y) sum += cov(data, stride, x, y);
    return sum;
}

int main(void)
{
    UINT stride;
    BYTE *data;
    char text[256];
    float sum, expect, worst;
    int x, y, levels[9] = {0}, distinct = 0;
    BOOL ok;

    CoInitialize(NULL);
    CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &IID_IWICImagingFactory, (void **)&wic);
    D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &IID_ID2D1Factory, NULL, (void **)&factory);

    data = render(draw_rect, 96.0f, &stride);
    sprintf(text, "rectangle 10.25..13.75: rows 9-14 %.3f %.3f %.3f %.3f %.3f %.3f (0 0.75 1 1 0.75 0)",
            cov(data, stride, 80, 9), cov(data, stride, 80, 10), cov(data, stride, 80, 11),
            cov(data, stride, 80, 12), cov(data, stride, 80, 13), cov(data, stride, 80, 14));
    check(fabsf(cov(data, stride, 80, 10) - 0.75f) < 0.07f && fabsf(cov(data, stride, 80, 13) - 0.75f) < 0.07f
            && cov(data, stride, 80, 11) > 0.99f && cov(data, stride, 80, 9) < 0.01f, text);
    free(data);

    data = render(draw_rect_aliased, 96.0f, &stride);
    sprintf(text, "aliased rectangle stays whole pixels: rows 10-13 %.3f %.3f %.3f %.3f",
            cov(data, stride, 80, 10), cov(data, stride, 80, 11), cov(data, stride, 80, 12), cov(data, stride, 80, 13));
    ok = TRUE;
    for (y = 8; y < 16; ++y)
        if (cov(data, stride, 80, y) > 0.01f && cov(data, stride, 80, y) < 0.99f) ok = FALSE;
    check(ok, text);
    free(data);

    data = render(draw_aligned, 96.0f, &stride);
    ok = cov(data, stride, 10, 10) > 0.99f && cov(data, stride, 149, 13) > 0.99f
            && cov(data, stride, 9, 10) < 0.01f && cov(data, stride, 150, 10) < 0.01f
            && cov(data, stride, 80, 9) < 0.01f && cov(data, stride, 80, 14) < 0.01f;
    check(ok, "pixel-aligned rectangle is exact");
    free(data);

    data = render(draw_lines, 96.0f, &stride);
    sum = column(data, stride, 80, 15, 26);
    sprintf(text, "0.75 px line: row 20 %.3f, column sum %.3f (0.75)", cov(data, stride, 80, 20), sum);
    check(fabsf(sum - 0.75f) < 0.07f && fabsf(cov(data, stride, 80, 20) - 0.75f) < 0.07f, text);
    sum = column(data, stride, 80, 33, 47);
    sprintf(text, "3.75 px line: column sum %.3f (3.75)", sum);
    check(fabsf(sum - 3.75f) < 0.07f, text);
    free(data);

    data = render(draw_slope, 96.0f, &stride);
    expect = 3.75f / cosf(atanf(35.0f / 140.0f));
    worst = sum = 0.0f;
    for (x = 20; x < 140; ++x)
    {
        float s = column(data, stride, x, 0, H);
        if (fabsf(s - expect) > worst) worst = fabsf(s - expect);
        sum += s;
        for (y = 0; y < H; ++y)
        {
            float c = cov(data, stride, x, y);
            if (c > 0.02f && c < 0.98f) ++levels[(int)(c * 8.0f + 0.5f)];
        }
    }
    for (x = 1; x < 8; ++x) if (levels[x]) ++distinct;
    sum /= 120.0f;
    sprintf(text, "sloped 3.75 px line: mean column %.3f (%.3f), worst off by %.3f, %d edge levels",
            sum, expect, worst, distinct);
    check(fabsf(sum - expect) < 0.07f && worst < 0.15f && distinct >= 4, text);
    free(data);

    data = render(draw_ellipse, 96.0f, &stride);
    sum = 0.0f;
    for (y = 0; y < H; ++y) for (x = 0; x < W; ++x) sum += cov(data, stride, x, y);
    expect = 3.14159265f * 30.0f * 30.0f;
    for (x = 0; x < 9; ++x) levels[x] = 0;
    for (y = 0; y < H; ++y) for (x = 0; x < W; ++x)
    {
        float c = cov(data, stride, x, y);
        if (c > 0.02f && c < 0.98f) ++levels[(int)(c * 8.0f + 0.5f)];
    }
    distinct = 0;
    for (x = 1; x < 8; ++x) if (levels[x]) ++distinct;
    sprintf(text, "ellipse area %.1f (%.1f), %d edge levels", sum, expect, distinct);
    check(fabsf(sum - expect) < 3.0f && distinct >= 6, text);
    free(data);

    data = render(draw_translucent_join, 96.0f, &stride);
    worst = 0.0f;
    for (y = 18; y < 40; ++y) for (x = 70; x < 90; ++x)
        if (cov(data, stride, x, y) > worst) worst = cov(data, stride, x, y);
    sprintf(text, "translucent join covered once: darkest %.3f (0.5)", worst);
    check(worst < 0.53f && worst > 0.45f, text);
    free(data);

    data = render(draw_dpi, 120.0f, &stride);
    sum = column(data, stride, 80, 15, 35);
    sprintf(text, "dpi 120, 3 DIP line: column sum %.3f (3.75)", sum);
    check(fabsf(sum - 3.75f) < 0.07f, text);
    sum = column(data, stride, 80, 55, 70);
    sprintf(text, "dpi 120, 1 DIP line: column sum %.3f (1.25)", sum);
    check(fabsf(sum - 1.25f) < 0.07f, text);
    free(data);

    /* Each row's coverage is the ellipse's chord there, away from the
     * top and bottom rows where the edge runs along the row. Where it runs
     * nearly along, the 1/8 steps of many pixels add up to 0.3 px a row,
     * but they average out; one quadratic for each cubic was 3.6 px off. */
    data = render(draw_bezier_fill, 96.0f, &stride);
    worst = 0.0f;
    expect = 0.0f;
    distinct = 0;
    for (y = (int)(BY - BRY) + 3; y < (int)(BY + BRY) - 2; ++y, ++distinct)
    {
        float t = (y + 0.5f - BY) / BRY, chord = 2.0f * BRX * sqrtf(1.0f - t * t);
        sum = 0.0f;
        for (x = 0; x < W; ++x) sum += cov(data, stride, x, y);
        expect += fabsf(sum - chord);
        if (fabsf(sum - chord) > worst) worst = fabsf(sum - chord);
    }
    expect /= distinct;
    sprintf(text, "cubic Bézier ellipse: rows off their chords by %.3f px on average, %.3f at worst",
            expect, worst);
    check(expect < 0.15f && worst < 0.5f, text);
    free(data);

    data = render(draw_bezier_stroke, 96.0f, &stride);
    worst = 0.0f;
    for (y = 0; y < H; ++y) for (x = 0; x < W; ++x)
    {
        float dx = (x + 0.5f - BX) / BRX, dy = (y + 0.5f - BY) / BRY, r = sqrtf(dx * dx + dy * dy);
        if ((r < 0.88f || r > 1.12f) && cov(data, stride, x, y) > worst) worst = cov(data, stride, x, y);
    }
    sprintf(text, "stroked cubic Bézier ellipse: darkest pixel off the ring %.3f", worst);
    check(worst < 0.02f, text);
    free(data);

    data = render(draw_dash_closure, 96.0f, &stride);
    check(cov(data, stride, 18, 18) > 0.99f, "a dash crossing a closed figure's first corner has a miter");
    check(cov(data, stride, 70, 18) < 0.01f && cov(data, stride, 71, 22) < 0.01f
            && cov(data, stride, 73, 17) > 0.99f, "a gap before the closure leaves the first dash capped");
    check(cov(data, stride, 120, 18) > 0.99f, "a single dash covering the full perimeter closes");
    check(cov(data, stride, 18, 63) < 0.01f, "an open figure with coincident endpoints keeps its caps");
    check(cov(data, stride, 70, 63) > 0.85f && cov(data, stride, 77, 64) < 0.01f,
            "round dots include the start of a closed figure");
    check(fabsf(cov(data, stride, 120, 63) - 0.5f) < 0.02f
            && fabsf(cov(data, stride, 123, 66) - 0.5f) < 0.02f, "a translucent dash covers its first corner once");
    free(data);

    data = render(draw_straight_join, 96.0f, &stride);
    worst = 0.0f;
    for (y = 40; y < 56; ++y) for (x = 72; x < 100; ++x)
        if (cov(data, stride, x, y) > worst) worst = cov(data, stride, x, y);
    sprintf(text, "straight join: darkest pixel past the end %.3f", worst);
    check(worst < 0.02f, text);
    free(data);

    printf("%s\n", failures ? "FAIL" : "PASS");
    return failures;
}
