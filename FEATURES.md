# HashVault — saare features

HashVault ek Windows desktop app hai: files, folders, photos, videos aur documents ko hash, verify, compare aur inspect karne ke liye. Sab kuch isi computer pe chalta hai, koi file internet pe nahi jaati.

HashXX (`Documents\hashing`) ke features isme **File Tools** screen me add kiye gaye hain. Kya test hua aur result kya aaya: [TEST_RESULTS.md](TEST_RESULTS.md).

## Contents

1. [App kaise chalaye](#1-app-kaise-chalaye)
2. [Screen layout](#2-screen-layout)
3. [Dashboard](#3-dashboard)
4. [New Hash Job](#4-new-hash-job)
5. [Verify / Compare](#5-verify--compare)
6. [Results View](#6-results-view)
7. [Image Analysis](#7-image-analysis)
8. [Video Analysis](#8-video-analysis)
9. [File Tools (HashXX ke features)](#9-file-tools-hashxx-ke-features)
10. [Batch Jobs](#10-batch-jobs)
11. [Cases & Evidence](#11-cases--evidence)
12. [Reports](#12-reports)
13. [Hash Libraries](#13-hash-libraries)
14. [Audit Log](#14-audit-log)
15. [Settings](#15-settings)
16. [Saare algorithms ek jagah](#16-saare-algorithms-ek-jagah)
17. [Command line](#17-command-line)
18. [Andar se kaise bana hai](#18-andar-se-kaise-bana-hai)
19. [Data kaha save hota hai](#19-data-kaha-save-hota-hai)
20. [Limits — jo dhyaan me rakhna hai](#20-limits--jo-dhyaan-me-rakhna-hai)
21. [Kaunsa kaam kaha karein](#21-kaunsa-kaam-kaha-karein)

---

## 1. App kaise chalaye

Code se (File Tools ke saath):

```powershell
cd C:\Users\tmakk\Downloads\Hashing\Hashing\app
```

```powershell
npm run build
```

```powershell
npm start
```

Installer: `app\release\HashVault-Setup-0.1.0-x64.exe` (16 December 2026 ka, saare features ke saath). Engine ka code badlo to naya installer `.\build.ps1` se banta hai, jisko vcpkg chahiye.

## 2. Screen layout

| Part | Kya hai |
|---|---|
| Sidebar (left) | Saari screens ke links, hide bhi hota hai |
| Case selector (top) | Naya kaam kis case me save ho, ya "Quick Verification (No Case)" |
| Simple / Expert Mode | Simple = guided 3-step flow, Expert = pura algorithm control |
| Language | English ya हिन्दी |
| Text size | 100%, 125%, 150%, 175% |
| Theme | Light, Dark, High Contrast |
| Help | 4-step tour |
| Status bar (bottom) | Engine ready hai ya nahi, CPU %, GPU, queue, OpenSSL version |

## 3. Dashboard

- Aaj kitne jobs chale, kitni files aur kitna data hash hua
- Unacknowledged mismatches aur pending review
- Chal rahe jobs
- Common kaamo ke shortcuts

## 4. New Hash Job

Main hashing screen, C++ engine pe chalti hai.

- **Files & Folders**: browse ya drag-drop, sub-folders ke saath
- **Text**: koi text type karke uska hash
- **Hashing algorithm**: default SHA-256 + SHA-512 + MD5 (Settings se badalta hai). Kisi algorithm pe click karke isi screen pe bhi change hota hai
- Ek hi read me kai algorithms
- **HMAC**-SHA-256 / SHA-512 (key ke saath)
- **Folder filters**: include / exclude, hidden aur system files
- **Archives ke andar** ki files ka hash, bina extract kiye (ZIP, ISO wagera)
- **Piecewise hashing** Merkle root ke saath (badi file ko blocks me) — pehle Settings me Merkle allow karna padta hai
- **Cache**: jo file badli nahi, wo dobara hash nahi hoti
- **Compare with history**: pichle job se compare. Content badla par size aur time same ho to mismatch flag hota hai
- **Pause, Resume, Cancel**; app band ho jaye to job restart ke baad resume
- **TLSH** similarity hash (milti-julti files ke liye)

## 5. Verify / Compare

- Ek file ko expected hash se check karo — MATCH ya MISMATCH
- Checksum file se pura folder verify karo: `sha256sum` / `md5sum`, BSD style, `hashdeep`, CSV
- Missing, changed, new aur moved files alag dikhti hain
- Do files ya do folders compare karo
- Do files me byte difference aur TLSH distance ("very similar", "similar", ...)
- Do images ya do videos ka detailed compare

## 6. Results View

- Har job ke results, file-wise status ke saath
- Kisi row pe click = pura record (saare digests, details)
- Hash copy karna, mismatch acknowledge karna
- Export: **CSV, JSON, checksum file, DFXML**
- **PDF integrity report**: watermark, report ID, MAC address, har file ka metadata, aur sirf select kiye hue algorithms ke hash

## 7. Image Analysis

- **Pixel hash**: metadata badalne ya lossless re-save se nahi badalta
- **Metadata hash**: EXIF, XMP, ICC, text blocks ka
- **Perceptual hashes**: aHash, dHash, pHash, wHash, PDQ
- **Duplicate aur near-duplicate groups**, thumbnails ke saath
- Do images side-by-side compare, har hash ka distance
- Formats: JPEG, PNG, WebP, BMP, TIFF, GIF, HEIC, AVIF

## 8. Video Analysis

- **Frame hashes**: interval pe, scene change pe, keyframes, ya har frame
- **Video fingerprint**: re-encoded, resized ya trimmed copy bhi match hoti hai
- **Similar video groups**
- **Locate**: ek clip ya frame lambi video me kaha hai
- **Timeline compare**: do videos me second-by-second kya same hai
- FFmpeg app ke andar hi hai; NVDEC ya D3D11VA hardware decoding jab available ho

## 9. File Tools (HashXX ke features)

Sidebar me **File Tools**. Use karne ka tarika:

1. **Add files** ya **Add folder** dabao (ya drag-drop)
2. List me files tick karo — search box aur filters hain (All, Images, Videos, Docs, Archives)
3. Koi bhi action dabao
4. Result neeche aata hai — **Copy** ya **Save** karo

### 9.1 Hashing

| Feature | Kya karta hai |
|---|---|
| Hash | Tick kiye hue algorithms se hash: MD5, SHA-1, SHA-256, SHA-384, SHA-512, SHA3-256, BLAKE3, CRC32, xxHash32. Default SHA-256 + SHA-512 + MD5 |
| Rounds | 1, 100 ya 1000. Extra round me pichle hash ka hex text dobara hash hota hai |
| Engine | CPU ya NVIDIA GPU. GPU sirf MD5, SHA-1, SHA-256, SHA3-256 ke liye; baaki apne aap CPU pe |
| HMAC with key / salt | HMAC-MD5, SHA-1, SHA-256, SHA-384, SHA-512, SHA3-256. Key save nahi hoti |
| Verify pasted checksums | Hash ya puri SHA256SUMS list paste karo. Algorithm length se pehchana jaata hai, har file pe MATCH / MISMATCH |
| Merkle tree | **Sirf Settings me allow karne ke baad.** Saari selected files ka ek **folder master hash**. Koi ek file bhi badle to master hash badal jaata hai. Tree JSON me save hota hai |
| Text / password hash | Upar wala button. Text ka hash, rounds ya HMAC ke saath |

Merkle format: leaf = `SHA256(0x00 | path | 0x00 | file hash)`, node = `SHA256(0x01 | left | right)`, odd node waise hi upar jaata hai.

### 9.2 Details aur metadata

| Feature | Kya dikhta hai |
|---|---|
| File details | Real format (content se), size (KB / MB me), folder, owner (Windows user), created / modified / opened dates, kaha se download hui |
| — Photos | Camera make / model, date taken, software, **GPS location** |
| — Videos / audio | Duration, codec, recording time, GPS agar stored ho |
| — DVR / CCTV (`.dav`) | Camera channel aur DVR clock ka recording time |
| — WhatsApp chat export | Messages count, media count, participants, first aur last message |
| — Logs / text | Lines, words, first aur last log time |
| — Documents | Author, last saved by, created / modified, kis software se bana |
| — EXE / DLL | 32-bit ya 64-bit, build stamp |
| Full metadata | Upar wala sab + har EXIF tag, FFprobe ke saare fields, PDF XMP, Office properties, ZIP contents, program version info (1000 lines per file tak) |

### 9.3 Images aur videos

| Feature | Kya karta hai |
|---|---|
| Image EXIF data | JPEG / PNG ka EXIF |
| Video metadata | Container, duration, bitrate, resolution, fps, audio, tags |
| Hash all video frames | Har decoded frame ka SHA-256 + sabka ek combined hash |

Video wale dono ke liye PC pe FFmpeg aur FFprobe installed hone chahiye.

### 9.4 Documents

PDF, DOCX, XLSX, PPTX, ODT, ODS, ODP, RTF aur plain text.

| Feature | Kya karta hai |
|---|---|
| Extract text | Andar ka text nikalta hai, **Save text** se `.txt` |
| Document metadata | Pages, title, author, dates, properties |
| Hash per page | Har page ke text ka alag SHA-256 (Excel me ek sheet = ek page) |

### 9.5 Archives

| Feature | Kya karta hai |
|---|---|
| List contents | ZIP, TAR, GZ, 7z ke andar kya hai |
| Hash each file inside | Andar ki har file ka SHA-256 |
| Verify archive integrity | ZIP ki har file ka CRC check; baaki formats pura unpack karke test |

### 9.6 Analyze

| Feature | Kya karta hai |
|---|---|
| Compare byte by byte | Pehli selected file se baaki sab compare: pehla change kis byte pe, kitne bytes alag |
| Find duplicate files | Pehle size, phir SHA-256 se identical files ke groups, aur kitni space free ho sakti hai |
| File signature | Magic bytes se asli type. `.jpg` naam ki text file ho to mismatch batata hai |
| Entropy | 0–8 bits/byte. High = compressed ya encrypted ho sakti hai |

### 9.7 Export aur traceable reports

| Feature | Kya karta hai |
|---|---|
| PDF / HTML report | Watermark, report ID, date, MAC address, chosen algorithms ke hashes. File details Settings se on / off; folder master hash sirf jab Merkle allowed ho |
| Report ID | Format: `HashVault-YY-MMMM-MACMACMA-DDHHMMSS` (year, month binary me, MAC ke pehle 8 characters, day + time) |
| `.sha256` file | Har saved PDF / HTML / CSV report ke bagal me uska hash |
| Save CSV | File Tools ka koi bhi result CSV me, upar report ID, date, MAC aur hash |
| Export JSON | Hashes (+ Merkle root agar on ho) |
| **Trace report** | Koi saved report kholo: `GENUINE` (isi PC pe bani, badli nahi), `CHANGED` (edit hui hai), `NOT IN THIS PC'S LIST`, ya `UNKNOWN` |
| Create audit chain | Files ke hashes ki linked chain, JSON me save |
| Verify a saved audit chain | Baad me wahi files select karke chain kholo: kaunsi file changed, missing ya new hai, aur chain edit hui ya nahi |

### 9.8 Keyboard shortcuts (File Tools screen)

| Key | Kaam |
|---|---|
| `Ctrl + O` | Files add |
| `Ctrl + Shift + O` | Folder add |
| `Ctrl + A` | Select all |
| `/` | Search |
| `Ctrl + Enter` | Hash |
| `Esc` | Running task cancel |
| `?` | Shortcuts list |

## 10. Batch Jobs

- Saare jobs ek jagah: queued, running, paused, completed, failed, interrupted
- Pause, resume, cancel, delete

## 11. Cases & Evidence

- Case banao (code + title), rename, archive
- Jobs ko case ke under rakho

## 12. Reports

- Completed jobs ke PDF certificate, CSV, JSON, DFXML
- PDF me examiner ke naam ki jagah report banane wale computer ka **MAC address**
- Har PDF / CSV / JSON / DFXML ke bagal me `.sha256` file banti hai, aur **File Tools → Trace report** se check hoti hai
- PDF aur CSV me image hashes aur TLSH results bhi

## 13. Hash Libraries

- Import: NSRL RDS, `hashdeep`, `md5sum`, CSV lists
- Library ko **known-good** ya **known-bad** mark karo
- Hash jobs me matching files apne aap flag hoti hain
- Kisi ek hash ka lookup

## 14. Audit Log

- App ke engine ke actions ka log, har entry pichli se SHA-256 se judi hui
- Verify button batata hai ki log se chhed-chhad hui ya nahi

## 15. Settings

- Examiner name (audit log me) aur role (reports me)
- **Hashing & reports**: default algorithms, Merkle root allow / off (default off), report me metadata on / off
- Compute: CPU-only switch, NVIDIA GPU select, GPU self-test
- Cache clear
- Logs folder, About, licences

## 16. Saare algorithms ek jagah

| Algorithm | New Hash Job (engine) | File Tools |
|---|:---:|:---:|
| MD5 | ✅ | ✅ |
| SHA-1 | ✅ | ✅ |
| SHA-256 | ✅ | ✅ |
| SHA-384 | — | ✅ |
| SHA-512 | ✅ | ✅ |
| SHA3-256 | ✅ | ✅ |
| SHA3-512 | ✅ | — |
| BLAKE3 | ✅ | ✅ |
| xxHash3-64 / 128 | ✅ | — |
| xxHash32 | — | ✅ |
| CRC32 | ✅ | ✅ |
| CRC32C | ✅ | — |
| HMAC-SHA-256 / 512 | ✅ | ✅ |
| HMAC-MD5 / SHA-1 / SHA-384 / SHA3-256 | — | ✅ |
| TLSH (similarity) | ✅ | — |
| Multiple rounds (100 / 1000) | — | ✅ |

## 17. Command line

```
hashvault_engine hash -a sha256,blake3 D:\evidence
hashvault_engine check file.iso 9f86d08188...
hashvault_engine verify SHA256SUMS
hashvault_engine algorithms
hashvault_engine gpu-selftest --report gpu.json
```

## 18. Andar se kaise bana hai

```
React UI  (app/src/renderer)          screens, buttons, Hindi/English
    |  validated IPC (app/src/shared/ipc.ts)
Electron main  (app/src/main)
    |-- C++ engine (engine/)          hashing, images, video, jobs, cases, audit log, SQLite
    '-- File Tools (app/src/main/filetools)
          |-- service.js              actions aur saving
          |-- hash_engine.js + hash_worker.js   CPU threads, GPU helper
          |-- hashers.js, extra_hashers.js      SHA3, BLAKE3, CRC32, xxHash32
          |-- metadata.js, media_meta.js        file details, EXIF, FFprobe
          |-- docs.js, zip.js                   documents (pdf.js), ZIP reader
          |-- tools.js                          signature, entropy, compare, archives
          '-- report.js, system_info.js         reports, trace, MAC, report ID
```

File Tools ka UI: `app/src/renderer/screens/FileTools.tsx`. GPU helper: `app/native/gpu_hash.exe`. pdf.js: `app/vendor/pdfjs/`.

## 19. Data kaha save hota hai

`%LOCALAPPDATA%\HashVault` me:

- SQLite database: jobs, results, cases, audit log, libraries
- `logs\`, image thumbnails
- `report-registry.json`: is PC pe bani saari reports aur exports ki list (Trace report isi se check karta hai)

Uninstall karne se ye delete **nahi** hota.

## 20. Limits — jo dhyaan me rakhna hai

- **MD5 aur SHA-1** jaan-boojh ke ki gayi tampering ke against safe nahi hain. Evidence ke liye SHA-256 use karo.
- **Rounds** password store karne ke layak hashing nahi hai.
- **MAC address** report banane wale PC ka hai, file banane wale ka nahi, aur MAC fake ho sakta hai.
- **Trace report** digital signature nahi hai. List usi PC pe hai jisne report banayi; dusre PC pe content verify nahi hota.
- **Audit chain** batati hai ki kuch badla, rokti nahi. Jo chain file edit kar sake wo puri chain dobara bana sakta hai.
- **Metadata** wahi hai jo file me stored hai — wo edit ya missing ho sakta hai. Camera maker notes decode nahi hote.
- **Documents**: 200 MB tak. Purane `.doc` / `.xls` / `.ppt`, scanned pages (OCR) aur password-protected files nahi.
- **Archives**: password-protected ZIP nahi. RAR, BZ2, XZ test nahi hue.
- **GPU (File Tools)** hamesha tez nahi: ek badi file pe CPU kaafi tez hai, GPU bohot saari files ya zyada rounds pe help karta hai.
- **File Tools ke actions** engine ke Audit Log, Cases ya Batch Jobs me record nahi hote. Jis kaam ka case record chahiye wo New Hash Job se karo.
- File Tools me ek baar me 200,000 files tak, screen pe pehle 500 results (CSV me saare).
- Installer code-signed nahi hai, SmartScreen warning aayegi.

## 21. Kaunsa kaam kaha karein

| Mujhe ye karna hai | Screen |
|---|---|
| Folder hash karke record rakhna | New Hash Job |
| Check karna file badli to nahi | Verify / Compare |
| Milti-julti photos dhundhna | Image Analysis |
| Video ki copy dhundhna | Video Analysis |
| Photo ka GPS / camera dekhna | File Tools → File details |
| WhatsApp export ka summary | File Tools → File details |
| PDF / Word ka text nikalna | File Tools → Extract text |
| ZIP kharab to nahi | File Tools → Verify archive integrity |
| Same files do baar padi hain kya | File Tools → Find duplicate files |
| Report deni hai jo baad me trace ho | File Tools → PDF / HTML report |
| Koi report asli hai ya edited | File Tools → Trace report |
| Case ke saath PDF certificate | New Hash Job (case select karke) → Reports |
| Known malware hashes se match | Hash Libraries → phir New Hash Job |
