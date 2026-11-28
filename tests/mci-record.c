/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* Recording through MCI, as PowerPoint's Insert > Audio > Record Audio does:
 * its Record Sound dialog shows the length of what was recorded, plays it,
 * and saves it. The length stayed 0 while and after recording, so the dialog
 * acted as if nothing had been recorded.
 *
 * usage: mci-record.exe OUTPUT.wav
 *
 * Run it against the private PipeWire of tests/capture-fixture.sh, whose
 * microphone plays a tone. Prints PASS or FAIL lines. Uses winmm only. */
#include <windows.h>
#include <mmsystem.h>
#include <stdio.h>
#include <stdlib.h>

static int failures;

static void check(const char *what, BOOL ok, const char *detail)
{
    printf("%s %s (%s)\n", ok ? "PASS" : "FAIL", what, detail);
    if (!ok) failures++;
}

static MCIERROR mci(const char *command, char *out, DWORD size)
{
    char error[256] = "";
    MCIERROR e = mciSendStringA(command, out, size, NULL);

    if (e) mciGetErrorStringA(e, error, sizeof(error));
    printf("  %-48s -> %lu %s %s\n", command, e, out ? out : "", error);
    return e;
}

static long number(const char *command)
{
    char out[64] = "";
    return mci(command, out, sizeof(out)) ? -1 : atol(out);
}

int main(int argc, char **argv)
{
    char command[MAX_PATH + 32], detail[128];
    long during, after, position, length;
    DWORD read, header[11];
    HANDLE file;
    short samples[4410];
    int i, peak = 0;

    if (argc != 2) return 2;
    DeleteFileA(argv[1]);
    setvbuf(stdout, NULL, _IONBF, 0);

    check("open a new recording", !mci("open new type waveaudio alias rec", NULL, 0), "");
    mci("set rec time format ms bitspersample 16 channels 1 samplespersec 44100", NULL, 0);
    check("record starts", !mci("record rec", NULL, 0), "");
    Sleep(1000);
    during = number("status rec length");
    sprintf(detail, "%ld ms", during);
    check("the length grows while recording", during >= 500, detail);
    Sleep(1000);
    mci("stop rec", NULL, 0);
    after = number("status rec length");
    sprintf(detail, "%ld ms", after);
    check("the length after recording is what was recorded", after >= 1500 && after <= 3000, detail);

    /* Play it back, as the dialog's Play button does: it moves the file position. */
    check("the recording plays", !mci("play rec from 0 wait", NULL, 0), "");
    position = number("status rec position");
    sprintf(detail, "%ld of %ld ms", position, after);
    check("playing ends at the end", position == after, detail);

    sprintf(command, "save rec \"%s\" wait", argv[1]);
    check("save", !mci(command, NULL, 0), "");
    mci("close rec", NULL, 0);

    file = CreateFileA(argv[1], GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    check("the file exists", file != INVALID_HANDLE_VALUE, argv[1]);
    if (file == INVALID_HANDLE_VALUE) return 1;
    ReadFile(file, header, sizeof(header), &read, NULL);
    sprintf(detail, "data chunk %lu bytes, file %lu bytes", header[10], GetFileSize(file, NULL));
    check("the data chunk's size is the data's",
            header[9] == mmioFOURCC('d','a','t','a') && header[10] == GetFileSize(file, NULL) - 44, detail);
    sprintf(detail, "RIFF %lu bytes", header[1]);
    check("the RIFF size is the file's", header[1] == GetFileSize(file, NULL) - 8, detail);
    SetFilePointer(file, 44 + 44100 * 2 / 2, NULL, FILE_BEGIN);
    ReadFile(file, samples, sizeof(samples), &read, NULL);
    CloseHandle(file);
    for (i = 0; i < read / 2; i++) if (abs(samples[i]) > peak) peak = abs(samples[i]);
    sprintf(detail, "peak %d", peak);
    check("it holds the tone", peak > 3000, detail);

    sprintf(command, "open \"%s\" type waveaudio alias saved", argv[1]);
    mci(command, NULL, 0);
    mci("set saved time format ms", NULL, 0);
    length = number("status saved length");
    sprintf(detail, "%ld of %ld ms", length, after);
    check("the saved file has the recording's length", length == after, detail);
    mci("close saved", NULL, 0);

    puts(failures ? "mci record: FAILED" : "mci record: passed");
    return failures ? 1 : 0;
}
