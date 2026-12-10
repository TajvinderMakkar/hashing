# Releasing HashVault

A release is built with `.\build.ps1 -Release`. That build refuses to start until two
things are in place:

1. `release.json`, which names the distributor.
2. A code-signing certificate, configured through `HV_SIGN_*` environment variables.

Without `-Release`, `build.ps1` makes a **development build**:
- Its licence terms and source offer begin with "DEVELOPMENT BUILD - NOT FOR DISTRIBUTION".
- Settings → About says "Development build, not for distribution".
- It is signed only if a certificate happens to be configured.

## 1. `release.json`

Put this file at the repository root and commit it. It holds no secrets.

```json
{
  "distributor": {
    "name": "Legal name of the person or company distributing HashVault",
    "address": "Postal address",
    "email": "Contact email"
  },
  "governingLaw": "the laws of <country or state>, and the courts of <place> have exclusive jurisdiction"
}
```

- `name` and `governingLaw` are required.
- Give at least one of `address` or `email`. This is where people ask for the LGPL source.
- Use plain ASCII, because the installer's licence page is plain text.
- `tools\stage_legal.ps1 -Root . -Validate` checks the file and lists any problems.

`tools\stage_legal.ps1` fills these details into three generated files:
- `legal\EULA.template.txt` becomes `EULA.txt`;
- `legal\SOURCE_OFFER.template.txt` becomes `SOURCE_OFFER.txt`;
- it also writes `release-info.json`.

All three are installed under `resources\`. The installer shows the EULA on its licence page, and Settings → About shows the distributor and opens the documents.

**Before the first release, have a lawyer review `legal\EULA.template.txt`.**

The template was written to suit how HashVault works:
- it runs locally and makes no network connections;
- its results need careful interpretation;
- the LGPL lets users replace those libraries and reverse engineer HashVault to debug their changes. The EULA's restrictions make an explicit exception for this.

The template also makes two business choices that the distributor should confirm:
- **The licence grant (section 2).** Use on any number of computers you own or control, for any lawful purpose, with no licence keys or fees.
- **The scope of redistribution (section 3).** Copies only within your organisation.

## 2. Code signing

`tools\sign.ps1` signs HashVault's own binaries:
- `hashvault_engine.exe` and `hashvault_cuda.dll`, when the engine is staged;
- `HashVault.exe`, the uninstaller and the installer, through electron-builder's hook `app\scripts\sign.cjs`.

Third-party DLLs keep their publishers' signatures. Configure exactly one of these:

| Certificate | Environment variables |
|---|---|
| A .pfx file | `HV_SIGN_PFX` = path, `HV_SIGN_PFX_PASSWORD` = password |
| Windows certificate store, or an EV certificate on a hardware token | `HV_SIGN_THUMBPRINT` = the certificate's SHA-1 thumbprint |
| A signing service with a signtool dlib (e.g. Azure Trusted Signing) | `HV_SIGN_DLIB` = path to the dlib, `HV_SIGN_DLIB_METADATA` = its metadata JSON |

Optional settings:
- `HV_SIGN_TIMESTAMP`: the RFC 3161 timestamp server. The default is `http://timestamp.digicert.com`. A release must be timestamped; `none` is allowed only in development builds.
- `HV_SIGNTOOL`: the path to signtool.exe. The default is the newest one in the Windows SDK.

**Keep secrets out of the repository and the build logs.**
- Never commit the .pfx file or its password.
- Set them in the shell or the CI secret store just before the build.
- `sign.ps1` never prints the password.

`.\tools\sign.ps1 -Status` shows which method is configured.

## 3. The LGPL source package

Every build writes `HashVault-<version>-LGPL-sources.zip` next to the installer, using `tools\lgpl_sources.ps1`. **Publish it in the same place as the installer**, as LGPL-2.1 §6(d) and LGPL-3.0 §4(d) require. `SOURCE_OFFER.txt` also makes a written offer, valid for three years, using the `release.json` contact.

The package contains, for FFmpeg, libheif and libde265:
- the upstream source archive. Its SHA-512 is checked against the vcpkg portfile.
- the exact vcpkg port that built the shipped DLL: the build script and the **patches vcpkg applies**. The port is taken from vcpkg's git history and checked file by file against the build record `vcpkg_abi_info.txt`.
- the triplet, HashVault's vcpkg manifest, and `REBUILD.txt` with instructions for rebuilding and replacing the DLLs.

If anything doesn't match, the build stops.

## 4. Release checklist

1. Update `"version"` in `app\package.json`.
2. Run `.\build.ps1 -Release` from a clean checkout, with the `HV_SIGN_*` variables set. This build runs every test and requires every signature to be trusted by Windows (status `Valid`).
3. Do the clean-PC and GPU-PC checks in [INSTALL_TESTING.md](INSTALL_TESTING.md) using the signed installer.
4. Publish these three files from `app\release\` together:
   - `HashVault-Setup-<version>-x64.exe`
   - `HashVault-<version>-LGPL-sources.zip`
   - `SHA256SUMS.txt`
