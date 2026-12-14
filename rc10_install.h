/* Local RC10 script edits. Only insertions and two numeric substitutions
 * are distributed. SHA-256 pins both sides to chronos.py cpu-sparks.
 * Called outside DllMain, before the first supported SDK starts a scene. */
#include <wchar.h>
#define TAG_ROOT L"Data\\Scripts\\emitters\\emgfx\\"
#define TAG_BACKUP L"PhysXFluidFix-backups\\RC10\\"
typedef struct {
    const wchar_t *path;
    const char *original, *tagged;
} TagScript;
static const TagScript tagScripts[] = {
    {TAG_ROOT L"fluids.gfx",
     "2c38788d840ada824927a0dafd435a177591d1543a7baacc808a0b95591ff075",
     "109cc93e718eedd6a66bdf708f56e89bba31323aab483717871022a082499300"},
    {TAG_ROOT L"Presets\\Sparks\\positive_effect_physx.cfg",
     "86d9532e1bfc97adbb2f72b6712b1a699229e5922ab447c0738706b28ad80c40",
     "8f5f0b917aa9a77b3179da946107807ef5a30e3813970fa9aacada0b8306c378"},
    {TAG_ROOT L"Presets\\Sparks\\negative_effect_physx.cfg",
     "f8dbe0410595ae0000213b9c2e9f587165839150c1283e817ac95968931ae71e",
     "f5cca8f5c6d647d21c6b6ed8acc34601badae1d9457395b648afdbdea5e15049"}
};

static BOOL TagHash(const WCHAR *path, const char *expected)
{
    static const char hex[]="0123456789abcdef";
    BYTE digest[32];
    unsigned i;
    if (!FileSha256(path,digest)) return FALSE;
    for (i=0;i<32;++i)
        if (expected[2*i]!=hex[digest[i]>>4] || expected[2*i+1]!=hex[digest[i]&15]) return FALSE;
    return TRUE;
}

/* Paths below the executable must stay inside the installation. */
static BOOL TagPath(WCHAR *out, const WCHAR *root, const WCHAR *prefix, const WCHAR *name, BOOL create)
{
    WCHAR *p;
    DWORD attr;
    if (wcslen(root)+wcslen(prefix)+wcslen(name)>=MAX_PATH) return FALSE;
    wcscpy(out,root); wcscat(out,prefix); wcscat(out,name);
    for (p=out+wcslen(root); *p; ++p) {
        if (*p!=L'\\') continue;
        *p=0;
        attr=GetFileAttributesW(out);
        if (attr==INVALID_FILE_ATTRIBUTES && create && CreateDirectoryW(out,NULL))
            attr=GetFileAttributesW(out);
        *p=L'\\';
        if (attr==INVALID_FILE_ATTRIBUTES || !(attr&FILE_ATTRIBUTE_DIRECTORY) ||
            (attr&FILE_ATTRIBUTE_REPARSE_POINT)) return FALSE;
    }
    attr=GetFileAttributesW(out);
    return attr==INVALID_FILE_ATTRIBUTES ? GetLastError()==ERROR_FILE_NOT_FOUND :
        !(attr&(FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_DIRECTORY));
}

static BOOL StageTags(unsigned index, const WCHAR *original, const WCHAR *tmp)
{
    static const struct { unsigned at; const char *text; } insertions[] = {
        {18130,"float configure_fluid = 1;\r\nif (stack26 = 971) configure_fluid = 0\r\n"},
        {18188,"\r\n  configure_fluid = 1\r\n  if (stack26 = 971) stack27 = 1971"},
        {18261,"\r\n  if (stack26 = 971) stack27 = 0"},
        {18708,"if (configure_fluid = 1)\r\n  {\r\n    "},
        {18739,"  "},{18774,"  "},{18803,"  "},{18843,"  "},{18878,"  "},{18918,"  "},
        {18956,"  "},{18990,"  "},{19021,"  "},{19061,"  "},{19086,"  "},{19104,"  "},
        {19133,"\r\n  }"},
        {21028,"float configure_fluid = 1;\r\nif (stack26 = 972) configure_fluid = 0\r\n"},
        {21086,"\r\n  configure_fluid = 1\r\n  if (stack26 = 972) stack27 = 1972"},
        {21163,"\r\n  if (stack26 = 972) stack27 = 0"},
        {21610,"if (configure_fluid = 1)\r\n  {\r\n    "},
        {21641,"  "},{21676,"  "},{21705,"  "},{21745,"  "},{21780,"  "},{21820,"  "},
        {21858,"  "},{21892,"  "},{21923,"  "},{21967,"  "},{21992,"  "},{22010,"  "},
        {22039,"\r\n  }"}
    };
    static const DWORD sizes[]={22098,1455,1460};
    BYTE data[22550];
    DWORD n,written;
    unsigned i;
    HANDLE f=CreateFileW(original,GENERIC_READ,FILE_SHARE_READ,NULL,OPEN_EXISTING,0,NULL);
    BOOL ok;
    if (f==INVALID_HANDLE_VALUE) return FALSE;
    ok=ReadFile(f,data,sizeof(data),&n,NULL) && n==sizes[index];
    CloseHandle(f);
    if (!ok) return FALSE;
    if (index) {
        unsigned at=index==1?1165:1170;
        memmove(data+at+3,data+at+1,n-at-1);
        memcpy(data+at,index==1?"971":"972",3);
        n+=2;
    } else {
        for (i=ARRAYSIZE(insertions);i--;) {
            unsigned at=insertions[i].at, len=strlen(insertions[i].text);
            if (at>n || len>sizeof(data)-n) return FALSE;
            memmove(data+at+len,data+at,n-at);
            memcpy(data+at,insertions[i].text,len);
            n+=len;
        }
    }
    f=CreateFileW(tmp,GENERIC_WRITE,0,NULL,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,NULL);
    if (f==INVALID_HANDLE_VALUE) return FALSE;
    ok=WriteFile(f,data,n,&written,NULL) && written==n && FlushFileBuffers(f);
    CloseHandle(f);
    if (ok && TagHash(tmp,tagScripts[index].tagged)) return TRUE;
    DeleteFileW(tmp);
    return FALSE;
}

enum { TAGS_FAILED, TAGS_READY, TAGS_INSTALLED };
static int InstallTags(const WCHAR *root)
{
    struct Plan {
        WCHAR live[MAX_PATH], backup[MAX_PATH], stage[MAX_PATH];
        BOOL original, staged, changed;
    } plan[ARRAYSIZE(tagScripts)]={0};
    unsigned i, pending=0;
    int result=TAGS_FAILED;
    /* Verify the entire set before writing. Never keep copies inside Data. */
    for (i=0;i<ARRAYSIZE(plan);++i) {
        struct Plan *p=plan+i;
        const TagScript *s=tagScripts+i;
        WCHAR legacy[MAX_PATH];
        if (!TagPath(p->live,root,L"",s->path,FALSE) ||
            wcslen(p->live)+ARRAYSIZE(L".pre-chronos.bak")>MAX_PATH) return TAGS_FAILED;
        wcscpy(legacy,p->live); wcscat(legacy,L".pre-chronos.bak");
        if (GetFileAttributesW(legacy)!=INVALID_FILE_ATTRIBUTES || GetLastError()!=ERROR_FILE_NOT_FOUND)
            return TAGS_FAILED;
        if (TagHash(p->live,s->tagged)) continue;
        if (!TagHash(p->live,s->original)) return TAGS_FAILED;
        p->original=TRUE;
        ++pending;
    }
    if (!pending) return TAGS_READY;
    for (i=0;i<ARRAYSIZE(plan);++i) {
        struct Plan *p=plan+i;
        const TagScript *s=tagScripts+i;
        WCHAR stage[48];
        swprintf_s(stage,ARRAYSIZE(stage),L"rc10-%lu-%u.tmp",GetCurrentProcessId(),i);
        if (!TagPath(p->backup,root,TAG_BACKUP,s->path,TRUE)) goto cleanup;
        if (p->original && GetFileAttributesW(p->backup)==INVALID_FILE_ATTRIBUTES &&
            !CopyFileW(p->live,p->backup,TRUE)) goto cleanup;
        if (!TagHash(p->backup,s->original)) goto cleanup;
        if (!p->original) continue;
        if (!TagPath(p->stage,root,TAG_BACKUP,stage,FALSE) ||
            !StageTags(i,p->backup,p->stage)) goto cleanup;
        p->staged=TRUE;
    }
    for (i=0;i<ARRAYSIZE(plan);++i) {
        struct Plan *p=plan+i;
        if (!p->staged) continue;
        if (!TagHash(p->live,tagScripts[i].original) ||
            !MoveFileExW(p->stage,p->live,MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)) goto cleanup;
        p->staged=FALSE;
        p->changed=TRUE;
        if (!TagHash(p->live,tagScripts[i].tagged)) goto cleanup;
    }
    result=TAGS_INSTALLED;
cleanup:
    for (i=0;i<ARRAYSIZE(plan);++i) {
        struct Plan *p=plan+i;
        if (p->staged) DeleteFileW(p->stage);
        if (result==TAGS_FAILED && p->changed) {
            if (!TagHash(p->live,tagScripts[i].tagged) || !TagHash(p->backup,tagScripts[i].original) ||
                !CopyFileW(p->backup,p->stage,TRUE) ||
                !MoveFileExW(p->stage,p->live,MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH))
                LogLine("RC10 rollback incomplete. Restore Data from PhysXFluidFix-backups\\RC10.");
        }
    }
    return result;
}

static BOOL g_tagsReady;
static BOOL CALLBACK SetupTags(PINIT_ONCE once, void *arg, void **context)
{
    WCHAR path[MAX_PATH], *name;
    DWORD n=GetModuleFileNameW(NULL,path,MAX_PATH);
    int status;
    (void)once; (void)arg; (void)context;
    if (!n || n>=MAX_PATH || !(name=wcsrchr(path,L'\\')) || _wcsicmp(name+1,L"Cryostasis.exe"))
        return TRUE;
    if (AddressLimit()<=0x80000000u) {
        LogLine("RC10 needs a Large Address Aware (4 GB) Cryostasis.exe on 64-bit Windows.");
        MessageBoxW(NULL,L"RC10 requires a Large Address Aware (4 GB) version of Cryostasis.exe "
                    L"on 64-bit Windows. This game has only 2 GB of address space and may crash.\n\n"
                    L"The fix does not patch the executable. The original Steam executable may "
                    L"refuse to launch if modified. See the RC10 installation notes.",
                    L"Cryostasis PhysX Fix - 4 GB patch required",MB_OK|MB_ICONWARNING|MB_SETFOREGROUND);
        return TRUE;
    }
    if (!VerifiedGame() || !SparkLayoutSupported()) {
        LogLine("RC10 automatic setup skipped: unverified game build.");
        return TRUE;
    }
    name[1]=0;
    status=InstallTags(path);
    g_tagsReady=status!=TAGS_FAILED;
    if (status==TAGS_READY) LogLine("RC10 Chronos scripts verified");
    else if (status==TAGS_INSTALLED) {
        LogLine("RC10 Chronos scripts installed. Originals in PhysXFluidFix-backups\\RC10\\Data.");
        MessageBoxW(NULL,L"Chronos spark support installed. Close and reopen the game once "
                    L"to make sure it loads the updated effects.\n\n"
                    L"Originals are in PhysXFluidFix-backups\\RC10\\Data.",
                    L"Cryostasis PhysX Fix - setup complete",MB_OK|MB_ICONINFORMATION|MB_SETFOREGROUND);
    } else {
        LogLine("RC10 automatic setup failed. Check script versions, backups and write access.");
        MessageBoxW(NULL,L"RC10 could not verify or update the three Chronos scripts. "
                    L"Check for edited scripts, conflicting backups or a read-only installation. "
                    L"See PhysXFluidFix.log. Hybrid GPU sparks are disabled.",
                    L"Cryostasis PhysX Fix - setup incomplete",MB_OK|MB_ICONWARNING|MB_SETFOREGROUND);
    }
    return TRUE;
}

static BOOL HybridEnabled(void)
{
    DWORD mode[2];
    return g_tagsReady && Enabled("CRYO_PHYSX_GPU_SPARKS",TRUE) &&
           ReadGame(0x006d972c,mode,sizeof(mode)) && mode[0]==10 && mode[1]==4;
}
