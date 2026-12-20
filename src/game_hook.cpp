#include "game_hook.h"
#include "logger.h"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

namespace cordsfm {
namespace {

// Verified PC / Xbox build 1.0.2.1 RVAs (from VISE / GTA-6-Custom-Radio-Station)
constexpr uintptr_t kAnchorRva     = 0x496AAF;
constexpr uintptr_t kRadioPtrRva   = 0x0AB5CDF8; // audRadioAudioEntity*
constexpr uintptr_t kDictLookupRva = 0x4FFE10;   // DictLookup(u32 dict, u32 hash) -> textObj*

constexpr uint8_t kAnchorBytes[] = {
    0x80, 0x3D, 0, 0, 0, 0, 0x01, 0x75, 0x27, 0x48, 0x8D,
    0x0D, 0,    0, 0, 0, 0xBA, 0x90, 0xBD, 0x91, 0x17
};
constexpr char kAnchorMask[] = "xx????xxxxxx????xxxxx";

constexpr uint8_t kDictPrologue[14] = {
    0x56, 0x48, 0x83, 0xEC, 0x20, 0x89, 0xC8, 0xF7, 0xD0, 0xA9, 0xFF, 0xFF, 0x3F, 0x00
};

// audRadioAudioEntity offsets (PC 1.0.2.1)
constexpr uint32_t O_TAB     = 0x008;
constexpr uint32_t O_TAB_CNT = 0x010;
constexpr uint32_t O_LIST    = 0x040;
constexpr uint32_t O_COUNT   = 0x840;
constexpr uint32_t O_WHEEL   = 0x964;
constexpr uint32_t O_CHANGE   = 0x978;
constexpr uint32_t O_CUR      = 0xF60;
constexpr uint32_t O_RADIO_ON = 0x1000; // PS5 +0x1008 shifted by -8 on PC 1.0.2.1

constexpr uint32_t ST_SIZE   = 0x668;
constexpr uint32_t ST_ASSET  = 0x360;
constexpr uint32_t ST_GENRE  = 0x380;
constexpr uint32_t AS_OFF    = 0x700;
constexpr uint32_t AS_MAX    = 0x400;

constexpr uint32_t kIconDonorHash = 0x914C61B6u;
constexpr uint32_t kTemplateLabel = 0xFD094486u; // Thrillbilly Mud Club (hidden station)

uint32_t Joaat(const char* s) {
    uint32_t h = 0;
    for (; s && *s; ++s) {
        unsigned char c = static_cast<unsigned char>(*s);
        if (c >= 'A' && c <= 'Z') c = static_cast<unsigned char>(c - 'A' + 'a');
        h += c;
        h += h << 10;
        h ^= h >> 6;
    }
    h += h << 3;
    h ^= h >> 11;
    h += h << 15;
    return h;
}

bool SafeRead(uintptr_t addr, void* out, size_t n) {
    if (addr < 0x10000) return false;
    __try {
        std::memcpy(out, reinterpret_cast<const void*>(addr), n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool SafeWrite(uintptr_t addr, const void* in, size_t n) {
    if (addr < 0x10000) return false;
    __try {
        std::memcpy(reinterpret_cast<void*>(addr), in, n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

uint64_t ReadU64(uintptr_t addr) { uint64_t v = 0; SafeRead(addr, &v, 8); return v; }
uint32_t ReadU32(uintptr_t addr) { uint32_t v = 0; SafeRead(addr, &v, 4); return v; }
uint8_t  ReadU8(uintptr_t addr)  { uint8_t  v = 0; SafeRead(addr, &v, 1); return v; }

bool MatchAnchor(const uint8_t* p) {
    for (size_t i = 0; i < sizeof(kAnchorBytes); ++i) {
        if (i == 7 && (p[i] == 0x75 || p[i] == 0xEB)) continue; // jne or jmp (no-vignette)
        if (kAnchorMask[i] == 'x' && p[i] != kAnchorBytes[i]) return false;
    }
    return true;
}

uint8_t* g_gameBase = nullptr;

uint8_t* FindGameBase() {
    if (g_gameBase) return g_gameBase;

    // Fast path: check main executable module first.
    uint8_t* mainMod = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr));
    if (mainMod) {
        uint8_t buf[sizeof(kAnchorBytes)]{};
        if (SafeRead(reinterpret_cast<uintptr_t>(mainMod) + kAnchorRva, buf, sizeof(buf)) &&
            MatchAnchor(buf)) {
            g_gameBase = mainMod;
            return g_gameBase;
        }
    }

    // Fallback: scan executable memory regions (for VODKA mapped game image).
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&FindGameBase), &self);
    uintptr_t selfBase = reinterpret_cast<uintptr_t>(self);

    MEMORY_BASIC_INFORMATION mbi{};
    uintptr_t addr = 0x10000;
    while (addr < 0x7FFFFFFF0000ull && VirtualQuery(reinterpret_cast<LPCVOID>(addr), &mbi, sizeof(mbi))) {
        uintptr_t base = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
        size_t size = mbi.RegionSize;
        bool exec = (mbi.State == MEM_COMMIT) &&
                    (mbi.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ |
                                    PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) &&
                    !(mbi.Protect & PAGE_GUARD);

        if (exec && base != selfBase && size >= sizeof(kAnchorBytes) && base >= kAnchorRva) {
            const uint8_t* p = reinterpret_cast<const uint8_t*>(base);
            size_t limit = size - sizeof(kAnchorBytes);
            __try {
                for (size_t i = 0; i <= limit; ++i) {
                    if (p[i] == kAnchorBytes[0] && MatchAnchor(p + i)) {
                        g_gameBase = const_cast<uint8_t*>(p + i) - kAnchorRva;
                        return g_gameBase;
                    }
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) {
            }
        }
        addr = base + size;
    }
    return nullptr;
}

// -----------------------------------------------------------------------------
// Text hook (chains cleanly even if GTA-6-Custom-Radio-Station already hooked!)
// -----------------------------------------------------------------------------
using DictLookupFn = void*(__fastcall*)(uint32_t dict, uint32_t hash);
DictLookupFn g_origDictLookup = nullptr;
uint8_t* g_textMem = nullptr;
std::atomic<void*> g_templateTextObj{nullptr};
std::atomic<void*> g_fakeTextObj{nullptr};
bool g_fakeReady = false;
std::atomic<bool> g_buildingText{false};
uint32_t g_cordsLabelHash = 0;
std::string g_cordsDisplayName = "cordsFM";
int g_textKind = 0; // 1 = UTF-8, 2 = UTF-16
int g_textActiveBuf = 0;
bool g_textHookInstalled = false;

int DetectTextKind(uint64_t strPtr) {
    if (strPtr < 0x10000 || strPtr > 0x7FFFFFFFFFFFull) return 0;
    uint8_t b[32]{};
    if (!SafeRead(static_cast<uintptr_t>(strPtr), b, sizeof(b))) return 0;
    if (b[0] >= 0x20 && b[1] == 0 && b[2] >= 0x20 && b[3] == 0) return 2; // UTF-16LE
    if (b[0] >= 0x20 && b[0] < 0x7F) return 1; // UTF-8
    return 0;
}

bool IsValidTextObject(void* candidate, uint64_t outObj[2], int& outKind) {
    if (!candidate) return false;
    if (!SafeRead(reinterpret_cast<uintptr_t>(candidate), outObj, sizeof(uint64_t) * 2)) return false;
    if (g_gameBase) {
        uintptr_t base = reinterpret_cast<uintptr_t>(g_gameBase);
        if (outObj[0] < base || outObj[0] >= base + 0x10000000ull) return false;
    }
    int kind = DetectTextKind(outObj[1]);
    if (!kind) return false;
    outKind = kind;
    return true;
}

void BuildFakeTextObject(void* candidate = nullptr) {
    if (g_fakeTextObj.load(std::memory_order_acquire) || !g_textMem) return;
    if (g_buildingText.exchange(true)) return;

    void* tpl = candidate ? candidate : g_templateTextObj.load(std::memory_order_acquire);
    uint64_t obj[2]{};
    int kind = 0;
    if (!IsValidTextObject(tpl, obj, kind)) {
        g_buildingText.store(false);
        return;
    }

    g_textKind = kind;
    uint8_t* strBuf = g_textMem + 0x400;
    std::memset(strBuf, 0, 0x400);
    if (g_textKind == 1) {
        size_t n = g_cordsDisplayName.size();
        if (n > 0x3FE) n = 0x3FE;
        std::memcpy(strBuf, g_cordsDisplayName.data(), n);
    } else {
        MultiByteToWideChar(CP_UTF8, 0, g_cordsDisplayName.c_str(), -1,
                            reinterpret_cast<wchar_t*>(strBuf), 0x1FE);
    }

    uint64_t fake[2] = {obj[0], reinterpret_cast<uint64_t>(strBuf)};
    std::memcpy(g_textMem, fake, sizeof(fake));
    g_fakeTextObj.store(g_textMem, std::memory_order_release);
    g_fakeReady = true;
    LogInfo("Wheel text hook ready: label=" + std::to_string(g_cordsLabelHash) +
            " name=\"" + g_cordsDisplayName + "\" kind=" + std::to_string(g_textKind));
    g_buildingText.store(false);
}

void* __fastcall DictLookupDetour(uint32_t dict, uint32_t hash) {
    if (hash == g_cordsLabelHash) {
        void* f = g_fakeTextObj.load(std::memory_order_acquire);
        if (f) return f;
        BuildFakeTextObject();
        f = g_fakeTextObj.load(std::memory_order_acquire);
        if (f) return f;
    }

    if (g_fakeReady) {
        return g_origDictLookup(dict, hash);
    }

    void* r = g_origDictLookup ? g_origDictLookup(dict, hash) : nullptr;
    if (r && !g_fakeReady) {
        if (hash == kTemplateLabel || !g_templateTextObj.load(std::memory_order_relaxed)) {
            uint64_t tmp[2]{};
            int kind = 0;
            if (IsValidTextObject(r, tmp, kind)) {
                g_templateTextObj.store(r, std::memory_order_release);
                BuildFakeTextObject(r);
            }
        }
    }
    return r;
}

bool InstallTextHook(uint32_t labelHash, const std::string& displayName) {
    if (g_textHookInstalled) return true;
    uint8_t* base = FindGameBase();
    if (!base) return false;

    g_cordsLabelHash = labelHash;
    g_cordsDisplayName = displayName;

    uint8_t* target = base + kDictLookupRva;
    uint8_t cur[14]{};
    if (!SafeRead(reinterpret_cast<uintptr_t>(target), cur, sizeof(cur))) {
        LogWarn("Text hook: DictLookup address unreadable.");
        return false;
    }

    g_textMem = static_cast<uint8_t*>(
        VirtualAlloc(nullptr, 0x2000, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!g_textMem) {
        LogWarn("Text hook: VirtualAlloc failed.");
        return false;
    }
    std::memset(g_textMem, 0, 0x2000);

    bool isOrigPrologue = (std::memcmp(cur, kDictPrologue, sizeof(kDictPrologue)) == 0);
    bool isAbsJmp = (cur[0] == 0xFF && cur[1] == 0x25 &&
                     cur[2] == 0x00 && cur[3] == 0x00 && cur[4] == 0x00 && cur[5] == 0x00);

    if (isOrigPrologue) {
        // Build trampoline: 14 stolen bytes + FF 25 00 00 00 00 <target+14>
        uint8_t* tramp = g_textMem + 0x1000;
        std::memcpy(tramp, cur, 14);
        tramp[14] = 0xFF; tramp[15] = 0x25;
        uint32_t z = 0; std::memcpy(tramp + 16, &z, 4);
        uint64_t retAddr = reinterpret_cast<uint64_t>(target + 14);
        std::memcpy(tramp + 20, &retAddr, 8);
        g_origDictLookup = reinterpret_cast<DictLookupFn>(tramp);
    } else if (isAbsJmp) {
        // Chain directly into existing hook (e.g. GTA-6-Custom-Radio-Station).
        uint64_t prevDest = 0;
        std::memcpy(&prevDest, cur + 6, 8);
        g_origDictLookup = reinterpret_cast<DictLookupFn>(prevDest);
        LogInfo("Text hook: chaining cleanly with existing DictLookup hook (Custom Radio compatible).");
    } else {
        LogWarn("Text hook: unrecognized prologue at DictLookup; station will use template label.");
        return false;
    }

    DWORD oldProt = 0;
    if (!VirtualProtect(target, 14, PAGE_EXECUTE_READWRITE, &oldProt)) {
        LogWarn("Text hook: VirtualProtect failed.");
        return false;
    }

    uint8_t patch[14]{};
    patch[0] = 0xFF; patch[1] = 0x25;
    uint64_t detourAddr = reinterpret_cast<uint64_t>(&DictLookupDetour);
    std::memcpy(patch + 6, &detourAddr, 8);
    std::memcpy(target, patch, sizeof(patch));
    VirtualProtect(target, 14, oldProt, &oldProt);
    FlushInstructionCache(GetCurrentProcess(), target, 14);

    g_textHookInstalled = true;
    LogInfo("Text hook installed for cordsFM.");
    return true;
}

// -----------------------------------------------------------------------------
// Radio wheel station injector (adds cordsFM as its own station on the wheel)
// -----------------------------------------------------------------------------
uintptr_t g_radioObj = 0;
uint8_t*  g_clone = nullptr;
uint8_t*  g_uiTabCopy = nullptr;
bool      g_cloneBuilt = false;

uint32_t GetStationHash(uintptr_t s) {
    uint64_t a = ReadU64(s + ST_ASSET);
    return a ? ReadU32(static_cast<uintptr_t>(a) + 8) : 0;
}

bool AppendUiEntry(uint32_t stationHash, uint32_t labelHash, int iconSlot, uint32_t wheelCount) {
    uintptr_t tab = static_cast<uintptr_t>(ReadU64(g_radioObj + O_TAB));
    uint16_t cnt = 0, cap = 0;
    SafeRead(g_radioObj + O_TAB_CNT, &cnt, 2);
    SafeRead(g_radioObj + O_TAB_CNT + 2, &cap, 2);
    if (!tab || !cnt || cnt > 200) {
        LogWarn("Wheel UI table invalid.");
        return false;
    }

    uint32_t want = kIconDonorHash;
    if (iconSlot > 0 && static_cast<uint32_t>(iconSlot) < wheelCount) {
        want = GetStationHash(static_cast<uintptr_t>(ReadU64(g_radioObj + O_LIST + 8ull * (iconSlot - 1))));
    }

    auto findLogo = [&](uint32_t hash) -> uint64_t {
        for (uint16_t i = 0; i < cnt; ++i) {
            if (ReadU32(tab + i * 0x18u) == hash) return ReadU64(tab + i * 0x18u + 8);
        }
        return 0;
    };

    uint64_t logo = findLogo(want);
    if (!logo && want != kIconDonorHash) logo = findLogo(kIconDonorHash);

    for (uint16_t i = 0; i < cnt; ++i) {
        if (ReadU32(tab + i * 0x18u) == stationHash) {
            SafeWrite(tab + i * 0x18u + 4, &labelHash, 4);
            if (logo) SafeWrite(tab + i * 0x18u + 8, &logo, 8);
            return true;
        }
    }

    uint8_t rec[0x18]{};
    std::memcpy(rec, &stationHash, 4);
    std::memcpy(rec + 4, &labelHash, 4);
    std::memcpy(rec + 8, &logo, 8);

    if (cap > cnt && cap < 1024) {
        uint16_t c1 = static_cast<uint16_t>(cnt + 1);
        return SafeWrite(tab + cnt * 0x18u, rec, sizeof(rec)) &&
               SafeWrite(g_radioObj + O_TAB_CNT, &c1, 2);
    }

    if (!g_uiTabCopy) {
        g_uiTabCopy = static_cast<uint8_t*>(
            VirtualAlloc(nullptr, 0x4000, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    }
    if (!g_uiTabCopy || (cnt + 1u) * 0x18u > 0x4000) return false;
    if (!SafeRead(tab, g_uiTabCopy, cnt * 0x18u)) return false;

    std::memcpy(g_uiTabCopy + cnt * 0x18u, rec, sizeof(rec));
    uint64_t newTab = reinterpret_cast<uint64_t>(g_uiTabCopy);
    uint16_t c1 = static_cast<uint16_t>(cnt + 1);
    bool ok = SafeWrite(g_radioObj + O_TAB, &newTab, 8) &&
              SafeWrite(g_radioObj + O_TAB_CNT, &c1, 2);
    if (ok && cap >= cnt && cap < 1024) {
        SafeWrite(g_radioObj + O_TAB_CNT + 2, &c1, 2);
    }
    return ok;
}

bool BuildClone(uintptr_t tpl, uint32_t stationHash) {
    if (!g_clone) {
        g_clone = static_cast<uint8_t*>(
            VirtualAlloc(nullptr, 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
        if (!g_clone) return false;
    }
    std::memset(g_clone, 0, 0x1000);
    if (!SafeRead(tpl, g_clone, ST_SIZE)) return false;

    uintptr_t c = reinterpret_cast<uintptr_t>(g_clone);
    for (uint32_t k = 0; k + 8 <= ST_SIZE; k += 8) {
        uint64_t v = 0;
        std::memcpy(&v, g_clone + k, 8);
        if (v >= tpl && v < tpl + ST_SIZE) {
            v = c + (v - tpl);
            std::memcpy(g_clone + k, &v, 8);
        }
    }

    auto put32 = [&](uint32_t o, uint32_t v) { std::memcpy(g_clone + o, &v, 4); };
    auto put64 = [&](uint32_t o, uint64_t v) { std::memcpy(g_clone + o, &v, 8); };

    put32(0x14, 0);
    std::memset(g_clone + 0x20, 0, 0x100);
    put32(0x120, 10); put64(0x124, 0); put32(0x12C, 0);
    put64(0x330, 0xFFFFFFFFull); put32(0x338, 0); put64(0x340, 0x7F); put64(0x348, 0x7F);
    std::memset(g_clone + 0x350, 0, 0x10);
    std::memset(g_clone + 0x368, 0, 0x38); // clears genre (+0x380) so world cars stay off cordsFM
    put64(0x3A0, 0xBFF0000000000000ull); // -1.0
    std::memset(g_clone + 0x3E7, 0, 0x60A - 0x3E7);
    put32(0x61C, 0xFFFFFFFFu);

    // Silence copied track lists so only the cordsFM stream plays.
    put64(0x3C0, 0);
    put64(0x3D8, 0);

    // Clone RadioStationSettings asset and assign unique cordsFM hash.
    uintptr_t asset = static_cast<uintptr_t>(ReadU64(tpl + ST_ASSET));
    uint8_t as[AS_MAX]{};
    if (!asset || !SafeRead(asset, as, AS_MAX)) return false;

    uint32_t alen = AS_MAX;
    for (uint32_t k = 12; k + 5 <= AS_MAX; ++k) {
        if (as[k] == 0x10 && as[k + 2] == 0xA0 && as[k + 3] == 0xAA && as[k + 4] == 0xAA) {
            alen = k;
            break;
        }
    }
    std::memcpy(as + 8, &stationHash, 4);
    if (alen > 0x48) {
        std::memset(as + 0x3C, 0, 4);
        std::memset(as + 0x40, 0, alen - 0x40);
    }
    std::memset(as + 0x38, 0, 4);
    std::memcpy(g_clone + AS_OFF, as, alen);

    uint64_t ca = c + AS_OFF;
    std::memcpy(g_clone + ST_ASSET, &ca, 8);
    g_cloneBuilt = true;
    return true;
}

} // namespace

bool GameStateAdapter::Initialize(const std::string& stationName, int iconSlot) {
    stationName_ = stationName.empty() ? "cordsFM" : stationName;
    iconSlot_ = iconSlot;
    stationHash_ = Joaat("VIP_RADIO_CORDSFM");
    labelHash_ = Joaat("CORDSFM_STATION_NAME");
    initialized_ = true;

    TryInjectWheel();
    return wheelInjected_;
}

bool GameStateAdapter::TryInjectWheel() {
    if (!initialized_) return false;
    if (wheelInjected_) return true;

    uint8_t* base = FindGameBase();
    if (!base) return false;

    if (!textHooked_) {
        textHooked_ = InstallTextHook(labelHash_, stationName_);
    }

    g_radioObj = static_cast<uintptr_t>(ReadU64(reinterpret_cast<uintptr_t>(base) + kRadioPtrRva));
    if (!g_radioObj) return false;

    uint32_t count = ReadU32(g_radioObj + O_COUNT);
    uint32_t wheel = ReadU32(g_radioObj + O_WHEEL);
    if (count < 100 || count > 250 || wheel < 10 || wheel > 40) return false;

    // Already on wheel?
    if (g_cloneBuilt) {
        for (uint32_t i = 0; i < wheel; ++i) {
            if (static_cast<uintptr_t>(ReadU64(g_radioObj + O_LIST + 8ull * i)) ==
                reinterpret_cast<uintptr_t>(g_clone)) {
                wheelInjected_ = true;
                return true;
            }
        }
    }

    uint64_t list[256]{};
    if (!SafeRead(g_radioObj + O_LIST, list, 8ull * (count + 1))) return false;

    if (!g_cloneBuilt) {
        uintptr_t cur = static_cast<uintptr_t>(ReadU64(g_radioObj + O_CUR));
        uintptr_t tpl = 0;
        for (uint32_t i = 1; i < wheel && !tpl; ++i) {
            uintptr_t s = static_cast<uintptr_t>(list[i]);
            if (!s || s == cur) continue;
            if (ReadU64(s) == s &&
                ReadU64(s + 0x18) == s + 0x20 &&
                ReadU64(s + 0x190) == s + 0x198 &&
                ReadU64(s + 0x268) == s + 0x270) {
                tpl = s;
            }
        }
        if (!tpl || !BuildClone(tpl, stationHash_)) return false;
    }

    uint64_t clonePtr = reinterpret_cast<uint64_t>(g_clone);
    uint32_t c1 = count + 1;
    uint32_t w1 = wheel + 1;
    uint8_t one = 1;

    bool ok = SafeWrite(g_radioObj + O_LIST + 8ull * (wheel + 1), &list[wheel], 8ull * (count - wheel)) &&
              SafeWrite(g_radioObj + O_COUNT, &c1, 4) &&
              SafeWrite(g_radioObj + O_LIST + 8ull * wheel, &clonePtr, 8) &&
              SafeWrite(g_radioObj + O_WHEEL, &w1, 4) &&
              SafeWrite(g_radioObj + O_CHANGE, &one, 1);
    if (!ok) {
        LogError("Failed to inject cordsFM into radio wheel list.");
        return false;
    }

    AppendUiEntry(stationHash_, textHooked_ ? labelHash_ : kTemplateLabel, iconSlot_, w1);
    wheelInjected_ = true;
    LogInfo("cordsFM injected into GTA 6 radio wheel at slot " + std::to_string(wheel) +
            " (wheel now " + std::to_string(w1) + ", hash=" + std::to_string(stationHash_) + ").");
    return true;
}

WheelRadioState GameStateAdapter::GetWheelRadioState() const {
    if (!wheelInjected_ || !g_radioObj || !g_cloneBuilt) {
        return WheelRadioState::OffOrOtherStation;
    }

    uintptr_t cur = static_cast<uintptr_t>(ReadU64(g_radioObj + O_CUR));
    uint8_t radioOn = ReadU8(g_radioObj + O_RADIO_ON);

    static uintptr_t s_lastCur = 0;
    static int s_lastOn = -1;
    if (cur != s_lastCur || static_cast<int>(radioOn) != s_lastOn) {
        s_lastCur = cur;
        s_lastOn = radioOn;
        LogInfo("Wheel state: cur=" + std::string(cur == reinterpret_cast<uintptr_t>(g_clone) ? "cordsFM" : (cur == 0 ? "none(0)" : "other")) +
                ", radioOn(0x1000)=" + std::to_string(radioOn));
    }

    if (cur == 0) {
        return WheelRadioState::ExitedCar;
    }
    if (cur == reinterpret_cast<uintptr_t>(g_clone)) {
        return (radioOn != 0) ? WheelRadioState::CordsFmActive : WheelRadioState::OffOrOtherStation;
    }
    return WheelRadioState::OffOrOtherStation;
}

bool GameStateAdapter::IsCordsFmSelected() const {
    return GetWheelRadioState() == WheelRadioState::CordsFmActive;
}

void GameStateAdapter::SetStationDisplayName(const std::string& displayName) {
    stationName_ = displayName.empty() ? "cordsFM" : displayName;
    g_cordsDisplayName = stationName_;
    if (!g_fakeTextObj.load(std::memory_order_acquire) || !g_textMem || !g_textKind) return;

    int next = 1 - g_textActiveBuf;
    uint8_t* strBuf = g_textMem + (next == 0 ? 0x400 : 0x800);
    std::memset(strBuf, 0, 0x400);
    if (g_textKind == 1) {
        size_t n = stationName_.size();
        if (n > 0x3FE) n = 0x3FE;
        std::memcpy(strBuf, stationName_.data(), n);
    } else {
        MultiByteToWideChar(CP_UTF8, 0, stationName_.c_str(), -1,
                            reinterpret_cast<wchar_t*>(strBuf), 0x1FE);
    }
    uint64_t ptr = reinterpret_cast<uint64_t>(strBuf);
    std::memcpy(g_textMem + 8, &ptr, sizeof(ptr));
    g_textActiveBuf = next;
}

} // namespace cordsfm
