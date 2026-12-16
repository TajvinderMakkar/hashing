# HashVault — test results

Test date: 16 December 2026, Windows 11, asli app pe (Electron + C++ engine), code se build karke.

## Short me

| Kya test hua | Result |
|---|---|
| 10 categories × 10 files = **100 files** | Saari chali |
| **2,000 hash values**, har ek independent reference se compare | **2,000 / 2,000 match** |
| Metadata, reports, Settings, Merkle permission, trace ke checks samet **total 2,603 checks** | **2,603 pass, 0 fail** |
| App ke purane automated end-to-end tests | 16 / 16 pass |
| Unit tests (Hindi translations) | 3 / 3 pass |

## Accuracy kaise check ki

App ka hash app se hi compare karna koi proof nahi hai, isliye har file ka hash app ke bahar dobara nikala gaya:

| Algorithm | Kisse compare kiya |
|---|---|
| MD5, SHA-1, SHA-256, SHA-384, SHA-512, SHA3-256, SHA3-512 | Python `hashlib` |
| CRC32 | Python `zlib` |
| xxHash32, xxHash3-64, xxHash3-128 | Python `xxhash` library |
| BLAKE3, CRC32C | Alag se likha hua Python implementation (pehle official test values pe check kiya) |

Har file New Hash Job wale engine se (11 algorithms) aur File Tools se (9 algorithms), dono raaste se hash hui.

## Formats — har category ki 10 files

| Category | 10 files | Hash match | Metadata read |
|---|---|:---:|:---:|
| Photos | 3 GPS wali JPG, 1 plain JPG, PNG, GIF, BMP, TIFF, WebP, ek photo jiska naam `.txt` kar diya | 200 / 200 | 10 / 10 |
| Videos (multimedia) | MP4, MOV, MKV, AVI, WebM, FLV, WMV, MPG, TS, 3GP | 200 / 200 | 10 / 10 |
| Audio / songs | MP3, WAV, FLAC, M4A, OGG, AAC, AC3, WMA, AMR (call), Opus (voice) | 200 / 200 | 10 / 10 |
| DVR / CCTV | 3 × DAV (Dahua, CP Plus style), Hikvision style MP4, AVI, ASF, MKV, TS, raw H.264, raw H.265 | 200 / 200 | 10 / 10 |
| Documents | 2 × PDF, DOCX, XLSX, PPTX, ODT, TXT, CSV, JSON, HTML | 200 / 200 | 10 / 10 |
| PDF | 10 PDFs, 1 page se 10 pages tak. Har PDF ka page count aur last page ka text bhi check hua | 200 / 200 | 10 / 10 |
| WhatsApp chat export | 8 × `.txt` chats, 2 × `.zip` exports | 200 / 200 | 10 / 10 |
| Applications | 5 × EXE, DLL, APK, JAR, BAT, PS1 | 200 / 200 | 10 / 10 |
| Logs | 10 × `.log` | 200 / 200 | 10 / 10 |
| Archives | 4 × ZIP, 2 × 7z, TAR, TAR.GZ, GZ, ISO | 200 / 200 | 10 / 10 |

"Metadata read" me har file pe ye check hua: size (bytes ya KB/MB), creation time (Windows se match), owner (Windows se match), location (folder). GPS wali teeno photos ka GPS ek alag program (Pillow) se match hua.

## Requirements ke checks

| Requirement | Result |
|---|:---:|
| Report me metadata: created time, owner, location, GPS, size, camera | ✅ |
| Report me user name ki jagah MAC address | ✅ |
| 4 digits se zyada bytes ho to KB / MB | ✅ |
| PDF me sirf select kiye hue algorithms ke hash | ✅ |
| Bina permission Merkle root nahi (tool, block hashing, export — teeno jagah) | ✅ |
| Settings me allow karne ke baad Merkle chalta hai | ✅ |
| Default SHA-256 + SHA-512 + MD5 | ✅ |
| Algorithm pe click karke change | ✅ |
| Settings me badla hua default, app restart ke baad bhi wahi | ✅ |
| Metadata Settings se off karo to report me nahi aata | ✅ |
| Report ka hash (`.sha256` file) | ✅ |
| Report ID: name - year - month binary me - MAC - day/time | ✅ |
| Har report ka ID alag, same second me bani ho tab bhi | ✅ |
| Trace: asli report → `GENUINE`, kis computer pe bani | ✅ |
| Trace: report me chhota sa edit → pakda gaya | ✅ |
| CSV, JSON, DFXML export bhi trace hote hai | ✅ |
| Watermark (PDF khol ke dekha, har page pe) | ✅ |

## Famous DVRs kis format me export karte hai

Ye vendor guides aur support pages se hai. **Exact options model aur firmware ke hisaab se badalte hai.**

| Brand | Aam export formats | Source |
|---|---|---|
| Hikvision | MP4, AVI, ya native format; VS Player se convert | [Hikvision support](https://supportusa.hikvision.com/support/solutions/articles/17000131005-how-do-i-convert-my-exported-clips-to-a-different-format-), [export guide](https://www.securitywholesalers.com.au/guides/technical-support-guides/hikvision/export-footage-hikvision-nvr/) |
| Dahua | DAV (native), MP4; SmartPSS se ASF, AVI bhi | [export guide](https://www.securitywholesalers.com.au/guides/technical-support-guides/dahua/export-footage-dahua-nvr/), [SmartPSS guide](https://knowledge.ic.plus/dahua-smartpss-how-to-backup-video) |
| CP Plus | Zyaadatar Dahua jaisa: DAV, MP4, AVI | CP Plus ki official documentation se confirm **nahi** hua; apne model pe check karein |
| Uniview | USB pe MP4 (default), disc pe TS | [Uniview backup guide](https://global.uniview.com/de/res/201907/03/20190703_1730433_How%20to%20backup%20Recording%20&%20image_852034_168459_0.pdf) |

HashVault inme se kisi bhi file ka hash nikal sakta hai, kyunki hash file ke bytes se banta hai. Camera channel aur DVR clock ka time `.dav` files se padha jaata hai.

## Jo test NAHI hua

- **Asli DVR se nikli hui files.** DVR category ki files banaye hue samples hai. Court me use karne se pehle apne DVR ki 2-3 asli export files chala ke dekho.
- **Asli WhatsApp export.** Chats bhi sample hai (Android aur iPhone style me).
- HEIC photos, RAR, password-protected files, bohot badi files har format me.
- **Install / uninstall steps.** Ye saare 2,603 checks packaged app (jo installer ke andar jaati hai) pe bhi chalaye gaye: 2,603 pass. Lekin installer ka apna install → uninstall test nahi chala, kyunki is PC pe HashVault pehle se installed tha.

## "100% accurate" ka matlab

- **Hash**: exact hai, upar 2,000 me se 2,000 match.
- **Metadata**: app wahi dikhata hai jo file me ya Windows me likha hai. Agar kisi ne pehle hi date ya GPS edit kar diya, ya WhatsApp ne photo bhejte time GPS hata diya, to app asli value nahi bata sakta.
- **Owner / created on this disk**: is computer ka hai. File copy karne pe created time copy wala ho jaata hai, aur owner copy karne wala user.
- **MAC address**: us computer ka jisne report banayi. MAC software se badla ja sakta hai.
