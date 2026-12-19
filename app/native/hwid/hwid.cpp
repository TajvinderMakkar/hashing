#define NAPI_VERSION 8
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <node_api.h>
#include <winsock2.h>
#include <iphlpapi.h>
#include <windows.h>
#include <winioctl.h>
#include <bcrypt.h>
#include <delayimp.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <string>
#include <vector>

#pragma comment(lib, "iphlpapi.lib")
#pragma comment(lib, "bcrypt.lib")

// Delay-load hook so a single .node binary works in node.exe, electron.exe, and HashVault.exe.
static FARPROC WINAPI LoadExeHook(unsigned int event, DelayLoadInfo* info) {
  if (event != dliNotePreLoadLibrary) return nullptr;
  if (_stricmp(info->szDll, "node.exe") != 0) return nullptr;
  return reinterpret_cast<FARPROC>(GetModuleHandleW(nullptr));
}
extern "C" const PfnDliHook __pfnDliNotifyHook2 = LoadExeHook;

namespace {

// Compile-time XOR-masked secrets so raw key material never appears as plaintext in binary strings.
template <size_t N>
struct MaskedSecret {
  unsigned char data[N]{};
  unsigned char key{};
  constexpr MaskedSecret(const char (&src)[N], unsigned char k) : key(k) {
    for (size_t i = 0; i < N; ++i) {
      data[i] = static_cast<unsigned char>(src[i]) ^ static_cast<unsigned char>(k + (i * 17u));
    }
  }
  std::string reveal() const {
    std::string out(N > 0 ? N - 1 : 0, '\0');
    for (size_t i = 0; i + 1 < N; ++i) {
      out[i] = static_cast<char>(data[i] ^ static_cast<unsigned char>(key + (i * 17u)));
    }
    return out;
  }
};

void ScrubString(std::string& s) {
  if (!s.empty()) SecureZeroMemory(s.data(), s.size());
  s.clear();
}

void ScrubVec(std::vector<unsigned char>& v) {
  if (!v.empty()) SecureZeroMemory(v.data(), v.size());
  v.clear();
}

bool IsNativeDebuggerActive() {
  if (::IsDebuggerPresent()) return true;
  BOOL remote = FALSE;
  if (::CheckRemoteDebuggerPresent(::GetCurrentProcess(), &remote) && remote) return true;
  return false;
}

constexpr auto kNativeSaltEnc = MaskedSecret("hv-hwid-v1-9c4e7b2a8f10d3e6", 0x3C);
constexpr auto kPortableKeySeedEnc = MaskedSecret("hv-lic-env-v2-5a91f3c8d04e72b6a19c3f8e4d70b219", 0x5A);
constexpr auto kLocalSealSaltEnc = MaskedSecret("hv-local-seal-v2-3e8a19c4f720d5b8", 0x71);
constexpr auto kPortableAadEnc = MaskedSecret("HV-LIC-PORTABLE-V2", 0xA3);
constexpr auto kLocalAadEnc = MaskedSecret("HV-LIC-LOCAL-V2", 0x94);

std::string ToHexLower(const unsigned char* data, size_t len) {
  static constexpr char kHex[] = "0123456789abcdef";
  std::string out;
  out.reserve(len * 2);
  for (size_t i = 0; i < len; ++i) {
    out.push_back(kHex[(data[i] >> 4) & 0x0F]);
    out.push_back(kHex[data[i] & 0x0F]);
  }
  return out;
}

std::string ToHexUpper(const unsigned char* data, size_t len) {
  static constexpr char kHex[] = "0123456789ABCDEF";
  std::string out;
  out.reserve(len * 2);
  for (size_t i = 0; i < len; ++i) {
    out.push_back(kHex[(data[i] >> 4) & 0x0F]);
    out.push_back(kHex[data[i] & 0x0F]);
  }
  return out;
}

std::string Base64Encode(const unsigned char* data, size_t len) {
  static constexpr char kB64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  out.reserve(((len + 2) / 3) * 4);
  for (size_t i = 0; i < len; i += 3) {
    uint32_t v = static_cast<uint32_t>(data[i]) << 16;
    if (i + 1 < len) v |= static_cast<uint32_t>(data[i + 1]) << 8;
    if (i + 2 < len) v |= static_cast<uint32_t>(data[i + 2]);
    out.push_back(kB64[(v >> 18) & 0x3F]);
    out.push_back(kB64[(v >> 12) & 0x3F]);
    out.push_back(i + 1 < len ? kB64[(v >> 6) & 0x3F] : '=');
    out.push_back(i + 2 < len ? kB64[v & 0x3F] : '=');
  }
  return out;
}

bool Base64Decode(const std::string& in, std::vector<unsigned char>& out) {
  static const int kDec[256] = {
      -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
      -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
      -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,62,-1,-1,-1,63,
      52,53,54,55,56,57,58,59,60,61,-1,-1,-1,-2,-1,-1,
      -1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9,10,11,12,13,14,
      15,16,17,18,19,20,21,22,23,24,25,-1,-1,-1,-1,-1,
      -1,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,
      41,42,43,44,45,46,47,48,49,50,51,-1,-1,-1,-1,-1,
      -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
      -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
      -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
      -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
      -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
      -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
      -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
      -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1
  };
  out.clear();
  uint32_t val = 0;
  int bits = -8;
  for (unsigned char c : in) {
    if (std::isspace(c)) continue;
    int d = kDec[c];
    if (d == -1) return false;
    if (d == -2) break;
    val = (val << 6) + static_cast<uint32_t>(d);
    bits += 6;
    if (bits >= 0) {
      out.push_back(static_cast<unsigned char>((val >> bits) & 0xFF));
      bits -= 8;
    }
  }
  return true;
}

std::string TrimAscii(const std::string& s) {
  size_t b = 0;
  while (b < s.size() && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
  size_t e = s.size();
  while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
  return s.substr(b, e - b);
}

std::string LowerWideToAscii(const wchar_t* ws) {
  if (!ws) return "";
  std::string out;
  for (; *ws; ++ws) {
    wchar_t c = *ws;
    if (c >= L'A' && c <= L'Z') out.push_back(static_cast<char>(c - L'A' + L'a'));
    else if (c < 128) out.push_back(static_cast<char>(c));
    else out.push_back('?');
  }
  return out;
}

bool ContainsAny(const std::string& hay, const std::vector<const char*>& needles) {
  for (const char* n : needles) {
    if (hay.find(n) != std::string::npos) return true;
  }
  return false;
}

bool Sha256Raw(const std::string& msg, std::vector<unsigned char>& outDigest) {
  BCRYPT_ALG_HANDLE alg = nullptr;
  BCRYPT_HASH_HANDLE hash = nullptr;
  if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) return false;
  DWORD objLen = 0, cbData = 0;
  bool ok = false;
  if (BCryptGetProperty(alg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&objLen), sizeof(objLen), &cbData, 0) == 0) {
    std::vector<unsigned char> obj(objLen);
    outDigest.resize(32);
    if (BCryptCreateHash(alg, &hash, obj.data(), objLen, nullptr, 0, 0) == 0) {
      if (BCryptHashData(hash, reinterpret_cast<PUCHAR>(const_cast<char*>(msg.data())), static_cast<ULONG>(msg.size()), 0) == 0 &&
          BCryptFinishHash(hash, outDigest.data(), 32, 0) == 0) {
        ok = true;
      }
      BCryptDestroyHash(hash);
    }
  }
  BCryptCloseAlgorithmProvider(alg, 0);
  return ok;
}

bool HmacSha256Raw(const std::string& key, const std::string& msg, std::vector<unsigned char>& outDigest) {
  BCRYPT_ALG_HANDLE alg = nullptr;
  BCRYPT_HASH_HANDLE hash = nullptr;
  if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG) != 0) {
    return false;
  }
  DWORD objLen = 0, cbData = 0;
  bool ok = false;
  if (BCryptGetProperty(alg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&objLen), sizeof(objLen), &cbData, 0) == 0) {
    std::vector<unsigned char> obj(objLen);
    outDigest.resize(32);
    if (BCryptCreateHash(
            alg, &hash, obj.data(), objLen,
            reinterpret_cast<PUCHAR>(const_cast<char*>(key.data())),
            static_cast<ULONG>(key.size()), 0) == 0) {
      if (BCryptHashData(
              hash,
              reinterpret_cast<PUCHAR>(const_cast<char*>(msg.data())),
              static_cast<ULONG>(msg.size()), 0) == 0 &&
          BCryptFinishHash(hash, outDigest.data(), 32, 0) == 0) {
        ok = true;
      }
      BCryptDestroyHash(hash);
    }
  }
  BCryptCloseAlgorithmProvider(alg, 0);
  return ok;
}

bool HmacSha256Hex(const std::string& key, const std::string& msg, std::string& outHex) {
  std::vector<unsigned char> dig;
  if (!HmacSha256Raw(key, msg, dig)) return false;
  outHex = ToHexLower(dig.data(), dig.size());
  return true;
}

bool Aes256GcmEncrypt(
    const std::vector<unsigned char>& key,
    const std::string& aad,
    const std::string& plaintext,
    std::vector<unsigned char>& outIv,
    std::vector<unsigned char>& outTag,
    std::vector<unsigned char>& outCt) {
  if (key.size() != 32) return false;
  outIv.resize(12);
  if (BCryptGenRandom(nullptr, outIv.data(), 12, BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) return false;

  BCRYPT_ALG_HANDLE alg = nullptr;
  BCRYPT_KEY_HANDLE hKey = nullptr;
  if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_AES_ALGORITHM, nullptr, 0) != 0) return false;
  bool ok = false;
  if (BCryptSetProperty(
          alg, BCRYPT_CHAINING_MODE,
          reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(BCRYPT_CHAIN_MODE_GCM)),
          sizeof(BCRYPT_CHAIN_MODE_GCM), 0) == 0 &&
      BCryptGenerateSymmetricKey(alg, &hKey, nullptr, 0, const_cast<PUCHAR>(key.data()), 32, 0) == 0) {
    outTag.resize(16);
    outCt.resize(plaintext.size());
    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO authInfo;
    BCRYPT_INIT_AUTH_MODE_INFO(authInfo);
    authInfo.pbNonce = outIv.data();
    authInfo.cbNonce = static_cast<ULONG>(outIv.size());
    authInfo.pbAuthData = reinterpret_cast<PUCHAR>(const_cast<char*>(aad.data()));
    authInfo.cbAuthData = static_cast<ULONG>(aad.size());
    authInfo.pbTag = outTag.data();
    authInfo.cbTag = static_cast<ULONG>(outTag.size());
    ULONG res = 0;
    if (BCryptEncrypt(
            hKey,
            reinterpret_cast<PUCHAR>(const_cast<char*>(plaintext.data())),
            static_cast<ULONG>(plaintext.size()),
            &authInfo, nullptr, 0,
            outCt.empty() ? nullptr : outCt.data(),
            static_cast<ULONG>(outCt.size()), &res, 0) == 0) {
      outCt.resize(res);
      ok = true;
    }
    BCryptDestroyKey(hKey);
  }
  BCryptCloseAlgorithmProvider(alg, 0);
  return ok;
}

bool Aes256GcmDecrypt(
    const std::vector<unsigned char>& key,
    const std::string& aad,
    const std::vector<unsigned char>& iv,
    const std::vector<unsigned char>& tag,
    const std::vector<unsigned char>& ct,
    std::string& outPlaintext) {
  if (key.size() != 32 || iv.size() != 12 || tag.size() != 16) return false;
  BCRYPT_ALG_HANDLE alg = nullptr;
  BCRYPT_KEY_HANDLE hKey = nullptr;
  if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_AES_ALGORITHM, nullptr, 0) != 0) return false;
  bool ok = false;
  if (BCryptSetProperty(
          alg, BCRYPT_CHAINING_MODE,
          reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(BCRYPT_CHAIN_MODE_GCM)),
          sizeof(BCRYPT_CHAIN_MODE_GCM), 0) == 0 &&
      BCryptGenerateSymmetricKey(alg, &hKey, nullptr, 0, const_cast<PUCHAR>(key.data()), 32, 0) == 0) {
    std::vector<unsigned char> pt(ct.size());
    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO authInfo;
    BCRYPT_INIT_AUTH_MODE_INFO(authInfo);
    authInfo.pbNonce = const_cast<PUCHAR>(iv.data());
    authInfo.cbNonce = static_cast<ULONG>(iv.size());
    authInfo.pbAuthData = reinterpret_cast<PUCHAR>(const_cast<char*>(aad.data()));
    authInfo.cbAuthData = static_cast<ULONG>(aad.size());
    authInfo.pbTag = const_cast<PUCHAR>(tag.data());
    authInfo.cbTag = static_cast<ULONG>(tag.size());
    ULONG res = 0;
    if (BCryptDecrypt(
            hKey,
            ct.empty() ? nullptr : const_cast<PUCHAR>(ct.data()),
            static_cast<ULONG>(ct.size()),
            &authInfo, nullptr, 0,
            pt.empty() ? nullptr : pt.data(),
            static_cast<ULONG>(pt.size()), &res, 0) == 0) {
      outPlaintext.assign(reinterpret_cast<const char*>(pt.data()), res);
      ok = true;
    }
    BCryptDestroyKey(hKey);
  }
  BCryptCloseAlgorithmProvider(alg, 0);
  return ok;
}

bool ReadPhysicalDriveSerial(DWORD diskNumber, bool allowUsb, std::string& outSerial) {
  wchar_t path[64];
  _snwprintf_s(path, _countof(path), _TRUNCATE, L"\\\\.\\PhysicalDrive%lu", diskNumber);
  HANDLE h = CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
  if (h == INVALID_HANDLE_VALUE) return false;

  STORAGE_PROPERTY_QUERY q{};
  q.PropertyId = StorageDeviceProperty;
  q.QueryType = PropertyStandardQuery;
  std::vector<unsigned char> buf(4096);
  DWORD bytes = 0;
  bool ok = false;
  if (DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof(q), buf.data(), static_cast<DWORD>(buf.size()), &bytes, nullptr) &&
      bytes >= sizeof(STORAGE_DEVICE_DESCRIPTOR)) {
    const auto* desc = reinterpret_cast<const STORAGE_DEVICE_DESCRIPTOR*>(buf.data());
    const bool isUsbOrVirtual =
        desc->BusType == BusTypeUsb ||
        desc->BusType == BusTypeVirtual ||
        desc->BusType == BusTypeFileBackedVirtual ||
        desc->RemovableMedia;
    if ((allowUsb || !isUsbOrVirtual) && desc->SerialNumberOffset > 0 && desc->SerialNumberOffset < bytes) {
      const char* raw = reinterpret_cast<const char*>(buf.data() + desc->SerialNumberOffset);
      size_t maxLen = bytes - desc->SerialNumberOffset;
      size_t len = strnlen(raw, maxLen);
      std::string sn = TrimAscii(std::string(raw, len));
      if (!sn.empty()) {
        outSerial = sn;
        ok = true;
      }
    }
  }
  CloseHandle(h);
  return ok;
}

// Binds to the OS boot drive(s) so plugging/unplugging external forensic evidence drives never breaks the license.
std::string GetSystemDiskSerial() {
  wchar_t winDir[MAX_PATH]{};
  std::vector<std::string> serials;
  if (GetWindowsDirectoryW(winDir, MAX_PATH) >= 2 && winDir[1] == L':') {
    wchar_t volPath[16];
    _snwprintf_s(volPath, _countof(volPath), _TRUNCATE, L"\\\\.\\%c:", winDir[0]);
    HANDLE hv = CreateFileW(volPath, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (hv != INVALID_HANDLE_VALUE) {
      std::vector<unsigned char> extBuf(4096);
      DWORD bytes = 0;
      if (DeviceIoControl(hv, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, nullptr, 0, extBuf.data(), static_cast<DWORD>(extBuf.size()), &bytes, nullptr) &&
          bytes >= sizeof(VOLUME_DISK_EXTENTS)) {
        const auto* ext = reinterpret_cast<const VOLUME_DISK_EXTENTS*>(extBuf.data());
        for (DWORD i = 0; i < ext->NumberOfDiskExtents; ++i) {
          std::string sn;
          if (ReadPhysicalDriveSerial(ext->Extents[i].DiskNumber, true, sn)) {
            serials.push_back(sn);
          }
        }
      }
      CloseHandle(hv);
    }
  }

  if (serials.empty()) {
    for (DWORD i = 0; i < 16; ++i) {
      std::string sn;
      if (ReadPhysicalDriveSerial(i, false, sn)) {
        serials.push_back(sn);
        break;
      }
    }
  }

  std::sort(serials.begin(), serials.end());
  serials.erase(std::unique(serials.begin(), serials.end()), serials.end());
  std::string joined;
  for (size_t i = 0; i < serials.size(); ++i) {
    if (i > 0) joined.push_back('|');
    joined += serials[i];
  }
  return joined;
}

std::vector<std::string> GetPhysicalMacs() {
  static const std::vector<const char*> kVirtualKeywords = {
      "virtual", "vmware", "hyper-v", "vethernet", "vbox", "parallels",
      "tap-", "wintun", "wireguard", "openvpn", "zerotier", "tailscale",
      "npcap", "bluetooth", "wsl", "loopback", "km-test", "wan miniport",
      "teredo", "isatap", "6to4", "ras async", "vpn"
  };
  static const std::vector<const char*> kVirtualOuis = {
      "00155D", "080027", "0A0027", "001C42", "005056", "000569", "000C29", "ACDE48", "000000"
  };

  ULONG size = 32768;
  std::vector<unsigned char> buf(size);
  auto* addrs = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data());
  ULONG rc = GetAdaptersAddresses(
      AF_UNSPEC,
      GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
      nullptr, addrs, &size);
  if (rc == ERROR_BUFFER_OVERFLOW) {
    buf.resize(size);
    addrs = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data());
    rc = GetAdaptersAddresses(
        AF_UNSPEC,
        GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
        nullptr, addrs, &size);
  }
  if (rc != NO_ERROR) return {};

  std::vector<std::string> out;
  for (auto* a = addrs; a; a = a->Next) {
    if (a->IfType != IF_TYPE_ETHERNET_CSMACD && a->IfType != IF_TYPE_IEEE80211) continue;
    if (a->PhysicalAddressLength != 6) continue;
    if (a->PhysicalAddress[0] & 0x03) continue;
    bool allZero = true;
    for (int i = 0; i < 6; ++i) {
      if (a->PhysicalAddress[i] != 0) {
        allZero = false;
        break;
      }
    }
    if (allZero) continue;

    std::string desc = LowerWideToAscii(a->Description);
    std::string name = LowerWideToAscii(a->FriendlyName);
    if (ContainsAny(desc, kVirtualKeywords) || ContainsAny(name, kVirtualKeywords)) continue;

    std::string mac = ToHexUpper(a->PhysicalAddress, 6);
    std::string oui = mac.substr(0, 6);
    bool virtualOui = false;
    for (const char* v : kVirtualOuis) {
      if (oui == v) {
        virtualOui = true;
        break;
      }
    }
    if (virtualOui) continue;
    out.push_back(mac);
  }
  std::sort(out.begin(), out.end());
  out.erase(std::unique(out.begin(), out.end()), out.end());
  if (out.size() > 3) out.resize(3);
  return out;
}

std::string GetNapiString(napi_env env, napi_value val) {
  napi_valuetype vt = napi_undefined;
  if (napi_typeof(env, val, &vt) != napi_ok || vt != napi_string) return "";
  size_t len = 0;
  napi_get_value_string_utf8(env, val, nullptr, 0, &len);
  std::string out(len, '\0');
  if (len > 0) napi_get_value_string_utf8(env, val, out.data(), len + 1, &len);
  return out;
}

void SetPropStr(napi_env env, napi_value obj, const char* key, const std::string& val) {
  napi_value v;
  napi_create_string_utf8(env, val.c_str(), val.size(), &v);
  napi_set_named_property(env, obj, key, v);
}

void SetPropBool(napi_env env, napi_value obj, const char* key, bool val) {
  napi_value v;
  napi_get_boolean(env, val, &v);
  napi_set_named_property(env, obj, key, v);
}

void SetPropInt(napi_env env, napi_value obj, const char* key, int32_t val) {
  napi_value v;
  napi_create_int32(env, val, &v);
  napi_set_named_property(env, obj, key, v);
}

struct Snapshot {
  std::string ssdH;
  std::vector<std::string> macH;
  std::string hwid;
  bool ssdPresent = false;
  int macCount = 0;
};

Snapshot CaptureSnapshot() {
  Snapshot s;
  std::string ssd = GetSystemDiskSerial();
  std::vector<std::string> macs = GetPhysicalMacs();
  s.ssdPresent = !ssd.empty();
  s.macCount = static_cast<int>(macs.size());

  std::string nativeSalt = kNativeSaltEnc.reveal();
  if (!ssd.empty()) {
    HmacSha256Hex(nativeSalt, "ssd:" + ssd, s.ssdH);
  }
  for (const auto& m : macs) {
    std::string mh;
    if (HmacSha256Hex(nativeSalt, "mac:" + m, mh)) {
      s.macH.push_back(mh);
    }
  }
  std::string composite = s.ssdH + "|";
  for (size_t i = 0; i < s.macH.size(); ++i) {
    if (i > 0) composite.push_back(',');
    composite += s.macH[i];
  }
  HmacSha256Hex(nativeSalt, "hwid:" + composite, s.hwid);
  ScrubString(nativeSalt);
  ScrubString(ssd);
  return s;
}

napi_value JsSnapshot(napi_env env, napi_callback_info) {
  Snapshot s = CaptureSnapshot();
  napi_value obj;
  napi_create_object(env, &obj);
  SetPropStr(env, obj, "ssdH", s.ssdH);
  SetPropStr(env, obj, "hwid", s.hwid);
  SetPropBool(env, obj, "ssdPresent", s.ssdPresent);
  SetPropInt(env, obj, "macCount", s.macCount);

  napi_value arr;
  napi_create_array_with_length(env, s.macH.size(), &arr);
  for (size_t i = 0; i < s.macH.size(); ++i) {
    napi_value v;
    napi_create_string_utf8(env, s.macH[i].c_str(), s.macH[i].size(), &v);
    napi_set_element(env, arr, static_cast<uint32_t>(i), v);
  }
  napi_set_named_property(env, obj, "macH", arr);
  return obj;
}

napi_value JsStrictCheck(napi_env env, napi_callback_info info) {
  size_t argc = 3;
  napi_value args[3]{};
  napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);

  napi_value res;
  napi_create_object(env, &res);

  if (argc < 2 || IsNativeDebuggerActive()) {
    SetPropBool(env, res, "ok", false);
    SetPropStr(env, res, "code", "CORRUPT");
    return res;
  }

  std::string licSsdH = GetNapiString(env, args[0]);
  std::vector<std::string> licMacH;
  bool isArr = false;
  if (napi_is_array(env, args[1], &isArr) == napi_ok && isArr) {
    uint32_t len = 0;
    napi_get_array_length(env, args[1], &len);
    for (uint32_t i = 0; i < len && i < 16; ++i) {
      napi_value item;
      napi_get_element(env, args[1], i, &item);
      std::string s = GetNapiString(env, item);
      if (!s.empty()) licMacH.push_back(s);
    }
  }

  Snapshot cur = CaptureSnapshot();
  if (!cur.ssdPresent || licSsdH.empty() || licSsdH != cur.ssdH) {
    SetPropBool(env, res, "ok", false);
    SetPropStr(env, res, "code", "SSD_CHANGED");
    return res;
  }

  bool macMatched = false;
  for (const auto& lm : licMacH) {
    if (std::find(cur.macH.begin(), cur.macH.end(), lm) != cur.macH.end()) {
      macMatched = true;
      break;
    }
  }
  if (!macMatched) {
    SetPropBool(env, res, "ok", false);
    SetPropStr(env, res, "code", "MAC_CHANGED");
    return res;
  }

  SetPropBool(env, res, "ok", true);
  SetPropStr(env, res, "code", "OK");
  return res;
}

napi_value JsHasFeature(napi_env env, napi_callback_info info) {
  size_t argc = 2;
  napi_value args[2]{};
  napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
  bool found = false;
  if (argc >= 2) {
    bool isArr = false;
    std::string target = GetNapiString(env, args[1]);
    if (!target.empty() && napi_is_array(env, args[0], &isArr) == napi_ok && isArr) {
      uint32_t len = 0;
      napi_get_array_length(env, args[0], &len);
      for (uint32_t i = 0; i < len && i < 64; ++i) {
        napi_value item;
        napi_get_element(env, args[0], i, &item);
        std::string f = GetNapiString(env, item);
        if (f == "*" || f == target) {
          found = true;
          break;
        }
      }
    }
  }
  napi_value out;
  napi_get_boolean(env, found, &out);
  return out;
}

napi_value JsDiagnostics(napi_env env, napi_callback_info) {
  Snapshot s = CaptureSnapshot();
  napi_value obj;
  napi_create_object(env, &obj);
  SetPropBool(env, obj, "ssdPresent", s.ssdPresent);
  SetPropInt(env, obj, "macCount", s.macCount);
  SetPropBool(env, obj, "native", true);
  return obj;
}

napi_value JsOpenPortable(napi_env env, napi_callback_info info) {
  size_t argc = 3;
  napi_value args[3]{};
  napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
  napi_value nullVal;
  napi_get_null(env, &nullVal);
  if (argc < 3 || IsNativeDebuggerActive()) return nullVal;

  std::vector<unsigned char> iv, tag, ct, key;
  std::string seed = kPortableKeySeedEnc.reveal();
  std::string aad = kPortableAadEnc.reveal();
  bool okDecode = Base64Decode(GetNapiString(env, args[0]), iv) &&
                  Base64Decode(GetNapiString(env, args[1]), tag) &&
                  Base64Decode(GetNapiString(env, args[2]), ct) &&
                  Sha256Raw(seed, key);
  ScrubString(seed);
  if (!okDecode) {
    ScrubString(aad);
    ScrubVec(key);
    return nullVal;
  }
  std::string pt;
  bool okDec = Aes256GcmDecrypt(key, aad, iv, tag, ct, pt);
  ScrubString(aad);
  ScrubVec(key);
  if (!okDec) return nullVal;

  napi_value out;
  napi_create_string_utf8(env, pt.c_str(), pt.size(), &out);
  ScrubString(pt);
  return out;
}

napi_value JsSealLocal(napi_env env, napi_callback_info info) {
  size_t argc = 1;
  napi_value args[1]{};
  napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
  napi_value nullVal;
  napi_get_null(env, &nullVal);
  if (argc < 1 || IsNativeDebuggerActive()) return nullVal;

  Snapshot snap = CaptureSnapshot();
  if (!snap.ssdPresent) return nullVal;

  std::vector<unsigned char> key, iv, tag, ct;
  std::string salt = kLocalSealSaltEnc.reveal();
  std::string aad = kLocalAadEnc.reveal();
  bool okKey = HmacSha256Raw(salt, "local:" + snap.ssdH, key);
  ScrubString(salt);
  if (!okKey || !Aes256GcmEncrypt(key, aad, GetNapiString(env, args[0]), iv, tag, ct)) {
    ScrubString(aad);
    ScrubVec(key);
    return nullVal;
  }
  ScrubString(aad);
  ScrubVec(key);

  napi_value obj;
  napi_create_object(env, &obj);
  SetPropStr(env, obj, "iv", Base64Encode(iv.data(), iv.size()));
  SetPropStr(env, obj, "tag", Base64Encode(tag.data(), tag.size()));
  SetPropStr(env, obj, "ct", Base64Encode(ct.data(), ct.size()));
  return obj;
}

napi_value JsOpenLocal(napi_env env, napi_callback_info info) {
  size_t argc = 3;
  napi_value args[3]{};
  napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
  napi_value nullVal;
  napi_get_null(env, &nullVal);
  if (argc < 3 || IsNativeDebuggerActive()) return nullVal;

  Snapshot snap = CaptureSnapshot();
  if (!snap.ssdPresent) return nullVal;

  std::vector<unsigned char> iv, tag, ct, key;
  std::string salt = kLocalSealSaltEnc.reveal();
  std::string aad = kLocalAadEnc.reveal();
  bool okKey = Base64Decode(GetNapiString(env, args[0]), iv) &&
               Base64Decode(GetNapiString(env, args[1]), tag) &&
               Base64Decode(GetNapiString(env, args[2]), ct) &&
               HmacSha256Raw(salt, "local:" + snap.ssdH, key);
  ScrubString(salt);
  if (!okKey) {
    ScrubString(aad);
    ScrubVec(key);
    return nullVal;
  }
  std::string pt;
  bool okDec = Aes256GcmDecrypt(key, aad, iv, tag, ct, pt);
  ScrubString(aad);
  ScrubVec(key);
  if (!okDec) return nullVal;

  napi_value out;
  napi_create_string_utf8(env, pt.c_str(), pt.size(), &out);
  ScrubString(pt);
  return out;
}

napi_value Init(napi_env env, napi_value exports) {
  auto addFn = [&](const char* name, napi_callback cb) {
    napi_value fn;
    napi_create_function(env, name, NAPI_AUTO_LENGTH, cb, nullptr, &fn);
    napi_set_named_property(env, exports, name, fn);
  };
  addFn("snapshot", JsSnapshot);
  addFn("strictCheck", JsStrictCheck);
  addFn("hasFeature", JsHasFeature);
  addFn("diagnostics", JsDiagnostics);
  addFn("openPortable", JsOpenPortable);
  addFn("sealLocal", JsSealLocal);
  addFn("openLocal", JsOpenLocal);
  return exports;
}

}  // namespace

NAPI_MODULE(NODE_GYP_MODULE_NAME, Init)
