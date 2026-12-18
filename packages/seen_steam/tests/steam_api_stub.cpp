// A stand-in for libsteam_api with the C ABI of the public flat API: `bool`
// results use one byte, `float` is 32 bits wide. The other bits of a bool's
// return register are garbage, as compiled C++ may leave them.
#include <cstdint>
#include <cstring>
#define API extern "C" __attribute__((visibility("default")))
// What `bool f()` may return: only the low byte means anything.
static uint64_t boolean(bool value) { return 0xDEADBEEFCAFE0000ull | (value ? 1 : 0); }
static int object;
static bool unlocked;
static float rating = 0.25f;
static int32_t wins = -7;

API uint64_t SteamAPI_Init() { return boolean(true); }
API void SteamAPI_Shutdown() {}
API uint64_t SteamAPI_RestartAppIfNecessary(uint32_t) { return boolean(false); }
API void SteamAPI_RunCallbacks() {}
API uint64_t SteamAPI_IsSteamRunning() { return boolean(true); }
#define INTERFACE(name) API void* name() { return &object; }
INTERFACE(SteamAPI_SteamUser_v023) INTERFACE(SteamAPI_SteamFriends_v017)
INTERFACE(SteamAPI_SteamUtils_v010) INTERFACE(SteamAPI_SteamUserStats_v012)
INTERFACE(SteamAPI_SteamApps_v008) INTERFACE(SteamAPI_SteamInput_v006)
INTERFACE(SteamAPI_SteamRemoteStorage_v016)
INTERFACE(SteamClient) INTERFACE(SteamUser) INTERFACE(SteamFriends) INTERFACE(SteamUtils)
INTERFACE(SteamUserStats) INTERFACE(SteamApps) INTERFACE(SteamInput) INTERFACE(SteamRemoteStorage)

API uint64_t SteamAPI_ISteamUser_BLoggedOn(void*) { return boolean(false); }
API uint64_t SteamAPI_ISteamUtils_IsOverlayEnabled(void*) { return boolean(false); }
API uint64_t SteamAPI_ISteamUtils_IsSteamRunningOnSteamDeck(void*) { return boolean(false); }
API uint64_t SteamAPI_ISteamUtils_IsSteamInBigPictureMode(void*) { return boolean(true); }
API uint64_t SteamAPI_ISteamApps_BIsSubscribed(void*) { return boolean(true); }
API uint64_t SteamAPI_ISteamApps_BIsDlcInstalled(void*, uint32_t id) { return boolean(id == 5); }
API uint64_t SteamAPI_ISteamUserStats_SetAchievement(void*, const char* name) {
    unlocked = std::strcmp(name, "FIRST") == 0;
    return boolean(unlocked);
}
API uint64_t SteamAPI_ISteamUserStats_ClearAchievement(void*, const char*) { unlocked = false; return boolean(true); }
API uint64_t SteamAPI_ISteamUserStats_GetAchievement(void*, const char*, bool* out) { *out = unlocked; return boolean(true); }
API uint64_t SteamAPI_ISteamUserStats_RequestCurrentStats(void*) { return boolean(true); }
API uint64_t SteamAPI_ISteamUserStats_StoreStats(void*) { return boolean(true); }
API uint64_t SteamAPI_ISteamUserStats_GetStatFloat(void*, const char*, float* out) { *out = rating; return boolean(true); }
API uint64_t SteamAPI_ISteamUserStats_SetStatFloat(void*, const char*, float value) { rating = value; return boolean(value > 0); }
API uint64_t SteamAPI_ISteamUserStats_GetStatInt32(void*, const char*, int32_t* out) { *out = wins; return boolean(true); }
API uint64_t SteamAPI_ISteamUserStats_SetStatInt32(void*, const char*, int32_t value) { wins = value; return boolean(true); }
API uint64_t SteamAPI_ISteamUserStats_IndicateAchievementProgress(void*, const char*, uint32_t at, uint32_t of) { return boolean(at < of); }
API uint64_t SteamAPI_ISteamRemoteStorage_IsCloudEnabledForAccount(void*) { return boolean(true); }
API uint64_t SteamAPI_ISteamRemoteStorage_IsCloudEnabledForApp(void*) { return boolean(false); }
API uint64_t SteamAPI_ISteamRemoteStorage_FileExists(void*, const char* name) { return boolean(std::strcmp(name, "save") == 0); }
API uint64_t SteamAPI_ISteamRemoteStorage_FileDelete(void*, const char*) { return boolean(false); }
API int32_t SteamAPI_ISteamRemoteStorage_GetFileSize(void*, const char*) { return 4096; }
API uint64_t SteamAPI_ISteamInput_Init(void*, bool explicitly) { return boolean(!explicitly); }
API uint64_t SteamAPI_ISteamInput_Shutdown(void*) { return boolean(true); }
