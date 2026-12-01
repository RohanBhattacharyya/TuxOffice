/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* Read the screen the way screen recorders do (PowerPoint's MSOSREC.EXE:
 * CreateDCW(L"DISPLAY"), BitBlt into a DIB, GetDIBits) and report whether the
 * pixels came back, what they look like and how long each frame took.
 *
 * Usage: screen-read.exe [FRAMES [X Y W H [OUT.bmp]]]
 * Without an area, reads the primary monitor. Run it in the isolated session:
 * the first read starts a screen capture through the desktop portal.
 */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>

#ifndef CAPTUREBLT
#define CAPTUREBLT 0x40000000
#endif

static void save_bmp(const char *path, const BITMAPINFOHEADER *header, const void *bits)
{
    BITMAPFILEHEADER file = {0};
    FILE *f = fopen(path, "wb");

    if (!f) return;
    file.bfType = 0x4d42;
    file.bfOffBits = sizeof(file) + sizeof(*header);
    file.bfSize = file.bfOffBits + header->biSizeImage;
    fwrite(&file, sizeof(file), 1, f);
    fwrite(header, sizeof(*header), 1, f);
    fwrite(bits, header->biSizeImage, 1, f);
    fclose(f);
}

int main(int argc, char **argv)
{
    int frames = argc > 1 ? atoi(argv[1]) : 1;
    int x = 0, y = 0, w = GetSystemMetrics(SM_CXSCREEN), h = GetSystemMetrics(SM_CYSCREEN);
    BITMAPINFOHEADER header = {sizeof(header)};
    LARGE_INTEGER freq, start, end;
    double total = 0, worst = 0, first = 0;
    unsigned int *pixels;
    HDC screen, memory;
    HBITMAP bitmap;
    int i, ok = 0;

    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (argc > 5)
    {
        x = atoi(argv[2]);
        y = atoi(argv[3]);
        w = atoi(argv[4]);
        h = atoi(argv[5]);
    }
    else
    {
        w = GetSystemMetrics(SM_CXSCREEN);
        h = GetSystemMetrics(SM_CYSCREEN);
    }

    screen = CreateDCW(L"DISPLAY", NULL, NULL, NULL);
    memory = CreateCompatibleDC(screen);
    header.biWidth = w;
    header.biHeight = -h;
    header.biPlanes = 1;
    header.biBitCount = 32;
    header.biSizeImage = w * h * 4;
    bitmap = CreateDIBSection(memory, (BITMAPINFO *)&header, DIB_RGB_COLORS, (void **)&pixels, NULL, 0);
    SelectObject(memory, bitmap);
    QueryPerformanceFrequency(&freq);

    for (i = 0; i < frames; i++)
    {
        double ms;

        QueryPerformanceCounter(&start);
        if (BitBlt(memory, 0, 0, w, h, screen, x, y, SRCCOPY | CAPTUREBLT)) ok++;
        GdiFlush();
        QueryPerformanceCounter(&end);
        ms = (end.QuadPart - start.QuadPart) * 1000.0 / freq.QuadPart;
        if (!i) first = ms;
        else
        {
            total += ms;
            if (ms > worst) worst = ms;
        }
        if (frames > 1) Sleep(33);
    }

    {
        unsigned int nonblack = 0, distinct = 0, last = 0;
        int n;

        for (n = 0; n < w * h; n++)
        {
            unsigned int p = pixels[n] & 0xffffff;
            if (p) nonblack++;
            if (p != last) distinct++;
            last = p;
        }
        printf("screen %dx%d at %d,%d: %d/%d reads ok, non-black %.1f%%, colour changes %u\n",
               w, h, x, y, ok, frames, 100.0 * nonblack / (w * h), distinct);
        printf("first read %.1f ms", first);
        if (frames > 1) printf(", then %.2f ms average, %.2f ms worst", total / (frames - 1), worst);
        printf("\n");
    }
    if (argc > 6) save_bmp(argv[6], &header, pixels);

    DeleteDC(memory);
    DeleteObject(bitmap);
    DeleteDC(screen);
    return ok == frames ? 0 : 1;
}
