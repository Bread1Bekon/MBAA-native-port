// steam_api (SDK ~1.34: SteamClient017, SteamUser018, SteamFriends015, SteamUtils007,
// STEAMUSERSTATS 011, STEAMREMOTESTORAGE 012, SteamMatchMaking009, SteamNetworking005).
//
// The game refuses to start when SteamAPI_Init() fails (MessageBox "Steam must be running"),
// so we pretend Steam is up but offline: fixed SteamID / persona "Player", no cloud, no stats,
// overlay disabled, no callbacks ever fire.
//
// Interfaces are C++ objects (thiscall). Every vtable slot starts as METHOD_TODO "slotN"; slots are
// filled in as the game is observed calling them (slot + nargs verified at the call site).
// nargs counts `this` (and the hidden return pointer for methods returning CSteamID by value).
#include "guest.h"
#include <time.h>

#define FAKE_STEAMID 0x0110000100BC614Eull   // individual account, public universe
#define APP_ID 411370u                         // contents of steam_appid.txt

typedef struct { const char *name; hle_entry *vt; int n; u32 obj; } steam_iface;
#define SLOTS 80

static void fill_todo(steam_iface *f) {
    for (int i = 0; i < f->n; i++) {
        if (f->vt[i].fn) { f->vt[i].dll = f->name; continue; }
        char *nm = malloc(16); snprintf(nm, 16, "slot%d", i);
        f->vt[i] = (hle_entry){f->name, nm, 0, NULL, 1, HLE_THIS};
    }
}
static u32 iface_obj(steam_iface *f) {
    if (!f->obj) {
        fill_todo(f);
        u32 *o = galloc(16);
        o[0] = hle_make_vtable(f->vt, f->n);
        f->obj = GA(o);
    }
    return f->obj;
}
#define M(fn, nargs) {"", #fn, 0, fn, nargs, HLE_THIS}

// ---- ISteamClient017 ----------------------------------------------------------------------------
static u32 client_SetWarningMessageHook(u32 *a) { return 0; }   // slot 21 (this, fn)
static hle_entry client_vt[SLOTS] = {
    [21] = M(client_SetWarningMessageHook, 2),
};
static steam_iface s_client = {"ISteamClient", client_vt, 37};

// Helpers. CSteamID / uint64 arguments take two stack slots; methods returning CSteamID by value
// get a hidden result pointer as their first argument (and return it); SteamAPICall_t (uint64)
// results come back in EDX:EAX, and 0 means k_uSteamAPICallInvalid ("request failed").
static u32 ret_false(u32 *a) { return 0; }
static u32 ret_call_invalid(u32 *a) { hle_ret_hi = 0; return 0; }
static u32 ret_empty_str(u32 *a) { static u32 s; if (!s) s = gstrdup(""); return s; }
static u32 ret_nil_steamid(u32 *a) { *(u64 *)G(a[1]) = 0; return a[1]; }   // (this, retptr, ...)
static u32 my_persona(void) { static u32 s; if (!s) s = gstrdup("Player"); return s; }

// ---- ISteamUser018 ------------------------------------------------------------------------------
static u32 user_BLoggedOn(u32 *a) { return 0; }   // offline: online features report "not logged on"
static u32 user_GetSteamID(u32 *a) { *(u64 *)G(a[1]) = FAKE_STEAMID; return a[1]; }
static u32 user_GetAvailableVoice(u32 *a) { if (a[1]) GU32(a[1]) = 0; if (a[2]) GU32(a[2]) = 0; return 2; /*k_EVoiceResultNotRecording*/ }
static u32 user_GetVoice(u32 *a) { return 2; }
static u32 user_DecompressVoice(u32 *a) { if (a[5]) GU32(a[5]) = 0; return 1; /*k_EVoiceResultNotInitialized*/ }
static u32 user_GetAuthSessionTicket(u32 *a) { if (a[3]) GU32(a[3]) = 0; return 0; /*k_HAuthTicketInvalid*/ }
static hle_entry user_vt[SLOTS] = {
    [1] = M(user_BLoggedOn, 1),
    [2] = M(user_GetSteamID, 2),                // (this, ret*)
    [7] = M(ret_false, 1),                      // StartVoiceRecording
    [8] = M(ret_false, 1),                      // StopVoiceRecording
    [9] = M(user_GetAvailableVoice, 4),         // (pcbCompressed, pcbUncompressed, rate)
    [10] = M(user_GetVoice, 10),                // (bWantCompressed, dst, cb, *written, bWantUncompressed, dst, cb, *written, rate)
    [11] = M(user_DecompressVoice, 7),          // (src, cb, dst, cb, *written, rate)
    [13] = M(user_GetAuthSessionTicket, 4),     // (ticket, cbMax, *pcbTicket)
    [16] = M(ret_false, 2),                     // CancelAuthTicket(h)
};
static steam_iface s_user = {"ISteamUser", user_vt, 25};

// ---- ISteamFriends015 ---------------------------------------------------------------------------
static u32 friends_GetPersonaName(u32 *a) { return my_persona(); }
static u32 friends_GetFriendPersonaName(u32 *a) {   // (this, CSteamID)
    static u32 other; if (!other) other = gstrdup("Opponent");
    return ((u64)a[2] << 32 | a[1]) == FAKE_STEAMID ? my_persona() : other;
}
static hle_entry friends_vt[SLOTS] = {
    [0] = M(friends_GetPersonaName, 1),
    [2] = M(ret_false, 1),                      // GetPersonaState -> offline
    [3] = M(ret_false, 2),                      // GetFriendCount(flags) -> 0
    [7] = M(friends_GetFriendPersonaName, 3),
    [28] = M(ret_false, 2),                     // ActivateGameOverlay(dialog): no overlay
    [29] = M(ret_false, 4),                     // ActivateGameOverlayToUser(dialog, CSteamID)
    [30] = M(ret_false, 2),                     // ActivateGameOverlayToWebPage(url)
    [43] = M(ret_false, 3),                     // SetRichPresence(key, value) -> false
    [44] = M(ret_false, 1),                     // ClearRichPresence
};
static steam_iface s_friends = {"ISteamFriends", friends_vt, 70};

// ---- ISteamUtils007 -----------------------------------------------------------------------------
static u32 utils_GetServerRealTime(u32 *a) { return (u32)time(NULL); }
static u32 utils_GetIPCountry(u32 *a) { static u32 s; if (!s) s = gstrdup("US"); return s; }
static u32 utils_GetAppID(u32 *a) { return APP_ID; }
static u32 utils_IsAPICallCompleted(u32 *a) { if (a[3]) GU8(a[3]) = 1; return 0; }   // (this, call(2), bool *failed)
static hle_entry utils_vt[SLOTS] = {
    [3] = M(utils_GetServerRealTime, 1),
    [4] = M(utils_GetIPCountry, 1),
    [9] = M(utils_GetAppID, 1),
    [10] = M(ret_false, 2),                     // SetOverlayNotificationPosition(pos)
    [11] = M(utils_IsAPICallCompleted, 4),
    [12] = M(ret_false, 3),                     // GetAPICallFailureReason(call) -> k_ESteamAPICallFailureNone(-1)? 0 is fine
    [13] = M(ret_false, 7),                     // GetAPICallResult(call(2), buf, cb, expected, bool *failed) -> false
    [17] = M(ret_false, 1),                     // IsOverlayEnabled -> false
    [18] = M(ret_false, 1),                     // BOverlayNeedsPresent -> false
};
static steam_iface s_utils = {"ISteamUtils", utils_vt, 30};

// ---- ISteamUserStats011 -------------------------------------------------------------------------
// Stats/achievements/leaderboards are unavailable offline: requests fail, queries return false/0.
// (Overloads GetStat/SetStat occupy two adjacent slots each.)
static hle_entry stats_vt[SLOTS] = {
    [0] = M(ret_false, 1),                      // RequestCurrentStats -> false
    [1] = M(ret_false, 3), [2] = M(ret_false, 3), // GetStat(name, float*/int32*)
    [3] = M(ret_false, 3), [4] = M(ret_false, 3), // SetStat(name, float/int32)
    [6] = M(ret_false, 3),                      // GetAchievement(name, bool*)
    [7] = M(ret_false, 2),                      // SetAchievement(name)
    [8] = M(ret_false, 2),                      // ClearAchievement(name)
    [10] = M(ret_false, 1),                     // StoreStats
    [14] = M(ret_false, 1),                     // GetNumAchievements
    [16] = M(ret_call_invalid, 3),              // RequestUserStats(CSteamID)
    [22] = M(ret_call_invalid, 4),              // FindOrCreateLeaderboard(name, sort, display)
    [23] = M(ret_call_invalid, 2),              // FindLeaderboard(name)
    [24] = M(ret_empty_str, 3),                 // GetLeaderboardName(hLB)
    [25] = M(ret_false, 3),                     // GetLeaderboardEntryCount(hLB)
    [28] = M(ret_call_invalid, 6),              // DownloadLeaderboardEntries(hLB, type, start, end)
    [29] = M(ret_call_invalid, 5),              // DownloadLeaderboardEntriesForUsers(hLB, ids*, n)
    [30] = M(ret_false, 7),                     // GetDownloadedLeaderboardEntry(hEntries, i, entry*, details*, max)
    [31] = M(ret_call_invalid, 7),              // UploadLeaderboardScore(hLB, method, score, details*, n)
    [32] = M(ret_call_invalid, 5),              // AttachLeaderboardUGC(hLB, hUGC)
    [33] = M(ret_call_invalid, 1),              // GetNumberOfCurrentPlayers
};
static steam_iface s_stats = {"ISteamUserStats", stats_vt, 45};

// ---- ISteamRemoteStorage012 ---------------------------------------------------------------------
// No Steam Cloud: the game checks IsCloudEnabledForAccount/App and keeps its local save files.
static hle_entry rs_vt[SLOTS] = {
    [0] = M(ret_false, 4),                      // FileWrite(name, data, cb)
    [1] = M(ret_false, 4),                      // FileRead(name, data, cb) -> 0 bytes
    [3] = M(ret_false, 2),                      // FileDelete(name)
    [10] = M(ret_false, 2),                     // FileExists(name)
    [12] = M(ret_false, 2),                     // GetFileSize(name)
    [15] = M(ret_false, 1),                     // GetFileCount
    [18] = M(ret_false, 1),                     // IsCloudEnabledForAccount
    [19] = M(ret_false, 1),                     // IsCloudEnabledForApp
};
static steam_iface s_rs = {"ISteamRemoteStorage", rs_vt, 60};

// ---- ISteamMatchmaking009 -----------------------------------------------------------------------
// Lobbies only come from callbacks, which never fire: everything reports "no lobby".
static hle_entry mm_vt[SLOTS] = {
    [4] = M(ret_call_invalid, 1),               // RequestLobbyList
    [5] = M(ret_false, 4),                      // AddRequestLobbyListStringFilter(key, val, cmp)
    [6] = M(ret_false, 4),                      // AddRequestLobbyListNumericalFilter(key, val, cmp)
    [7] = M(ret_false, 3),                      // AddRequestLobbyListNearValueFilter(key, val)
    [8] = M(ret_false, 2),                      // AddRequestLobbyListFilterSlotsAvailable(n)
    [9] = M(ret_false, 2),                      // AddRequestLobbyListDistanceFilter(d)
    [10] = M(ret_false, 2),                     // AddRequestLobbyListResultCountFilter(n)
    [12] = M(ret_nil_steamid, 3),               // GetLobbyByIndex(ret*, i)
    [13] = M(ret_call_invalid, 3),              // CreateLobby(type, max)
    [14] = M(ret_call_invalid, 3),              // JoinLobby(CSteamID)
    [15] = M(ret_false, 3),                     // LeaveLobby(CSteamID)
    [16] = M(ret_false, 5),                     // InviteUserToLobby(lobby, user)
    [17] = M(ret_false, 3),                     // GetNumLobbyMembers(lobby)
    [18] = M(ret_nil_steamid, 5),               // GetLobbyMemberByIndex(ret*, lobby, i)
    [19] = M(ret_empty_str, 4),                 // GetLobbyData(lobby, key)
    [20] = M(ret_false, 5),                     // SetLobbyData(lobby, key, val)
    [21] = M(ret_false, 3),                     // GetLobbyDataCount(lobby)
    [22] = M(ret_false, 8),                     // GetLobbyDataByIndex(lobby, i, key, cbKey, val, cbVal)
    [23] = M(ret_false, 4),                     // DeleteLobbyData(lobby, key)
    [24] = M(ret_empty_str, 6),                 // GetLobbyMemberData(lobby, user, key)
    [25] = M(ret_false, 5),                     // SetLobbyMemberData(lobby, key, val)
    [28] = M(ret_false, 3),                     // RequestLobbyData(lobby)
    [33] = M(ret_false, 4),                     // SetLobbyType(lobby, type)
    [34] = M(ret_false, 4),                     // SetLobbyJoinable(lobby, b)
    [35] = M(ret_nil_steamid, 4),               // GetLobbyOwner(ret*, lobby)
};
static steam_iface s_mm = {"ISteamMatchmaking", mm_vt, 45};

// ---- ISteamNetworking005 ------------------------------------------------------------------------
static u32 net_IsP2PPacketAvailable(u32 *a) { if (a[1]) GU32(a[1]) = 0; return 0; }
static hle_entry net_vt[SLOTS] = {
    [0] = M(ret_false, 7),                      // SendP2PPacket(CSteamID, data, cb, type, channel)
    [1] = M(net_IsP2PPacketAvailable, 3),       // (pcbMsgSize, channel)
    [2] = M(ret_false, 6),                      // ReadP2PPacket(dst, cb, *pcb, CSteamID*, channel)
    [3] = M(ret_false, 3),                      // AcceptP2PSessionWithUser(CSteamID)
    [4] = M(ret_false, 3),                      // CloseP2PSessionWithUser(CSteamID)
    [5] = M(ret_false, 4),                      // CloseP2PChannelWithUser(CSteamID, channel)
    [6] = M(ret_false, 4),                      // GetP2PSessionState(CSteamID, state*)
    [7] = M(ret_false, 2),                      // AllowP2PPacketRelay(b)
};
static steam_iface s_net = {"ISteamNetworking", net_vt, 25};

// ---- flat exports (S_CALLTYPE = __cdecl) --------------------------------------------------------
HLE_C(steam_api, SteamAPI_Init) { LOG("SteamAPI_Init -> true (offline emulation)"); return 1; }
HLE_C(steam_api, SteamAPI_Shutdown) { return 0; }
HLE_C(steam_api, SteamAPI_RunCallbacks) { return 0; }
HLE_C(steam_api, SteamAPI_RegisterCallback) { return 0; }
HLE_C(steam_api, SteamAPI_UnregisterCallback) { return 0; }
HLE_C(steam_api, SteamAPI_RegisterCallResult) { return 0; }
HLE_C(steam_api, SteamAPI_UnregisterCallResult) { return 0; }
HLE_C(steam_api, SteamClient) { return iface_obj(&s_client); }
HLE_C(steam_api, SteamUser) { return iface_obj(&s_user); }
HLE_C(steam_api, SteamFriends) { return iface_obj(&s_friends); }
HLE_C(steam_api, SteamUtils) { return iface_obj(&s_utils); }
HLE_C(steam_api, SteamUserStats) { return iface_obj(&s_stats); }
HLE_C(steam_api, SteamRemoteStorage) { return iface_obj(&s_rs); }
HLE_C(steam_api, SteamMatchmaking) { return iface_obj(&s_mm); }
HLE_C(steam_api, SteamNetworking) { return iface_obj(&s_net); }
// No game server: SteamGameServer_Init fails, accessors return NULL.
HLE_C(steam_api, SteamGameServer_Init) { LOG("SteamGameServer_Init -> false"); return 0; }
HLE_C(steam_api, SteamGameServer_RunCallbacks) { return 0; }
HLE_C(steam_api, SteamGameServer) { return 0; }
HLE_C(steam_api, SteamGameServerNetworking) { return 0; }
