/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* What Office's isolated conversion environment (OICE) needs to run its 3D
 * model transcoder, model3dtranscoderwin32.exe, in an AppContainer: Insert >
 * 3D Models failed with "An error occurred while importing this file".
 *
 * - CreateAppContainerProfile makes the profile (it was E_NOTIMPL), with the
 *   AC\Temp folder, and GetAppContainerFolderPath finds it;
 * - an object created without a security descriptor reports a DACL (Office
 *   reads it to add the container, and crashed on a NULL one);
 * - CreateProcess accepts PROC_THREAD_ATTRIBUTE_SECURITY_CAPABILITIES and the
 *   child's TEMP is the container's AC\Temp, where Office leaves the model.
 *
 * Prints PASS or FAIL lines.
 * Build: winegcc -b x86_64-windows -mconsole -I wine/include -o appcontainer.exe
 *        appcontainer.c -ladvapi32 -lole32 */
#include <windows.h>
#include <sddl.h>
#include <userenv.h>
#include <stdio.h>

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

static int failures;

static HRESULT (WINAPI *pCreateAppContainerProfile)(PCWSTR, PCWSTR, PCWSTR, SID_AND_ATTRIBUTES *, DWORD, PSID *);
static HRESULT (WINAPI *pDeleteAppContainerProfile)(PCWSTR);
static HRESULT (WINAPI *pDeriveAppContainerSidFromAppContainerName)(PCWSTR, PSID *);
static HRESULT (WINAPI *pGetAppContainerFolderPath)(PCWSTR, PWSTR *);

static void check( const char *what, BOOL ok, DWORD value )
{
    printf( "%s %s (%#lx)\n", ok ? "PASS" : "FAIL", what, value );
    if (!ok) failures++;
}

int main( int argc, char **argv )
{
    static const WCHAR name[] = L"TuxOffice.AppContainerTest";
    WCHAR *folder = NULL, *sid_string = NULL, temp[MAX_PATH], cmdline[MAX_PATH + 16], out[MAX_PATH];
    SECURITY_CAPABILITIES caps = {0};
    STARTUPINFOEXW si = {{sizeof(si)}};
    PROCESS_INFORMATION pi;
    SECURITY_ATTRIBUTES sa = {sizeof(sa), NULL, TRUE};
    PSID sid = NULL, derived = NULL;
    char sd[256];
    SIZE_T size = 0;
    DWORD len, read = 0;
    BOOL present = FALSE, defaulted;
    PACL dacl = NULL;
    HANDLE event, pipe_read, pipe_write;
    HRESULT hr;

    if (argc > 1)  /* the child: report TEMP */
    {
        GetEnvironmentVariableW( L"TEMP", out, ARRAY_SIZE(out) );
        WriteFile( GetStdHandle( STD_OUTPUT_HANDLE ), out, (lstrlenW( out ) + 1) * sizeof(WCHAR), &len, NULL );
        return 0;
    }
    setvbuf( stdout, NULL, _IONBF, 0 );
    {
        HMODULE userenv = LoadLibraryW( L"userenv.dll" );
        pCreateAppContainerProfile = (void *)GetProcAddress( userenv, "CreateAppContainerProfile" );
        pDeleteAppContainerProfile = (void *)GetProcAddress( userenv, "DeleteAppContainerProfile" );
        pDeriveAppContainerSidFromAppContainerName = (void *)GetProcAddress( userenv, "DeriveAppContainerSidFromAppContainerName" );
        pGetAppContainerFolderPath = (void *)GetProcAddress( userenv, "GetAppContainerFolderPath" );
        check( "userenv exports the AppContainer profile functions", pCreateAppContainerProfile &&
               pDeleteAppContainerProfile && pDeriveAppContainerSidFromAppContainerName && pGetAppContainerFolderPath, 0 );
        if (failures) return 1;
    }

    pDeleteAppContainerProfile( name );
    hr = pCreateAppContainerProfile( name, name, name, NULL, 0, &sid );
    check( "CreateAppContainerProfile", hr == S_OK && sid, hr );
    if (FAILED(hr)) return 1;
    hr = pCreateAppContainerProfile( name, name, name, NULL, 0, &derived );
    check( "a second create says it exists", hr == HRESULT_FROM_WIN32( ERROR_ALREADY_EXISTS ), hr );
    pDeriveAppContainerSidFromAppContainerName( name, &derived );
    check( "the profile's SID is the derived one", derived && EqualSid( sid, derived ), 0 );
    ConvertSidToStringSidW( sid, &sid_string );
    hr = pGetAppContainerFolderPath( sid_string, &folder );
    check( "GetAppContainerFolderPath", hr == S_OK && folder, hr );
    if (FAILED(hr)) return 1;
    swprintf( temp, ARRAY_SIZE(temp), L"%s\\Temp", folder );
    printf( "  %ls\n", folder );
    check( "it ends in Packages\\<name>\\AC", wcsstr( folder, L"\\Packages\\TuxOffice.AppContainerTest\\AC" ) != NULL, 0 );
    check( "with a Temp folder", GetFileAttributesW( temp ) != INVALID_FILE_ATTRIBUTES, GetLastError() );

    event = CreateEventW( NULL, TRUE, FALSE, NULL );
    check( "an unnamed event has a DACL",
           GetKernelObjectSecurity( event, DACL_SECURITY_INFORMATION, sd, sizeof(sd), &len ) &&
           GetSecurityDescriptorDacl( sd, &present, &dacl, &defaulted ) && present && dacl, GetLastError() );
    CloseHandle( event );

    CreatePipe( &pipe_read, &pipe_write, &sa, 0 );
    SetHandleInformation( pipe_read, HANDLE_FLAG_INHERIT, 0 );
    caps.AppContainerSid = sid;
    InitializeProcThreadAttributeList( NULL, 1, 0, &size );
    si.lpAttributeList = HeapAlloc( GetProcessHeap(), 0, size );
    InitializeProcThreadAttributeList( si.lpAttributeList, 1, 0, &size );
    check( "UpdateProcThreadAttribute(SECURITY_CAPABILITIES)",
           UpdateProcThreadAttribute( si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_SECURITY_CAPABILITIES,
                                      &caps, sizeof(caps), NULL, NULL ), GetLastError() );
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdOutput = pipe_write;
    GetModuleFileNameW( NULL, out, ARRAY_SIZE(out) );
    swprintf( cmdline, ARRAY_SIZE(cmdline), L"\"%s\" child", out );
    if (CreateProcessW( NULL, cmdline, NULL, NULL, TRUE, EXTENDED_STARTUPINFO_PRESENT, NULL, NULL,
                        &si.StartupInfo, &pi ))
    {
        CloseHandle( pipe_write );
        WaitForSingleObject( pi.hProcess, 10000 );
        memset( out, 0, sizeof(out) );
        ReadFile( pipe_read, out, sizeof(out) - sizeof(WCHAR), &read, NULL );
        printf( "  child TEMP %ls\n", out );
        check( "the child's TEMP is AC\\Temp", !lstrcmpiW( out, temp ), read );
        CloseHandle( pi.hProcess );
        CloseHandle( pi.hThread );
    }
    else check( "CreateProcess with security capabilities", FALSE, GetLastError() );

    swprintf( out, ARRAY_SIZE(out), L"%s\\modeldatainput", temp );
    CloseHandle( CreateFileW( out, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL ) );
    check( "DeleteAppContainerProfile", pDeleteAppContainerProfile( name ) == S_OK, 0 );
    check( "and its folder, with what was left in it", GetFileAttributesW( temp ) == INVALID_FILE_ATTRIBUTES, 0 );
    CoTaskMemFree( folder );
    folder = NULL;
    check( "the profile is gone", FAILED(pGetAppContainerFolderPath( sid_string, &folder )), 0 );

    puts( failures ? "appcontainer: FAILED" : "appcontainer: passed" );
    return failures ? 1 : 0;
}
