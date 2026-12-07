/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* An in-process OLE DB fixture checks ADO provider/session lifetime without a
 * database driver. Covers Close, releasing an open connection, failed Open,
 * releasing the last connection owner through a recordset, and adopting a
 * caller's provider and session through WrapDSOandSession.
 * CoRegisterClassObject overrides MSDASQL only inside this process; no registry
 * or system provider is changed.
 * Build: winegcc -b x86_64-windows -mconsole -o ado-lifetime.exe ado-lifetime.c
 *        -lole32 -loleaut32 -luuid
 */
#define COBJMACROS
#define DBINITCONSTANTS
#include <initguid.h>
#include <msado15_backcompat.h>
#include <msdasql.h>
#include <oledb.h>
#include <stdio.h>
static LONG refs, session_refs, initialized, uninitialized;
static HRESULT init_result = S_OK;
static IDBInitialize init;
static IDBProperties props;
static IDBCreateSession create_session;
static IUnknown session;
static HRESULT WINAPI qi(IDBInitialize *iface, REFIID iid, void **out)
{
    *out = NULL;
    if (IsEqualIID(iid, &IID_IUnknown) || IsEqualIID(iid, &IID_IDBInitialize))
        *out = &init;
    else if (IsEqualIID(iid, &IID_IDBProperties))
        *out = &props;
    else if (IsEqualIID(iid, &IID_IDBCreateSession))
        *out = &create_session;
    else
        return E_NOINTERFACE;
    ++refs;
    return S_OK;
}
static ULONG WINAPI addref(IDBInitialize *iface)
{
    return ++refs;
}
static ULONG WINAPI release(IDBInitialize *iface)
{
    return --refs;
}
static HRESULT WINAPI initialize(IDBInitialize *iface)
{
    ++initialized;
    return init_result;
}
static HRESULT WINAPI uninitialize(IDBInitialize *iface)
{
    ++uninitialized;
    return S_OK;
}
static IDBInitializeVtbl init_vtbl = {qi, addref, release, initialize, uninitialize};
static IDBInitialize init = {&init_vtbl};
static HRESULT WINAPI props_qi(IDBProperties *iface, REFIID iid, void **out)
{
    return qi(&init, iid, out);
}
static ULONG WINAPI props_addref(IDBProperties *iface)
{
    return ++refs;
}
static ULONG WINAPI props_release(IDBProperties *iface)
{
    return --refs;
}
static HRESULT WINAPI getprops(IDBProperties *i, ULONG n, const DBPROPIDSET *s, ULONG *count, DBPROPSET **p)
{
    return E_NOTIMPL;
}
static HRESULT WINAPI getinfo(IDBProperties *i, ULONG n, const DBPROPIDSET *s, ULONG *count,
                              DBPROPINFOSET **p, OLECHAR **d)
{
    return E_NOTIMPL;
}
static HRESULT WINAPI setprops(IDBProperties *i, ULONG n, DBPROPSET *s)
{
    return S_OK;
}
static IDBPropertiesVtbl props_vtbl = {props_qi, props_addref, props_release, getprops, getinfo, setprops};
static IDBProperties props = {&props_vtbl};
static HRESULT WINAPI session_qi(IUnknown *i, REFIID iid, void **out)
{
    *out = NULL;
    if (!IsEqualIID(iid, &IID_IUnknown))
        return E_NOINTERFACE;
    *out = i;
    ++session_refs;
    return S_OK;
}
static ULONG WINAPI session_addref(IUnknown *i)
{
    return ++session_refs;
}
static ULONG WINAPI session_release(IUnknown *i)
{
    return --session_refs;
}
static IUnknownVtbl session_vtbl = {session_qi, session_addref, session_release};
static IUnknown session = {&session_vtbl};
static HRESULT WINAPI create_qi(IDBCreateSession *iface, REFIID iid, void **out)
{
    return qi(&init, iid, out);
}
static ULONG WINAPI create_addref(IDBCreateSession *i)
{
    return ++refs;
}
static ULONG WINAPI create_release(IDBCreateSession *i)
{
    return --refs;
}
static HRESULT WINAPI createsession(IDBCreateSession *i, IUnknown *outer, REFIID iid, IUnknown **out)
{
    return session_qi(&session, iid, (void **)out);
}
static IDBCreateSessionVtbl create_vtbl = {create_qi, create_addref, create_release, createsession};
static IDBCreateSession create_session = {&create_vtbl};
static HRESULT WINAPI factory_qi(IClassFactory *i, REFIID iid, void **out)
{
    *out = NULL;
    if (!IsEqualIID(iid, &IID_IUnknown) && !IsEqualIID(iid, &IID_IClassFactory))
        return E_NOINTERFACE;
    *out = i;
    return S_OK;
}
static ULONG WINAPI factory_addref(IClassFactory *i)
{
    return 2;
}
static ULONG WINAPI factory_release(IClassFactory *i)
{
    return 1;
}
static HRESULT WINAPI factory_create(IClassFactory *i, IUnknown *outer, REFIID iid, void **out)
{
    return qi(&init, iid, out);
}
static HRESULT WINAPI factory_lock(IClassFactory *i, BOOL lock)
{
    return S_OK;
}
static IClassFactoryVtbl factory_vtbl = {factory_qi, factory_addref, factory_release, factory_create,
                                         factory_lock};
static IClassFactory factory = {&factory_vtbl};

static int test_wrapped_connections(void)
{
    static const struct
    {
        const char *name;
        BOOL dso, session, close;
    } cases[] =
    {
        {"wrap and release", TRUE, TRUE, FALSE},
        {"wrap and Close", TRUE, TRUE, TRUE},
        {"wrap data source only", TRUE, FALSE, TRUE},
        {"wrap session only", FALSE, TRUE, TRUE},
        {"wrap without a provider", FALSE, FALSE, TRUE},
    };
    int failures = 0;

    for (unsigned int i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i)
    {
        IUnknown *dso_in = cases[i].dso ? (IUnknown *)&props : NULL;
        IUnknown *session_in = cases[i].session ? &session : NULL;
        IUnknown *dso_out = NULL, *session_out = NULL;
        ADOConnectionConstruction15 *construct;
        _Connection *connection;
        LONG state = -1;
        BOOL passed;
        HRESULT hr;

        refs = cases[i].dso;
        session_refs = cases[i].session;
        initialized = uninitialized = 0;
        hr = CoCreateInstance(&CLSID_Connection, NULL, CLSCTX_INPROC_SERVER, &IID__Connection,
                              (void **)&connection);
        if (FAILED(hr))
        {
            printf("FAIL create wrapped connection %#lx\n", hr);
            return failures + 1;
        }
        hr = _Connection_QueryInterface(connection, &IID_ADOConnectionConstruction15, (void **)&construct);
        if (FAILED(hr))
        {
            printf("FAIL get ADOConnectionConstruction15 %#lx\n", hr);
            _Connection_Release(connection);
            return failures + 1;
        }

        hr = ADOConnectionConstruction15_WrapDSOandSession(construct, dso_in, session_in);
        passed = hr == S_OK && refs == cases[i].dso && session_refs == cases[i].session;
        hr = _Connection_get_State(connection, &state);
        passed = passed && hr == S_OK && state == adStateOpen;
        hr = ADOConnectionConstruction15_WrapDSOandSession(construct, NULL, NULL);
        passed = passed && hr == E_ACCESSDENIED;
        hr = ADOConnectionConstruction15_get_DSO(construct, &dso_out);
        passed = passed && hr == S_OK && dso_out == dso_in && refs == 2 * cases[i].dso;
        if (dso_out) IUnknown_Release(dso_out);
        hr = ADOConnectionConstruction15_get_Session(construct, &session_out);
        passed = passed && hr == S_OK && session_out == session_in && session_refs == 2 * cases[i].session;
        if (session_out) IUnknown_Release(session_out);

        if (!session_in)
        {
            BSTR command = SysAllocString(L"SELECT 1");
            _Recordset *recordset = NULL;
            VARIANT missing;

            V_VT(&missing) = VT_ERROR;
            V_ERROR(&missing) = DISP_E_PARAMNOTFOUND;
            hr = _Connection_OpenSchema(connection, adSchemaTables, missing, missing, &recordset);
            passed = passed && hr == MAKE_HRESULT(SEVERITY_ERROR, FACILITY_CONTROL, adErrFeatureNotAvailable);
            if (recordset) _Recordset_Release(recordset);
            recordset = NULL;
            hr = _Connection_Execute(connection, command, NULL, adCmdText, &recordset);
            passed = passed && hr == MAKE_HRESULT(SEVERITY_ERROR, FACILITY_CONTROL, adErrObjectClosed);
            if (recordset) _Recordset_Release(recordset);
            SysFreeString(command);
        }
        if (cases[i].close)
        {
            hr = _Connection_Close(connection);
            passed = passed && hr == S_OK && !refs && !session_refs;
        }
        ADOConnectionConstruction15_Release(construct);
        if (_Connection_Release(connection)) passed = FALSE;
        passed = passed && !refs && !session_refs && !initialized && !uninitialized;
        printf("%s %s: provider_refs=%ld session_refs=%ld init=%ld uninit=%ld\n",
               passed ? "PASS" : "FAIL", cases[i].name, refs, session_refs, initialized, uninitialized);
        failures += !passed;
    }
    return failures;
}

int main(void)
{
    static const char *names[] = {"explicit Close", "release open connection", "failed Open",
                                 "release recordset connection"};
    DWORD cookie;
    HRESULT hr, close_hr;
    _Connection *connection;
    _Recordset *recordset;
    BSTR str;
    int n, failures = 0;
    ULONG remaining;
    BOOL passed;

    CoInitialize(NULL);
    hr = CoRegisterClassObject(&CLSID_MSDASQL, (IUnknown *)&factory, CLSCTX_INPROC_SERVER, REGCLS_MULTIPLEUSE,
                               &cookie);
    if (FAILED(hr))
    {
        printf("FAIL register fixture %#lx\n", hr);
        return 2;
    }
    for (n = 0; n < sizeof(names) / sizeof(names[0]); n++)
    {
        refs = session_refs = initialized = uninitialized = 0;
        init_result = n == 2 ? E_FAIL : S_OK;
        hr = CoCreateInstance(&CLSID_Connection, NULL, CLSCTX_INPROC_SERVER, &IID__Connection,
                              (void **)&connection);
        if (FAILED(hr))
        {
            printf("FAIL create connection %#lx\n", hr);
            failures++;
            break;
        }
        str = SysAllocString(L"Provider=MSDASQL;");
        hr = _Connection_Open(connection, str, NULL, NULL, adConnectUnspecified);
        SysFreeString(str);
        passed = hr == (n == 2 ? E_FAIL : S_OK);
        close_hr = S_OK;
        if (n == 0 && SUCCEEDED(hr))
            close_hr = _Connection_Close(connection);
        if (n == 3 && SUCCEEDED(hr))
        {
            hr = CoCreateInstance(&CLSID_Recordset, NULL, CLSCTX_INPROC_SERVER, &IID__Recordset,
                                  (void **)&recordset);
            if (SUCCEEDED(hr))
            {
                hr = _Recordset_putref_ActiveConnection(recordset, (IDispatch *)connection);
                /* Only the recordset now owns this open connection. Destroying
                 * it must release the provider and session, too. */
                remaining = _Connection_Release(connection);
                passed = passed && hr == S_OK && remaining == 1;
                remaining = _Recordset_Release(recordset);
            }
            else
            {
                passed = FALSE;
                remaining = _Connection_Release(connection);
            }
        }
        else remaining = _Connection_Release(connection);
        passed = passed && close_hr == S_OK && !remaining && !refs && !session_refs && initialized == 1 &&
                 uninitialized == 1;
        printf("%s %s: open=%#lx close=%#lx provider_refs=%ld session_refs=%ld init=%ld uninit=%ld\n",
               passed ? "PASS" : "FAIL", names[n], hr, close_hr, refs, session_refs, initialized,
               uninitialized);
        failures += !passed;
    }
    CoRevokeClassObject(cookie);
    failures += test_wrapped_connections();
    CoUninitialize();
    printf("RESULT ado-lifetime failed=%d\n", failures);
    return failures != 0;
}
