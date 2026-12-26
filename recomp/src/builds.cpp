#include "builds.hpp"

#include <cstdio>

#include "dol.hpp"

namespace qilin {

namespace {

constexpr Place fn(std::string_view name, uint32_t address) { return {name, address, true, Found::shape}; }
constexpr Place feature_fn(std::string_view name, uint32_t address) { return {name, address, true, Found::shape, {}, true}; }
constexpr Place start_up(std::string_view name, uint32_t address, bool code) { return {name, address, code, Found::start_up}; }
constexpr Place data(std::string_view name, uint32_t address, std::string_view witness, bool optional = false) {
    return {name, address, false, Found::witness, witness, optional};
}
constexpr Place site(std::string_view name, uint32_t address, std::string_view within) {
    return {name, address, true, Found::site, within, true};
}

// ---- R7PP01, revision 1 (Europe, Australia): supported ----
// Every value is one the runtime and the lifter kept as constants until
// v0.25.9 (punchout/src/build.hpp and the replacement tables), found by
// reading the code (docs/runtime.md, docs/code-analysis.md). The SDK's names
// are the Revolution SDK's; the game has no symbols, so its own places are
// named here for what they do.
constexpr Place kR7pp01Places[] = {
    // __start (the entry point) and what it sets up and calls (sdk_match.hpp's find_boot).
    start_up("__start", 0x80006124u, true),
    start_up("_stack_addr", 0x804292E8u, false),     // __init_registers' r1: the main stack's top
    start_up("_SDA_BASE_", 0x80419260u, false),      // r13
    start_up("_SDA2_BASE_", 0x8041E2C0u, false),     // r2
    start_up("__rom_copy_info", 0x80006420u, false),  // {rom, address, size}, size 0 ends
    start_up("__bss_init_info", 0x800064A4u, false),  // {address, size}, size 0 ends
    start_up("__init_user", 0x8020C674u, true),       // the static constructors (lifted)
    start_up("main", 0x800C6D1Cu, true),
    start_up("exit", 0x8020C6DCu, true),  // destructors, then PPCHalt (lifted)
    fn("DBInit", 0x801E17F8u),
    fn("OSInit", 0x801FF230u),

    // OSArena's globals (small data, r13-relative), from their accessors.
    fn("OSGetMEM1ArenaHi", 0x80200828u),
    fn("OSGetMEM2ArenaHi", 0x80200830u),
    fn("OSGetMEM1ArenaLo", 0x80200840u),
    fn("OSGetMEM2ArenaLo", 0x80200848u),
    data("__OSArenaHi", 0x80415D40u, "OSGetMEM1ArenaHi"),    // r13 - 13600
    data("s_mem2ArenaHi", 0x80415D44u, "OSGetMEM2ArenaHi"),  // r13 - 13596
    data("__OSArenaLo", 0x80413A60u, "OSGetMEM1ArenaLo"),    // r13 - 22528
    data("s_mem2ArenaLo", 0x80413A64u, "OSGetMEM2ArenaLo"),  // r13 - 22524
    // OSThread.c's own data (__OSThreadInit).
    fn("__OSThreadInit", 0x80207D90u),
    data("DefaultThread", 0x803CB098u, "__OSThreadInit"),
    data("_stack_end", 0x804192E4u, "__OSThreadInit"),  // the end of the BSS: the main stack's bottom
    data("__OSErrorTable", 0x803CACF0u, "OSCreateThread"),  // [17]; OSCreateThread reads [16] (the FPU's)

    // revolution/os, base, db (os.cpp)
    fn("OSRegisterVersion", 0x801FFBD8u),
    fn("OSGetConsoleType", 0x801FE904u),
    fn("InitializeUART", 0x801EB3E0u),
    fn("WriteUARTN", 0x801EB428u),
    fn("OSPanic", 0x80201CDCu),
    fn("OSSetErrorHandler", 0x80201E08u),
    fn("PPCSync", 0x801E16C0u),
    fn("PPCHalt", 0x801E16C8u),
    fn("PPCMfhid2", 0x801E1754u),
    fn("PPCMthid2", 0x801E175Cu),
    fn("PPCMfwpar", 0x801E1764u),
    fn("PPCMtwpar", 0x801E1770u),
    fn("OSDisableInterrupts", 0x802052FCu),
    fn("OSEnableInterrupts", 0x80205310u),
    fn("OSRestoreInterrupts", 0x80205324u),
    fn("__OSSetInterruptHandler", 0x80205348u),
    fn("__OSGetInterruptHandler", 0x8020535Cu),
    fn("__OSMaskInterrupts", 0x8020568Cu),
    fn("__OSUnmaskInterrupts", 0x8020570Cu),
    fn("DCEnable", 0x80200DA4u),
    fn("DCInvalidateRange", 0x80200DB8u),
    fn("DCFlushRange", 0x80200DE4u),
    fn("DCStoreRange", 0x80200E14u),
    fn("DCFlushRangeNoSync", 0x80200E44u),  // a dcbf loop
    fn("DCStoreRangeNoSync", 0x80200E70u),  // a dcbst loop
    fn("DCZeroRange", 0x80200E9Cu),
    fn("ICInvalidateRange", 0x80200EC8u),
    fn("ICFlashInvalidate", 0x80200EFCu),
    fn("ICEnable", 0x80200F0Cu),
    fn("LCEnable", 0x80200FECu),
    fn("LCDisable", 0x80201024u),
    fn("LCLoadBlocks", 0x8020104Cu),
    fn("LCStoreBlocks", 0x80201070u),
    fn("LCStoreData", 0x80201094u),
    fn("LCQueueWait", 0x80201134u),
    fn("OSGetPhysicalMem2Size", 0x80205D6Cu),
    fn("OSGetConsoleSimulatedMem1Size", 0x80205D78u),
    fn("OSGetConsoleSimulatedMem2Size", 0x80205D84u),
    fn("OSSetResetCallback", 0x802099E4u),
    fn("OSSetPowerCallback", 0x80209AD0u),
    fn("OSSetCurrentContext", 0x8020161Cu),
    fn("OSClearContext", 0x80201844u),
    fn("OSRegisterShutdownFunction", 0x80206850u),
    fn("OSGetTime", 0x80209370u),
    fn("OSGetTick", 0x80209388u),
    fn("OSTicksToCalendarTime", 0x802095BCu),
    fn("OSShutdownSystem", 0x80206B84u),
    fn("OSRestart", 0x80206CA0u),
    fn("OSReturnToMenu", 0x80206FFCu),
    fn("OSReturnToDataManager", 0x8020703Cu),
    // The C library's console and FILE procedures on the debugger's host
    // (MetroTRK): with no debugger each fails as on a retail console. Named as
    // MSL's procedures: the game has no symbols.
    fn("__TRK_write_console", 0x801C93D8u),
    fn("__read_console", 0x801C9494u),
    fn("__close_console", 0x801C9354u),
    fn("__open_file", 0x801C9070u),  // behind fopen
    fn("__position_file", 0x801C8F10u),
    fn("__close_file", 0x801C8FECu),
    fn("__write_file", 0x801C91ECu),
    fn("__read_file", 0x801C92A0u),

    // threads, mutexes, conditions, message queues, alarms (threads.cpp)
    fn("OSInitThreadQueue", 0x80208014u),
    fn("OSGetCurrentThread", 0x80208024u),
    fn("OSYieldThread", 0x80208590u),
    fn("OSCreateThread", 0x802085CCu),
    fn("OSExitThread", 0x80208838u),  // also a new thread's return address
    fn("OSCancelThread", 0x8020891Cu),
    fn("OSJoinThread", 0x80208AFCu),
    fn("OSResumeThread", 0x80208C3Cu),
    fn("OSSuspendThread", 0x80208ED4u),
    fn("OSSleepThread", 0x80209068u),
    fn("OSWakeupThread", 0x80209154u),
    fn("OSSleepTicks", 0x802092C8u),
    fn("OSInitMutex", 0x802064A4u),
    fn("OSLockMutex", 0x802064DCu),
    fn("OSUnlockMutex", 0x802065B8u),
    fn("OSInitCond", 0x802066ECu),
    fn("OSWaitCond", 0x802066F0u),
    fn("OSSignalCond", 0x802067CCu),
    fn("OSInitMessageQueue", 0x80205A98u),
    fn("OSSendMessage", 0x80205AF8u),
    fn("OSReceiveMessage", 0x80205BC0u),
    fn("OSJamMessage", 0x80205C9Cu),
    fn("OSCreateAlarm", 0x801FFCE4u),
    fn("OSSetAlarm", 0x801FFF44u),
    fn("OSSetPeriodicAlarm", 0x801FFFB4u),
    fn("OSCancelAlarm", 0x80200038u),
    fn("OSSetAlarmUserData", 0x80200458u),
    fn("OSGetAlarmUserData", 0x80200460u),

    // revolution/dvd (dvd.cpp)
    fn("DVDConvertPathToEntrynum", 0x801E2470u),
    fn("DVDFastOpen", 0x801E2778u),
    fn("DVDClose", 0x801E27E0u),
    fn("DVDReadAsyncPrio", 0x801E2804u),
    fn("DVDReadPrio", 0x801E28ECu),
    fn("DVDInit", 0x801E2AD4u),
    fn("DVDGetCommandBlockStatus", 0x801E6B40u),
    fn("DVDGetDriveStatus", 0x801E6C08u),
    fn("DVDSetAutoInvalidation", 0x801E6CA4u),

    // revolution/vi (vi.cpp)
    fn("VISetPreRetraceCallback", 0x80211C78u),
    fn("VISetPostRetraceCallback", 0x80211CBCu),
    fn("VIInit", 0x80212028u),
    fn("VIWaitForRetrace", 0x80212570u),
    fn("VIConfigure", 0x80212AF0u),
    fn("VIFlush", 0x80213528u),
    fn("VISetNextFrameBuffer", 0x8021363Cu),
    fn("VISetBlack", 0x802136A8u),
    fn("VIGetRetraceCount", 0x80213720u),
    fn("VIGetTvFormat", 0x802137B8u),
    fn("VIGetDTVStatus", 0x80213818u),
    fn("VIResetDimmingCount", 0x80213B8Cu),
    fn("VIEnableDimming", 0x80215604u),

    // revolution/sc (sc.cpp)
    fn("SCInit", 0x80258968u),
    fn("SCCheckStatus", 0x80258A08u),
    fn("SCGetAspectRatio", 0x8025A2CCu),
    fn("SCGetEuRgb60Mode", 0x8025A394u),
    fn("SCGetLanguage", 0x8025A3F4u),
    fn("SCGetProgressiveMode", 0x8025A460u),
    fn("SCGetSoundMode", 0x8025A508u),
    fn("SCGetProductArea", 0x8025A8BCu),

    // revolution/wpad (wpad.cpp)
    fn("WPADInit", 0x802188D4u),
    fn("WPADStartSimpleSync", 0x80218944u),  // one-instruction branches into WUD, the Bluetooth device layer
    fn("WPADStopSimpleSync", 0x80218948u),
    fn("WPADSetSimpleSyncCallback", 0x8021894Cu),
    fn("WPADRegisterAllocator", 0x80218950u),
    fn("WPADGetStatus", 0x80218954u),
    fn("WPADGetRadioSensitivity", 0x80218958u),
    fn("WPADGetSensorBarPosition", 0x8021899Cu),
    fn("WPADGetAccGravityUnit", 0x80219A94u),
    fn("WPADDisconnect", 0x80219B90u),
    fn("WPADProbe", 0x80219C50u),
    fn("WPADSetSamplingCallback", 0x80219CDCu),
    fn("WPADSetConnectCallback", 0x80219D64u),
    fn("WPADSetExtensionCallback", 0x80219DECu),
    fn("WPADGetDataFormat", 0x80219E48u),
    fn("WPADSetDataFormat", 0x80219E8Cu),
    fn("WPADGetInfoAsync", 0x80219F98u),
    fn("WPADControlMotor", 0x8021A1B8u),
    fn("WPADEnableMotor", 0x8021A284u),
    fn("WPADIsMotorEnabled", 0x8021A2B8u),
    fn("WPADSaveConfig", 0x8021A4D4u),
    fn("WPADRead", 0x8021A580u),
    fn("WPADIsSpeakerEnabled", 0x8021A9D8u),
    fn("WPADControlSpeaker", 0x8021AA1Cu),
    fn("WPADGetSpeakerVolume", 0x8021C038u),
    fn("WPADSetSpeakerVolume", 0x8021C06Cu),
    fn("WPADCanSendStreamData", 0x8021C1F4u),
    fn("WPADSendStreamData", 0x8021C278u),
    fn("WPADGetDpdSensitivity", 0x8021C488u),
    fn("WPADIsDpdEnabled", 0x8021C4BCu),
    fn("WPADGetDpdFormat", 0x8021C500u),
    fn("WPADControlDpd", 0x8021C590u),
    fn("WPADControlBLC", 0x8021D610u),  // the Balance Board's
    fn("WPADWriteExtReg", 0x8021D824u),
    fn("WPADReadExtReg", 0x8021D8BCu),
    fn("WPADIsUsedCallbackByKPAD", 0x8021E138u),
    // The remote speaker's encoder (WENC, lifted): --check-speaker runs it.
    feature_fn("WENCGetEncodeData", 0x802166B4u),

    // revolution/nand (nand.cpp)
    fn("NANDCreate", 0x8025AAECu),
    fn("NANDPrivateCreateAsync", 0x8025ABD4u),
    fn("NANDCreateAsync", 0x8025AC4Cu),
    fn("NANDDelete", 0x8025ACC4u),
    fn("NANDDeleteAsync", 0x8025AE0Cu),
    fn("NANDRead", 0x8025AFA4u),
    fn("NANDReadAsync", 0x8025B00Cu),
    fn("NANDWrite", 0x8025B084u),
    fn("NANDWriteAsync", 0x8025B0ECu),
    fn("NANDSeek", 0x8025B164u),
    fn("NANDSeekAsync", 0x8025B204u),
    fn("NANDMove", 0x8025B600u),
    fn("NANDGetLength", 0x8025B664u),
    fn("NANDGetLengthAsync", 0x8025B760u),
    fn("NANDSetUserData", 0x8025BBE4u),
    fn("NANDGetUserData", 0x8025BBECu),
    fn("NANDOpen", 0x8025BD08u),
    fn("NANDPrivateOpen", 0x8025BD94u),
    fn("NANDOpenAsync", 0x8025BE20u),
    fn("NANDClose", 0x8025BF88u),
    fn("NANDCloseAsync", 0x8025BFF4u),
    fn("NANDPrivateSafeOpenAsync", 0x8025C07Cu),
    fn("NANDSafeCloseAsync", 0x8025C698u),
    fn("NANDInit", 0x8025D104u),
    fn("NANDChangeDir", 0x8025D59Cu),
    fn("NANDChangeDirAsync", 0x8025D5E0u),
    fn("NANDGetCurrentDir", 0x8025D6A4u),
    fn("NANDGetHomeDir", 0x8025D720u),
    fn("NANDGetType", 0x8025DA84u),
    fn("NANDCheck", 0x8025DD08u),
    fn("NANDCheckAsync", 0x8025DE10u),

    // revolution/gx: the position-matrix loader (mtxtag.cpp), and the calls
    // to it that pictures between frames tag (Next Level Games' renderer,
    // read from its code): an item of a model, a skinned model's bones, one
    // matrix in every slot. Without them, pictures between frames are off.
    fn("GXLoadPosMtxImm", 0x801F5AF4u),
    feature_fn("nlg_draw_model_item", 0x801C0090u),
    feature_fn("nlg_load_bone_matrices", 0x801BEC9Cu),
    feature_fn("nlg_load_matrix_everywhere", 0x801BEC24u),
    site("nlg_draw_model_item+GXLoadPosMtxImm", 0x801C0218u, "nlg_draw_model_item"),
    site("nlg_load_bone_matrices+GXLoadPosMtxImm", 0x801BED04u, "nlg_load_bone_matrices"),
    site("nlg_load_matrix_everywhere+GXLoadPosMtxImm", 0x801BEC68u, "nlg_load_matrix_everywhere"),
    // The renderer's current view: a 4x4, rows as vectors, that the camera writes.
    data("nlg_current_view", 0x803AAC50u, "nlg_draw_model_item", true),

    // The C library's memory routines the lifter gives a native fast path (kR7pp01Memory).
    feature_fn("memcpy", 0x80005FB4u),
    feature_fn("__fill_mem", 0x80006004u),
    feature_fn("memcmp", 0x801CEA8Cu),
    feature_fn("strncmp", 0x801D2BDCu),
    feature_fn("strlen", 0x801DAF34u),
    // ... and the SDK's matrix routines.
    feature_fn("PSMTXCopy", 0x801FD80Cu),
    feature_fn("PSMTXTransApply", 0x801FDC2Cu),
    feature_fn("PSMTXScaleApply", 0x801FDCA0u),
    feature_fn("PSMTXMultVec", 0x801FDE6Cu),
    feature_fn("PSMTXConcat", 0x801FD840u),
    // The game's two skinning loops, native too (the second adds an offset to each position).
    feature_fn("nlg_skin", 0x801C21A0u),
    feature_fn("nlg_skin_offset", 0x801C264Cu),
};

constexpr MemoryRoutine kR7pp01Memory[] = {
    {"memcpy", 0x50, "2ae30d938e412adf2364d7d2c9768f1b36c4b0bcefaf934345ec62b428b2a046", "try_native_memcpy_2007"},
    {"__fill_mem", 0xB4, "5c05dd3ef66ec373c547f7d833fbd49a94758ee85bb65eea3509074be3e9c792", "try_native_fill_mem"},
    {"strlen", 0x1C, "f58f7c8d679971405aab2dad8962c759a9df2175d01e58db592f9ae361e706db", "try_native_strlen"},
    {"memcmp", 0x4C, "ab681fe16038d8d49dd2cb6d793333d30bdf07835454dd43af45f03296fe3bcd", "try_native_memcmp"},
    {"strncmp", 0x40, "24e8c9534c8f394b64dc4a77d2b554b37dffe12239c2edb866851283eac57039", "try_native_strncmp"},
    {"PSMTXCopy", 0x34, "16a1071dcfbc5fc2775a7b929ee6903ac5ab4d946af9119d57f5c8b823f41df1", "try_native_mtx_copy"},
    {"PSMTXTransApply", 0x4C, "282352ff267e0d5e83043d89188bc46363fe127380a6eb5414487ff0da6072f7", "try_native_mtx_trans_apply"},
    {"PSMTXScaleApply", 0x58, "a80e661ad837f24fd73ee2aed9890c8bd1d5b8c8236c53c33d4a636a0065c453", "try_native_mtx_scale_apply"},
    {"PSMTXMultVec", 0x54, "0e86b49668bd9172bfd1256aa2842a4326032efab48cb6b8df58523a63992e78", "try_native_mtx_mult_vec"},
    {"PSMTXConcat", 0xCC, "5ce130646d72beaa5746684465a8221d940bede57cbaf22ab9c2d0da3bd63875", "try_native_mtx_concat<0x80413A20u>"},  // (its (0, 1))
    {"nlg_skin", 0x128, "21e1da820daf211c3a2fd176b3e1f531ea956f8312633422591b3555b014bc46", "try_native_skin"},
    {"nlg_skin_offset", 0x144, "789828972f354f73a17d60c1a8de2051587a27f21f3bc009f28970f19bc3b71e", "try_native_skin_offset"},
};

// SC language codes, one bit each.
constexpr uint16_t lang(unsigned code) { return static_cast<uint16_t>(1u << code); }

constexpr Build kBuilds[] = {
    {"R7PP01", 1, "Punch-Out!! (Europe, Australia)", "6ae3388ff644758f030bb28de28f898885dc7c2da76bff082faae9eb60e66137", "",
     "recomp/src/builds.cpp (R7PP01 revision 1)", kR7pp01Places, kR7pp01Memory, "data/R7PP01/plan.tsv",
     // English, German, French, Spanish, Italian (the disc's: no Dutch)
     lang(1) | lang(2) | lang(3) | lang(4) | lang(5), 1},
};

constexpr Region kRegions[] = {
    {Area::japan, "Japan", 0, false, false, lang(0), 0},
    {Area::usa, "North America", 1, false, false, lang(1) | lang(3) | lang(4), 1},  // English, French, Spanish
    {Area::europe, "Europe", 2, true, true, lang(1) | lang(2) | lang(3) | lang(4) | lang(5) | lang(6), 1},
    {Area::korea, "Korea", 7, false, false, lang(9), 9},
};

std::string hex_title(std::string_view four) {
    std::string out;
    char b[3];
    for (const char c : four.substr(0, 4)) {
        std::snprintf(b, sizeof b, "%02x", static_cast<unsigned>(static_cast<unsigned char>(c)));
        out += b;
    }
    return out;
}

}  // namespace

const Region& region_of(std::string_view disc_id) {
    switch (disc_id.size() >= 4 ? disc_id[3] : 'E') {
    case 'J': return kRegions[0];
    case 'K': return kRegions[3];
    // Europe's and Australia's discs (P), and Europe's by language (D German, F French, S Spanish,
    // I Italian, H Dutch, X/Y/Z other mixes, U Australia).
    case 'P': case 'D': case 'F': case 'S': case 'I': case 'H': case 'X': case 'Y': case 'Z': case 'U': return kRegions[2];
    default: return kRegions[1];
    }
}

const Place* Build::place(std::string_view name) const {
    for (const Place& p : places)
        if (p.name == name) return &p;
    return nullptr;
}

uint32_t Build::address(std::string_view name) const {
    const Place* p = place(name);
    return p ? p->address : 0;
}

std::span<const Build> builds() { return kBuilds; }

const Build* build_for(std::string_view sha256_hex, std::string_view sha1_hex) {
    if (!sha256_hex.empty())
        for (const Build& b : kBuilds)
            if (b.sha256 == sha256_hex) return &b;
    if (!sha1_hex.empty())
        for (const Build& b : kBuilds)
            if (b.sha256.empty() && b.sha1 == sha1_hex) return &b;
    return nullptr;
}

const Build* game_of(std::string_view disc_id) {
    if (disc_id.size() < 3) return nullptr;
    for (const Build& b : kBuilds)
        if (b.checked() && family(b.disc_id) == family(disc_id)) return &b;
    return nullptr;
}

std::string shared_title_folder(std::string_view disc_id) {
    const Build* game = game_of(disc_id);
    return "/title/00010000/" + hex_title(game ? game->disc_id : disc_id);
}

std::string home_folder(std::string_view disc_id) { return "/title/00010000/" + hex_title(disc_id) + "/data"; }

namespace {

void hex(std::string& out, uint32_t v) {
    char s[16];
    std::snprintf(s, sizeof s, "%08X", static_cast<unsigned>(v));
    out += s;
}

uint32_t branch_target(uint32_t at, uint32_t word) {
    uint32_t li = word & 0x03FFFFFCu;
    if (li & 0x02000000u) li |= 0xFC000000u;
    return at + li;
}

// Whether the code from `start` to the next function refers to `target`: the
// values its lis/addi/ori chains build, and the addresses its loads and
// stores reach from them or from r13 and r2. A register is known only from a
// lis or an addi/ori of a known one until something else writes it or a
// call returns; branches don't reset it (enough for a witness). (Mario Kart:
// Double Dash!!'s builds.cpp.)
bool refers_to(const Dol& dol, uint32_t start, uint32_t target, uint32_t r13, uint32_t r2,
               const std::function<bool(uint32_t)>& is_function) {
    uint32_t value[32] = {};
    bool known[32] = {};
    const auto s16 = [](uint32_t imm) { return static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(imm))); };
    for (uint32_t a = start; a - start < 0x4000 && dol.mapped(a, 4); a += 4) {
        if (a != start && is_function(a)) break;
        const uint32_t w = dol.u32(a), op = w >> 26, d = w >> 21 & 31, ra = w >> 16 & 31, imm = w & 0xFFFFu;
        auto base = [&](uint32_t r, uint32_t& out) {
            if (r == 13 && !known[13]) return out = r13, true;
            if (r == 2 && !known[2]) return out = r2, true;
            if (known[r]) return out = value[r], true;
            return false;
        };
        uint32_t b = 0;
        if (op == 15) {  // addis: lis when rA is 0
            if (ra == 0) value[d] = imm << 16, known[d] = true;
            else if (base(ra, b)) value[d] = b + (imm << 16), known[d] = true;
            else known[d] = false;
            continue;
        }
        if (op == 14) {  // addi (li when rA is 0)
            if (ra != 0 && base(ra, b)) {
                value[d] = b + s16(imm), known[d] = true;
                if (value[d] == target) return true;
            } else known[d] = false;
            continue;
        }
        if (op == 24) {  // ori rA, rS, imm (the destination is rA)
            if (known[d]) {
                value[ra] = value[d] | imm, known[ra] = true;
                if (value[ra] == target) return true;
            } else known[ra] = false;
            continue;
        }
        if (op >= 32 && op <= 55) {  // D-form loads and stores (lmw/stmw included)
            if (base(ra, b) && b + s16(imm) == target) return true;
            const bool store = op == 36 || op == 37 || op == 38 || op == 39 || op == 44 || op == 45 || op == 47 ||
                               (op >= 52 && op <= 55);
            if (!store && op < 48) known[d] = false;  // an integer load writes rD (lmw: from rD up)
            if (op == 46)
                for (uint32_t r = d; r < 32; ++r) known[r] = false;
            continue;
        }
        if (op == 18 && (w & 1u)) {  // bl: the callee may change the volatile registers
            for (uint32_t r = 0; r <= 12; ++r) known[r] = false;
            continue;
        }
        if (op == 31 || op == 21 || op == 20 || op == 23 || op == 28 || op == 29 || op == 7 || op == 8 || op == 12 ||
            op == 13) {
            // Most of these write rD (X-form) or rA (rlwinm, andi., mulli, addic ...): forget both.
            known[d] = false;
            known[ra] = false;
        }
    }
    return false;
}

}  // namespace

std::string verify_build(const Build& build, const Dol& dol, const std::function<bool(uint32_t)>& is_function) {
    std::string problems;
    auto line = [&](const std::string& s) { problems += s + "\n"; };
    const uint32_t r13 = build.address("_SDA_BASE_"), r2 = build.address("_SDA2_BASE_");
    constexpr uint32_t kStartSpan = 0x200;

    const uint32_t start = build.address("__start");
    if (!start || start != dol.entry || !dol.mapped(start, kStartSpan)) {
        line("__start is missing, isn't main.dol's entry point, or is outside main.dol");
    } else {
        // __init_registers (__start's first call): lis rD,hi then ori rD,rD,lo for r1, r2 and r13.
        const uint32_t first = dol.u32(start);
        const uint32_t init = (first >> 26) == 18 && (first & 3u) == 1 ? branch_target(start, first) : 0;
        if (init && dol.mapped(init, 0x100)) {
            uint32_t found[32] = {};
            bool seen[32] = {};
            for (uint32_t a = init; a + 8 <= init + 0x100; a += 4) {
                const uint32_t lis = dol.u32(a), ori = dol.u32(a + 4), d = lis >> 21 & 31;
                if (lis == 0x4E800020u) break;  // blr
                const bool is_lis = (lis >> 26) == 15 && (lis >> 16 & 31) == 0;
                const bool is_ori = (ori >> 26) == 24 && (ori >> 21 & 31) == d && (ori >> 16 & 31) == d;
                if (!is_lis || !is_ori || seen[d] || (d != 1 && d != 2 && d != 13)) continue;
                seen[d] = true;
                found[d] = (lis & 0xFFFFu) << 16 | (ori & 0xFFFFu);
            }
            const struct {
                unsigned reg;
                const char* place;
            } registers[] = {{1, "_stack_addr"}, {2, "_SDA2_BASE_"}, {13, "_SDA_BASE_"}};
            for (const auto& r : registers) {
                std::string s = "__init_registers: r" + std::to_string(r.reg) + " ";
                if (!seen[r.reg]) line(s + "is set by no lis/ori pair");
                else if (found[r.reg] != build.address(r.place)) {
                    s += "is ";
                    hex(s, found[r.reg]);
                    s += std::string(", the description's ") + r.place + " ";
                    hex(s, build.address(r.place));
                    line(s);
                }
            }
        } else {
            line("__start doesn't begin with a call to __init_registers");
        }
        // __start's calls (a bl each, but exit's: __start ends with a b to it).
        for (const char* callee : {"DBInit", "OSInit", "__init_user", "main", "exit"}) {
            const uint32_t to = build.address(callee);
            bool called = false;
            for (uint32_t a = start; a < start + kStartSpan && !called; a += 4) {
                const uint32_t w = dol.u32(a);
                if ((w >> 26) != 18 || (w & 2u) != 0) continue;  // bl, or b (exit is its tail call)
                called = branch_target(a, w) == to;
            }
            if (!called) {
                std::string s = std::string("__start: no bl to ") + callee + " (";
                hex(s, to);
                line(s + ")");
            }
        }
    }

    for (const Place& p : build.places) {
        if (p.found == Found::start_up && !p.code) continue;  // (the registers' and tables', checked above or by find_boot)
        if (p.found == Found::site) {
            const Place* in = build.place(p.witness);
            const uint32_t before = p.address - 4;
            const bool call = dol.mapped(before, 4) && (dol.u32(before) >> 26) == 18 && (dol.u32(before) & 3u) == 1;
            if (!in || !in->code || p.address <= in->address || !call) {
                std::string s = std::string(p.name) + " (";
                hex(s, p.address);
                line(s + ") isn't just after a call inside " + std::string(p.witness));
            }
            continue;
        }
        if (p.code) {
            if (!dol.mapped(p.address, 4) || !is_function(p.address)) {
                std::string s = std::string(p.name) + " (";
                hex(s, p.address);
                line(s + ") is not the start of a function");
            }
            continue;
        }
        if (p.witness.empty()) continue;
        const Place* w = build.place(p.witness);
        if (!w || !w->code) {
            line(std::string(p.name) + ": its witness " + std::string(p.witness) + " is no function of the description");
            continue;
        }
        if (!refers_to(dol, w->address, p.address, r13, r2, is_function)) {
            std::string s = std::string(p.name) + " (";
            hex(s, p.address);
            line(s + ") isn't referred to by " + std::string(p.witness) + "'s code");
        }
    }
    return problems;
}

}  // namespace qilin
