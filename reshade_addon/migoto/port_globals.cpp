// ===========================================================================
//  port_globals -- OUR file. PORT-LEAF.
//
//  Supplies the handful of definitions their engine links against that live in D3D11Wrapper.cpp, a
//  file we do NOT take. Below is a line-by-line accounting of all 1,207 lines of that file, because
//  "we omitted it" is not a reason -- every omission needs one.
//
//  ---------------------------------------------------------------------------------------------
//  D3D11Wrapper.cpp, 1207 lines: what we take and what we do not
//  ---------------------------------------------------------------------------------------------
//   :1-33    includes / comments                    OMIT - boilerplate; we include what we need.
//   :34-35   Globals StaticG; Globals *G = &StaticG  TAKE - reproduced verbatim below. This is the
//                                                   engine's entire global state.
//   :37-39   LogFile, gLogDebug, gLogVerbosity      TAKE - their log.h writes through these.
//   :50      resource_creation_mode_lock            TAKE - held around resource creation; their
//                                                   CommandList code takes it. (:383 initialises it.)
//   :60-93   verify_intended_target_late()          OMIT - checks the DLL was loaded into the
//                                                   intended game exe. ReShade decides what loads us.
//   :95-126  InitializeDLL()                        OMIT the body, TAKE LoadConfigFile() (:110). The
//                                                   rest is DLL bootstrap: the init guard, the
//                                                   default-locale record, the target-exe check, the
//                                                   init delay.
//   :128-130 DestroyDLL()                           OMIT - empty. Ours still saves the settings on
//                                                   exit (PortApi::SaveSettingsOnExit).
//   :132-299 ~28x D3DKMT* forwarders                OMIT - these exist ONLY because 3dmigoto ships as
//                                                   a replacement d3d11.dll and must re-export every
//                                                   symbol the real one does, forwarding to it. We are
//                                                   a ReShade addon and export no d3d11 entry points,
//                                                   so there is nothing to forward.
//   :301-373 D3D10DDI typedefs, loader plumbing     OMIT - same reason.
//   :375-479 InitD311(), function-pointer loading   OMIT - loads the system d3d11.dll to forward into.
//                                                   We never create or wrap a D3D11 device.
//   :381-384 FOUR InitializeCriticalSectionPretty   TAKE three - G->mCriticalSection, G->mResourcesLock
//                                                   and resource_creation_mode_lock. Their parser
//                                                   takes G->mCriticalSection while registering command
//                                                   lists, and entering an uninitialised
//                                                   CRITICAL_SECTION is an access violation.
//                                                   G->mShaderBindingsLock: nothing we compile takes it.
//   :481-497 D3D11On12CreateDevice export           OMIT - and proven actively harmful here: calling
//                                                   it against this game's device crashes UE's present
//                                                   path with E_NOTIMPL. See memory
//                                                   [[d3d11on12-not-viable]].
//   :499-586 OpenAdapter10 / D3D11Core* / D3DKMT*    OMIT - more re-exports.
//   :596-603 EnableDebugFlags()                     OMIT - adds the D3D11 debug layer at device
//                                                   creation; the game owns device creation.
//   :611-628 ShowDebugInfo()                        OMIT - logs D3D11 device caps.
//   :668-697 ForceDX11()                            OMIT - clamps feature levels at creation time.
//   :699-785 wrap_d3d11_device_and_context()        OMIT - constructs HackerDevice/HackerContext
//                                                   around a real D3D11 device. Our equivalent is the
//                                                   DX12-backed shim; this is THE leaf boundary.
//   :824-904   D3D11CreateDevice()                  OMIT - the game creates a D3D12 device itself.
//   :944-1033  D3D11CreateDeviceAndSwapChain()      OMIT - likewise.
//   :1045-1181 ReplaceOnMatch / Hooked_LoadLibraryExW  OMIT - LoadLibrary interception used to get
//                                                   their DLL in front of the game's. ReShade already
//                                                   put us in the process.
//   :1204-1207 CBTProc()                            OMIT - CBT window hook, part of the same
//                                                   injection mechanism.
//
//  Net: a handful of lines are load-bearing for the engine; the rest exist to make a DLL impersonate
//  d3d11.dll -- a job ReShade already does for us.
// ===========================================================================

#include "globals.h"
#include "Overlay.h"       // LogLevel, Overlay
#include "ShaderRegex.h"   // ShaderRegexGroup, ShaderRegexPattern
#include "nvprofile.h"     // ProfileSettings
#include "Hunting.h"       // MigotoIncludeHandler, ParseHuntingSection
#include "IniHandler.h"    // GetIniStringAndLog -- their own ini reader, for analyse_options
#include "input.h"
#include "util.h"          // parse_enum_option_string
#include "DLLMainHook.h"   // cHookMgr
#include "../core/log.h" // our logger, which LogOverlay is routed to
#include "log.h"         // LogInfo / vLogInfo, as ShaderRegex.cpp logs
#include "port_api_internal.h" // ShaderRegexPatternText
#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <iterator>
#include <mutex>
#include <string>
#include <unordered_map>

Globals  StaticG;
Globals* G = &StaticG;

FILE*        LogFile = nullptr;
bool         gLogDebug = false;
LogVerbosity gLogVerbosity = LogVerbosity::INVALID;

CRITICAL_SECTION resource_creation_mode_lock;

HINSTANCE migoto_handle = nullptr;

void LogOverlay(LogLevel level, char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    char buf[2048];
    _vsnprintf_s(buf, sizeof(buf), _TRUNCATE, fmt, ap);
    va_end(ap);
    // Trailing newlines are theirs; our logger adds its own.
    for (int i = (int)strnlen(buf, sizeof(buf)) - 1; i >= 0 && (buf[i] == '\n' || buf[i] == '\r'); --i)
        buf[i] = '\0';
    if (level == LOG_DIRE || level == LOG_WARNING || level == LOG_WARNING_MONOSPACE)
        logger::write("migoto: %s", buf);
    else
        logger::info("migoto: %s", buf);
}

void LogOverlayW(LogLevel level, wchar_t* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    wchar_t wbuf[2048];
    _vsnwprintf_s(wbuf, _countof(wbuf), _TRUNCATE, fmt, ap);
    va_end(ap);
    for (int i = (int)wcsnlen(wbuf, _countof(wbuf)) - 1; i >= 0 && (wbuf[i] == L'\n' || wbuf[i] == L'\r'); --i)
        wbuf[i] = L'\0';
    if (level == LOG_DIRE || level == LOG_WARNING || level == LOG_WARNING_MONOSPACE)
        logger::write("migoto: %S", wbuf);
    else
        logger::info("migoto: %S", wbuf);
}

std::map<std::wstring, ShaderRegexGroup> shader_regex_groups;
std::vector<ShaderRegexGroup*>           shader_regex_group_index;
unsigned int                             shader_regex_hash = 0;

ProfileSettings profile_settings;

void ParseHuntingSection()
{
    wchar_t buf[MAX_PATH];

    // theirs: Hunting.cpp ParseHuntingSection, verbatim apart from the log line.
    if (GetIniStringAndLog(L"Hunting", L"analyse_options", 0, buf, MAX_PATH)) {
        G->def_analyse_options = parse_enum_option_string<wchar_t*, FrameAnalysisOptions>(FrameAnalysisOptionNames, buf, NULL);
    } else {
        G->def_analyse_options = FrameAnalysisOptions::INVALID;
    }
    logger::write("PORT: [Hunting] analyse_options = 0x%08x (from d3dx.ini)",
        (unsigned)G->def_analyse_options);
    G->config_reloadable = RegisterIniKeyBinding(L"Hunting", L"reload_config", FlagConfigReload, NULL, 0, NULL);
}

// CleanupShaderMaps drops a released shader from their hunting maps. We keep no such maps.
void CleanupShaderMaps(ID3D11DeviceChild*) {}

// theirs: Hunting.cpp MigotoIncludeHandler -- an #include resolves against the including file's directory
// (recursive_include) or the first file's, else the working directory; their file is not built here.
MigotoIncludeHandler::MigotoIncludeHandler(const char* path)
{
    push_dir(path);
}

void MigotoIncludeHandler::push_dir(const char* path)
{
    const char* const bs = strrchr(path, '\\');
    const char* const fs = strrchr(path, '/');
    const char* const dir_sep = !bs ? fs : !fs ? bs : (bs > fs ? bs : fs);
    dir_stack.push_back(dir_sep ? std::string(path, (size_t)(dir_sep - path + 1)) : std::string());
}

HRESULT MigotoIncludeHandler::Open(D3D_INCLUDE_TYPE, LPCSTR pFileName, LPCVOID,
    LPCVOID* ppData, UINT* pBytes)
{
    if (!ppData || !pBytes) return E_INVALIDARG;
    *ppData = nullptr;
    *pBytes = 0;
    std::string apath = (G->recursive_include ? dir_stack.back() : dir_stack.front()) + pFileName;
    FILE*       f = nullptr;
    if ((fopen_s(&f, apath.c_str(), "rb") != 0 || !f) && !G->recursive_include) {
        apath = pFileName;
        fopen_s(&f, apath.c_str(), "rb");
    }
    if (!f) return E_FAIL;
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (len < 0) {
        fclose(f);
        return E_FAIL;
    }
    char*  buf = new char[(size_t)len + 1];
    size_t got = fread(buf, 1, (size_t)len, f);
    fclose(f);
    buf[got] = '\0';
    *ppData = buf;
    *pBytes = (UINT)got;
    push_dir(apath.c_str());
    return S_OK;
}

HRESULT MigotoIncludeHandler::Close(LPCVOID pData)
{
    delete[] (char*)pData;
    dir_stack.pop_back();
    return S_OK;
}

void Overlay::DrawOverlay(void) {}
void ClearNotices() {}

CNktHookLib cHookMgr;

DWORD tls_idx = TLS_OUT_OF_INDEXES;

// NvAPIOverride re-arms NVAPI's stereo state before a driver call. No NVAPI here.
void NvAPIOverride() {}

int parse_ini_profile_line(std::wstring*, std::wstring*)
{
    return 0;
}

// ---- ShaderRegex.cpp :12-326, PORTED: the patterns compile, match and replace as on DX11. The text they run on
// is a DX11-style view of the DX12 shader (rabbitfx/regex_view), not the shader itself.
static void log_pcre2_error_nonl(int err, const char* fmt, ...)
{
    PCRE2_UCHAR buf[120];
    va_list ap;

    pcre2_get_error_message(err, buf, sizeof(buf));

    va_start(ap, fmt);
    vLogInfo(fmt, ap);
    va_end(ap);

    LogInfo(": %s\n", buf);
}

static bool find_dcl_end(std::string* asm_text, size_t* dcl_end_pos)
{
    *dcl_end_pos = asm_text->rfind("\ndcl_");
    *dcl_end_pos = asm_text->find("\n", *dcl_end_pos + 1);

    if (*dcl_end_pos == std::string::npos) {
        LogInfo("WARNING: Unable to locate end of shader declarations!\n");
        return false;
    }

    return true;
}

static bool insert_declarations(std::string* asm_text, ShaderRegexDeclarations* declarations)
{
    std::string insert_str;
    size_t dcl_end = 0;
    bool patch = false;

    if (!find_dcl_end(asm_text, &dcl_end)) return false;

    for (auto i = declarations->begin(); i != declarations->end(); i++) {
        insert_str = std::string("\n") + *i;

        if (asm_text->find(insert_str + std::string("\n")) != std::string::npos) continue;

        asm_text->insert(dcl_end, insert_str);
        dcl_end += insert_str.size();

        patch = true;
    }

    return patch;
}

static bool find_dcl_temps(std::string* asm_text, size_t* dcl_temps_pos)
{
    *dcl_temps_pos = asm_text->find("\ndcl_temps ", 0);
    return *dcl_temps_pos != std::string::npos;
}

static unsigned get_dcl_temps(std::string* asm_text)
{
    size_t dcl_temps = 0;

    if (!find_dcl_temps(asm_text, &dcl_temps)) return 0;

    return (unsigned)stoul(asm_text->substr(dcl_temps + 10, 4));
}

static bool update_dcl_temps(std::string* asm_text, size_t new_val)
{
    size_t dcl_temps = 0;
    size_t dcl_temps_end = 0;
    size_t dcl_end = 0;
    std::string insert_str;

    if (find_dcl_temps(asm_text, &dcl_temps)) {
        dcl_temps += 11;
        dcl_temps_end = asm_text->find("\n", dcl_temps);
        asm_text->replace(dcl_temps, dcl_temps_end - dcl_temps, std::to_string(new_val));
        return true;
    }

    if (!find_dcl_end(asm_text, &dcl_end)) return false;

    insert_str = std::string("\ndcl_temps ") + std::to_string(new_val);
    asm_text->insert(dcl_end, insert_str);

    return true;
}

namespace {

struct PatternTexts {
    std::mutex mtx;
    std::unordered_map<const void*, std::string> by_code;
};

PatternTexts& Texts()
{
    static PatternTexts* const t = new PatternTexts;
    return *t;
}

} // namespace

bool PortApi::ShaderRegexPatternText(const void* code, std::string* out)
{
    PatternTexts& t = Texts();
    std::lock_guard<std::mutex> l(t.mtx);
    const auto it = t.by_code.find(code);
    if (it == t.by_code.end()) return false;
    *out = it->second;
    return true;
}

ShaderRegexPattern::ShaderRegexPattern()
    : regex(nullptr),
      do_replace(false)
{}
ShaderRegexPattern::~ShaderRegexPattern()
{
    if (!regex) return;
    {
        PatternTexts& t = Texts();
        std::lock_guard<std::mutex> l(t.mtx);
        t.by_code.erase(regex);
    }
    pcre2_code_free(regex);
}

bool ShaderRegexPattern::compile(std::string* pattern)
{
    uint32_t name_table_entry_size = 0;
    uint32_t name_table_count = 0;
    PCRE2_SPTR name_table = nullptr;
    PCRE2_SIZE err_off = 0;
    int err = 0;

    regex = pcre2_compile((PCRE2_SPTR)pattern->c_str(), pattern->length(), PCRE2_CASELESS | PCRE2_MULTILINE, &err,
        &err_off, NULL);
    if (!regex) {
        log_pcre2_error_nonl(err, "  WARNING: PCRE2 regex compilation failed at offset %u", (unsigned)err_off);
        return false;
    }

    pcre2_jit_compile(regex, 0);
    {
        PatternTexts& t = Texts();
        std::lock_guard<std::mutex> l(t.mtx);
        t.by_code[regex] = *pattern;
    }

    pcre2_pattern_info(regex, PCRE2_INFO_NAMECOUNT, &name_table_count);
    pcre2_pattern_info(regex, PCRE2_INFO_NAMEENTRYSIZE, &name_table_entry_size);
    pcre2_pattern_info(regex, PCRE2_INFO_NAMETABLE, &name_table);

    static_assert(PCRE2_CODE_UNIT_WIDTH == 8, "Need to fix name table parsing for non-8bit pcre2");
    for (uint32_t i = 0; i < name_table_count; i++)
        named_capture_groups.insert(std::string((const char*)(name_table + name_table_entry_size * i + 2)));

    return true;
}

bool ShaderRegexPattern::matches(std::string* asm_text)
{
    pcre2_match_data* match_data = pcre2_match_data_create_from_pattern(regex, NULL);
    const int rc = pcre2_match(regex, (PCRE2_SPTR)asm_text->c_str(), asm_text->length(), 0, 0, match_data, NULL);
    if (rc < 0 && rc != PCRE2_ERROR_NOMATCH) log_pcre2_error_nonl(rc, "  WARNING: regex match error");
    pcre2_match_data_free(match_data);
    return rc >= 0;
}

static void replacement_search_and_replace(std::string& str, std::string* search, std::string* replace)
{
    for (size_t pos = str.find(*search); pos != std::string::npos; pos = str.find(*search, pos + 1)) {
        if (pos > 0 && (str[pos - 1] == '$' || str[pos - 1] == '\\')) continue;

        str.replace(pos, search->length(), *replace);
    }
}

static void substitute_temp_regs(std::string& replacement, ShaderRegexTemps* temp_regs, unsigned dcl_temps)
{
    unsigned tmp_reg = dcl_temps;
    std::string search_str;
    std::string repl_str;

    for (auto i = temp_regs->begin(); i != temp_regs->end(); i++, tmp_reg++) {
        repl_str = std::string("r") + std::to_string(tmp_reg);

        search_str = std::string("$") + *i;
        replacement_search_and_replace(replacement, &search_str, &repl_str);

        search_str = std::string("${") + *i + std::string("}");
        replacement_search_and_replace(replacement, &search_str, &repl_str);
    }
}

bool ShaderRegexPattern::patch(std::string* asm_text, ShaderRegexTemps* temp_regs, unsigned dcl_temps)
{
    static_assert(PCRE2_CODE_UNIT_WIDTH == 8, "Need to fix output buffer allocation for non-8bit pcre2");

    std::string replace_copy = replace;
    substitute_temp_regs(replace_copy, temp_regs, dcl_temps);

    const uint32_t options = PCRE2_SUBSTITUTE_EXTENDED;
    pcre2_match_data* match_data = pcre2_match_data_create_from_pattern(regex, NULL);

    PCRE2_SIZE output_size = asm_text->length() + replace_copy.length() + 1024;
    std::vector<PCRE2_UCHAR> buf(output_size);
    int rc = pcre2_substitute(regex, (PCRE2_SPTR)asm_text->c_str(), asm_text->length(), 0,
        options | PCRE2_SUBSTITUTE_OVERFLOW_LENGTH, match_data, NULL, (PCRE2_SPTR)replace_copy.c_str(),
        replace_copy.length(), buf.data(), &output_size);

    if (rc == PCRE2_ERROR_NOMEMORY) {
        buf.assign(output_size, 0);
        rc = pcre2_substitute(regex, (PCRE2_SPTR)asm_text->c_str(), asm_text->length(), 0, options, match_data, NULL,
            (PCRE2_SPTR)replace_copy.c_str(), replace_copy.length(), buf.data(), &output_size);
    }

    bool patched = false;
    if (rc < 0)
        log_pcre2_error_nonl(rc, "  WARNING: regex replace error");
    else if (rc > 0) {
        *asm_text = std::string((const char*)buf.data(), output_size);
        patched = true;
    }

    pcre2_match_data_free(match_data);
    return patched;
}

void ShaderRegexGroup::apply_regex_patterns(std::string* asm_text, bool* match, bool* patch)
{
    unsigned dcl_temps = 0;

    *match = true;
    *patch = false;

    if (!temp_regs.empty()) dcl_temps = get_dcl_temps(asm_text);

    for (auto i = patterns.begin(); i != patterns.end(); i++) {
        ShaderRegexPattern* pattern = &i->second;

        if (pattern->do_replace)
            *match = *patch = pattern->patch(asm_text, &temp_regs, dcl_temps);
        else
            *match = pattern->matches(asm_text);

        if (!*match) {
            *patch = false;
            return;
        }
    }

    if (*patch && !temp_regs.empty()) *patch = update_dcl_temps(asm_text, dcl_temps + temp_regs.size());

    if (!declarations.empty()) *patch = insert_declarations(asm_text, &declarations) || *patch;
}

// PORTED from ShaderRegex.cpp ShaderRegexGroup::link_command_lists_and_filter_index :366-426.
void ShaderRegexGroup::link_command_lists_and_filter_index(UINT64 shader_hash)
{
    ShaderOverride*                         shader_override = NULL;
    std::wstring                            match_section;
    std::wstring                            ini_line;
    CommandList::Commands::reverse_iterator i;

    if (command_list.noop() && post_command_list.noop() && filter_index == FLT_MAX)
        return;

    shader_override = &G->mShaderOverrideMap[shader_hash];

    if (shader_override->command_list.ini_section.empty()) {
        match_section = command_list.ini_section + L".Match";
        shader_override->command_list.ini_section = match_section;
        shader_override->post_command_list.ini_section = match_section;
        shader_override->post_command_list.post = true;
    }

    if (shader_override->filter_index == FLT_MAX)
        shader_override->filter_index = filter_index;

    if (link) {
        for (i = shader_override->command_list.commands.rbegin();
             i != shader_override->command_list.commands.rend(); i++) {
            if (*i == link)
                return;
        }
        shader_override->command_list.commands.push_back(link);
        if (post_link)
            shader_override->post_command_list.commands.push_back(post_link);
        return;
    } else if (post_link) {
        for (i = shader_override->post_command_list.commands.rbegin();
             i != shader_override->post_command_list.commands.rend(); i++) {
            if (*i == post_link)
                return;
        }
        shader_override->post_command_list.commands.push_back(post_link);
        return;
    }

    ini_line = L"[" + command_list.ini_section + L".Match] run = linked command list";

    if (!command_list.noop())
        link = LinkCommandLists(&shader_override->command_list, &command_list, &ini_line);

    if (!post_command_list.noop())
        post_link = LinkCommandLists(&shader_override->post_command_list, &post_command_list, &ini_line);
}

bool ShaderRegexPattern::named_group_overlaps(ShaderRegexTemps& other_set)
{
    ShaderRegexTemps intersection;
    std::set_intersection(named_capture_groups.begin(), named_capture_groups.end(), other_set.begin(),
        other_set.end(), std::inserter(intersection, intersection.begin()));
    return intersection.size() != 0;
}

namespace MigotoPort {

// ---- :381-383: the critical sections worth keeping out of InitD311 -------------------------------
void InitEngineGlobals()
{
    static bool once = false;
    if (once) return;
    once = true;
    InitializeCriticalSection(&G->mCriticalSection);         // their :381
    InitializeCriticalSection(&G->mResourcesLock);           // their :382
    InitializeCriticalSection(&resource_creation_mode_lock); // their :383
}

} // namespace MigotoPort
