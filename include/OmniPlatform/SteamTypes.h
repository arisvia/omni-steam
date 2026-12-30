#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>

// ==============================================================================
// Steam Base Types & Typedefs
// ==============================================================================
using AppId_t = uint32_t;
using DepotId_t = uint32_t;
using PackageId_t = uint32_t;
using ManifestId_t = uint64_t;
using AccountID_t = uint32_t;
using HSteamPipe = int32_t;
using HSteamUser = int32_t;
// Universal Base Package (Package 0) and Steam client internal access token
inline constexpr PackageId_t kSteamDefaultBasePackageId = 0;
inline constexpr uint64_t kSteamDefaultBasePackageAccessToken = 10660652434190618804ull;

// OnlineFix Spacewar P2P AppID
inline constexpr AppId_t kOnlineFixAppId = 480;

// Valve-shared redistributable AppIDs (DirectX Jun 2010, VC++ 2005-2022 x86/x64,
// .NET helpers...). They are published by every second store page's "dlc" array
// and must NEVER be injected into Package 0 as unlock targets - they are already
// owned by everyone and injecting them pollutes the library sidebar with junk
// entries like "228988".
inline constexpr bool IsValveRedistributionAppId(AppId_t appId) {
    return appId >= 228980 && appId <= 228991;
}

// Depot scanning heuristics (used by DepotKeyStore when discovering depots from flat keys database)
inline constexpr uint32_t kDefaultAppDepotScanRange = 25;
inline constexpr uint32_t kDefaultDlcDepotScanRange = 10;
// Depot IDs are assigned sequentially per app; a gap larger than this indicates a different app's depot cluster.
inline constexpr uint32_t kMaxDepotIdGap = 5;

// Default synthesized license count for unowned standalone apps & DLCs
// Steam Protocol Network eMsg Constants
inline constexpr uint32_t kMsgHdrProtoFlag = 0x80000000;
inline constexpr uint32_t k_EMsgServiceMethodCallFromClient = 151;
inline constexpr uint32_t k_EMsgServiceMethodResponse = 147;
inline constexpr int32_t k_EResultOK = 1;
// Used for locally rejected/no-schema requests instead of a fake empty OK
// response (fake OK without stats schema crashed Steam's stats job on exit).
inline constexpr int32_t k_EResultFail = 2;
inline constexpr uint32_t k_EMsgClientGetLegacyGameKey = 730;
inline constexpr uint32_t k_EMsgClientGetLegacyGameKeyResponse = 785;
inline constexpr uint32_t k_EMsgClientGamesPlayed = 742;
inline constexpr uint32_t k_EMsgClientGamesPlayedWithDataBlob = 5410;
inline constexpr uint32_t k_EMsgClientRequestEncryptedAppTicketResponse = 5527;
inline constexpr uint32_t k_EMsgClientPICSProductInfoRequest = 8903;
inline constexpr uint32_t k_EMsgClientGetUserStats = 818;
inline constexpr uint32_t k_EMsgClientGetUserStatsResponse = 819;
inline constexpr uint32_t k_EMsgClientGetAppOwnershipTicketResponse = 858;
inline constexpr uint32_t k_EMsgClientSharedLibraryStopPlaying = 9406;
inline constexpr uint32_t k_EMsgClientPersonaState = 766;
inline constexpr uint32_t k_EMsgClientRichPresenceUpload = 7501;

// EClientPersonaStateFlag::k_EClientPersonaStateFlagRichPresence
inline constexpr uint32_t kPersonaStateFlagRichPresence = 0x1000;

// CMsgClientPersonaState / Friend protobuf field numbers (per upstream proto)
inline constexpr uint32_t kPersonaFieldStatusFlags = 1;
inline constexpr uint32_t kPersonaFieldFriends = 2;
inline constexpr uint32_t kFriendFieldFriendId = 1;        // fixed64
inline constexpr uint32_t kFriendFieldGamePlayedAppId = 3; // varint
inline constexpr uint32_t kFriendFieldGameName = 55;       // string
inline constexpr uint32_t kFriendFieldGameId = 56;         // fixed64
inline constexpr uint32_t kFriendFieldRichPresence = 71;   // repeated KV{key=1,value=2}

// Synthetic purchase timestamp injected into AppOverview so unlocked titles
// appear instantly and persist in the library UI.
inline constexpr uint32_t kSteamSyntheticPurchasedTime = 1600000000;

// Protobuf field tags for CMsgProtoBufHeader / service responses
inline constexpr uint8_t kProtoTagJobIdTarget64 = 0x59;       // field 11, wire type 1
inline constexpr uint8_t kProtoTagEresultVarint = 0x68;       // field 13, wire type 0
inline constexpr uint8_t kProtoTagManifestRequestCode = 0x08; // field 1, wire type 0

// Steam Client Game Identifier Structure
struct CGameID {
    uint64_t m_ulGameID;
    AppId_t AppID(bool bAccountIDOnly = false) const {
        (void)bAccountIDOnly;
        return static_cast<AppId_t>(m_ulGameID & 0xFFFFFF);
    }
    void SetAppID(AppId_t appId) { m_ulGameID = (m_ulGameID & ~0xFFFFFFull) | (appId & 0xFFFFFFull); }
};

// CAppInfoCache::CAppData entry (steamclient64.dll). Layout matched against
// upstream BetterSteamTools research for the same client build.
// Used by the GetOrAddAppData hook: injected license entries whose appinfo
// never resolves (server denies PICS tokens for client-side-only unlocks)
// must set bSkipFlag, otherwise CClientAppManager_ProcessPendingLicenseUpdates
// blocks forever and the library sidebar never receives ownership updates.
struct CAppData {
    void** vfptr;                 // 0x00
    AppId_t nAppID;               // 0x08
    uint32_t ChangeNumber;        // 0x0C
    uint32_t LastChangeTimeStamp; // 0x10
    bool bSkipFlag;               // 0x14
    bool bDeniedToken;            // 0x15
    bool bMissingToken;           // 0x16
    uint64_t accessToken;         // 0x18
    uint8_t sha1Hash[20];         // 0x20

    bool HasEmptyAppInfoSha() const {
        static constexpr uint8_t kEmptySha1[sizeof(sha1Hash)] = {};
        return std::memcmp(sha1Hash, kEmptySha1, sizeof(sha1Hash)) == 0;
    }
    bool IsUnresolvedAppInfo() const { return HasEmptyAppInfoSha() && !bSkipFlag; }
};

#pragma pack(push, 1)
// Protobuf-framed message header. eMsg carries kMsgHdrProtoFlag in its
// high bit; headerLength is the size of the proto header that follows.
struct MsgHdr {
    uint32_t eMsg;
    uint32_t headerLength;
};

struct ExtendedMsgHdr {
    uint32_t eMsg;
    uint8_t cubHeader;
    uint8_t protoVersion;
    uint32_t sourceJobID;
    uint32_t targetJobID;
    uint8_t canary;
    uint64_t steamID;
    int32_t clientSessionID;
};

struct MsgClientGetLegacyGameKey {
    uint32_t m_unAppId;
};

struct MsgClientGetLegacyGameKeyResponse {
    uint32_t m_unAppId;
    int32_t m_eResult;
    uint32_t m_cchKey;
};
#pragma pack(pop)
inline constexpr uint32_t kSteamDefaultInjectedPackageCount = 1;
// Steam AppState Manifest Flags (1 = Uninstalled / Ready to install without auto-downloading)
inline constexpr uint32_t kSteamAppStateReadyToInstall = 1;
// OmniSteam Binary DLC Cache Header
inline constexpr uint32_t kSteamDlcCacheMagic = 0x4F4D4443; // 'OMDC' (OmniSteam DLC Cache)
// v2: entries are now the UNION of store appdetails and public PICS. A v1 cache
// was filled from the store alone, so it is missing exactly the pre-order and
// delisted DLC this feature exists to reach - and because a cached base is
// never re-queried, those bases would never be corrected. Bumping the version
// discards v1 caches so every base is re-derived from both sources once.
inline constexpr uint32_t kSteamDlcCacheVersion = 2;

// Steam Client Internal Callback IDs
inline constexpr int32_t k_iCallback_SteamServersConnected = 101;
inline constexpr int32_t k_iCallback_LicensesUpdated = 125;
inline constexpr int32_t k_iCallback_EncryptedAppTicketResponse = 154;
inline constexpr int32_t k_iCallback_UserStatsReceived = 1101;

// Steamworks Callback Envelope Structure (C API boundary: Steam_BGetCallback)
#pragma pack(push, 8)
struct CallbackMsg_t {
    HSteamUser m_hSteamUser; // Specific user to whom this callback applies
    int32_t m_iCallback;     // Callback identifier
    uint8_t* m_pubParam;     // Points to callback parameter structure
    int32_t m_cubParam;      // Size of data pointed to by m_pubParam
};

struct LicensesUpdated_t {
    enum { k_iCallback = k_iCallback_LicensesUpdated };
};

struct EncryptedAppTicketResponse_t {
    enum { k_iCallback = k_iCallback_EncryptedAppTicketResponse };
    int32_t m_eResult;
};
#pragma pack(pop)

static_assert(sizeof(CallbackMsg_t) == 24, "CallbackMsg_t layout drifted");
static_assert(LicensesUpdated_t::k_iCallback == 125, "LicensesUpdated_t callback ID drifted");
static_assert(EncryptedAppTicketResponse_t::k_iCallback == 154, "EncryptedAppTicketResponse_t callback ID drifted");
// ==============================================================================
// Competitive Anti-Cheat (VAC / EAC / BattlEye / ACE / Ricochet) Protected AppIDs
// ==============================================================================
namespace AntiCheat {
inline constexpr uint32_t kCounterStrike2 = 730;
inline constexpr uint32_t kCounterStrikeSource = 240;
inline constexpr uint32_t kDota2 = 570;
inline constexpr uint32_t kTeamFortress2 = 440;
inline constexpr uint32_t kApexLegends = 1172470;
inline constexpr uint32_t kPUBG = 578080;
inline constexpr uint32_t kRust = 252490;
inline constexpr uint32_t kRainbowSixSiege = 359550;
inline constexpr uint32_t kDeadByDaylight = 381210;
inline constexpr uint32_t kWarframe = 230410;
inline constexpr uint32_t kTheFinals = 2073850;
inline constexpr uint32_t kCallOfDutyHQ = 1938090;
inline constexpr uint32_t kCallOfDutyWarzone = 1962663;
inline constexpr uint32_t kNarakaBladepoint = 1203220;
inline constexpr uint32_t kDestiny2 = 1085660;
inline constexpr uint32_t kHuntShowdown = 594650;
inline constexpr uint32_t kEldenRing = 1245620;
inline constexpr uint32_t kArmoredCoreVI = 1888160;
inline constexpr uint32_t kHelldivers2 = 553850;
inline constexpr uint32_t kPalworld = 1623730;
inline constexpr uint32_t kDayZ = 221100;
inline constexpr uint32_t kSquad = 393380;
inline constexpr uint32_t kWarThunder = 236390;
inline constexpr uint32_t kUnturned = 304930;
inline constexpr uint32_t kPayday3 = 1272080;
inline constexpr uint32_t kFC24 = 2195250;
inline constexpr uint32_t kFC25 = 2669320;
inline constexpr uint32_t kSmite = 386360;
inline constexpr uint32_t kBrawlhalla = 291550;
inline constexpr uint32_t kLeft4Dead2 = 550;
} // namespace AntiCheat

// ==============================================================================
// Valve Tier1 Containers (CUtlMemory / CUtlVector)
// ==============================================================================
template <typename T> struct CUtlMemory {
    T* m_pMemory;
    int m_nAllocationCount;
    int m_nGrowSize;
};

template <typename T> struct CUtlVector {
    CUtlMemory<T> m_Memory;
    int m_Size;
};

// ==============================================================================
// Steam Client Internal Enums
// ==============================================================================
enum EConfigStore : uint32_t {
    k_EConfigStoreInvalid = 0,
    k_EConfigStoreSystem = 1,
    k_EConfigStoreUserRoaming = 2,
    k_EConfigStoreUserLocal = 3
};

enum class EAppReleaseState : uint32_t {
    Unknown = 0,
    Unavailable = 1,
    Prerelease = 2,
    PreloadOnly = 3,
    Released = 4,
    Disabled = 5
};

enum class EPackageStatus : uint32_t { Available = 0, Preorder = 1, Unavailable = 2, Invalid = 3 };

// CSteamApp::OwnershipFlags bits (Valve EAppOwnershipFlags). SteamUI's
// ShouldShowAppInLibrary() gates on OwnsLicense; without it injected apps
// never enter the library snapshot even with a synthetic PurchasedTime.
enum EAppOwnershipFlags : uint32_t {
    k_EAppOwnershipFlags_None = 0x0000,
    k_EAppOwnershipFlags_OwnsLicense = 0x0001,
    k_EAppOwnershipFlags_FreeLicense = 0x0002,
    k_EAppOwnershipFlags_LicensePermanent = 0x0800,
};
// ==============================================================================
// Steam Client Ownership & License Structures
// ==============================================================================
struct AppOwnership {
    PackageId_t PackageId;           // 0x00
    EAppReleaseState ReleaseState;   // 0x04
    AccountID_t SteamId32;           // 0x08
    AppId_t MasterSubscriptionAppID; // 0x0C
    uint32_t TrialSeconds;           // 0x10
    uint32_t ExistInPackageNums;     // 0x14
    char PurchaseCountryCode[4];     // 0x18
    uint32_t TimeStamp;              // 0x1C
    uint32_t TimeExpire;             // 0x20
    bool bOwnsLicense;               // 0x24
    bool bLicenseExpired;            // 0x25
    bool bIsPermanent;               // 0x26
    bool bLowViolence;               // 0x27
    bool bFreeLicense;               // 0x28
    bool bRegionRestricted;          // 0x29
    bool bFromFreeWeekend;           // 0x2A
    bool bLicenseLocked;             // 0x2B
    bool bLicensePending;            // 0x2C
    bool bRetailLicense;             // 0x2D
    bool bAutoGrant;                 // 0x2E
    bool bLicensePermanent;          // 0x2F
    bool bGuestPass;                 // 0x30
    bool bBorrowed;                  // 0x31
    bool bAnySiteLicense;            // 0x32
    bool bAllSiteLicenses;           // 0x33
    bool bAllActivationRequired;     // 0x34
    bool bFamilyShared;              // 0x35
};

struct PackageInfo {
    PackageId_t PackageId;            // 0x00
    int32_t ChangeNumber;             // 0x04
    uint64_t PICS_token;              // 0x08
    uint32_t BillingType;             // 0x10
    uint32_t LicenseType;             // 0x14
    EPackageStatus Status;            // 0x18
    uint8_t SHA_1_Hash[20];           // 0x1C
    void* pPackageInfoNodeBegin;      // 0x30
    void* pExtendNodeBegin;           // 0x38
    CUtlVector<AppId_t> AppIdVec;     // 0x40
    CUtlVector<DepotId_t> DepotIdVec; // 0x58
};

#pragma pack(push, 1)
struct CSteamApp {
    void** vfptr;                   // 0x00
    CGameID GameID;                 // 0x08
    AppId_t nAppID;                 // 0x10
    uint16_t _unknown1;             // 0x14
    uint16_t _unknown2;             // 0x16
    EAppReleaseState ReleaseState;  // 0x18
    uint32_t OwnershipFlags;        // 0x1C
    uint32_t AppStateFlags;         // 0x20
    uint64_t SteamID;               // 0x24
    uint32_t PurchasedTime;         // 0x2C
    uint32_t ChangeNumber;          // 0x30
    uint32_t LicenseExpirationTime; // 0x34
    AppId_t MasterSubAppID;         // 0x38
    uint32_t eProtoAppType;         // 0x3C
    AppId_t ParentAppID;            // 0x40
};
#pragma pack(pop)
// ==============================================================================
// Structure Layout Invariants (self-verifying; replaces hand-maintained offset
// tables that drifted from the real client layout — see upstream Structs.h).
// Arch-neutral invariants are derived from the structs themselves; absolute
// anchors assume a 64-bit client (OmniSteam supports 64-bit platforms only).
// ==============================================================================
#include <cstddef>
static_assert(offsetof(PackageInfo, Status) == 0x18, "PackageInfo::Status offset drifted");
static_assert(offsetof(PackageInfo, AppIdVec) == offsetof(PackageInfo, pExtendNodeBegin) + sizeof(void*),
              "PackageInfo::AppIdVec must directly follow the node pointers");
static_assert(offsetof(PackageInfo, DepotIdVec) == offsetof(PackageInfo, AppIdVec) + sizeof(CUtlVector<AppId_t>),
              "PackageInfo::DepotIdVec must directly follow AppIdVec");
static_assert(offsetof(CUtlVector<AppId_t>, m_Size) == sizeof(CUtlMemory<AppId_t>),
              "CUtlVector::m_Size must directly follow CUtlMemory (no m_pElements)");
static_assert(offsetof(AppOwnership, ExistInPackageNums) == 0x14, "AppOwnership::ExistInPackageNums offset drifted");
// Layout anchored against upstream BetterSteamTools Structs.h (their working
// client build): TimeExpire 0x20 -> bOwnsLicense 0x24 directly, no filler.
static_assert(offsetof(AppOwnership, bOwnsLicense) == 0x24, "AppOwnership::bOwnsLicense offset drifted");
static_assert(offsetof(AppOwnership, bFreeLicense) == 0x28, "AppOwnership::bFreeLicense offset drifted");
static_assert(offsetof(AppOwnership, bFamilyShared) == 0x35, "AppOwnership::bFamilyShared offset drifted");
static_assert(sizeof(void*) == 8, "OmniSteam requires a 64-bit target");
static_assert(offsetof(PackageInfo, AppIdVec) == 0x40, "PackageInfo::AppIdVec anchor drifted");
static_assert(offsetof(PackageInfo, DepotIdVec) == 0x58, "PackageInfo::DepotIdVec anchor drifted");
static_assert(sizeof(CUtlVector<AppId_t>) == 24, "CUtlVector must stay 24 bytes");
