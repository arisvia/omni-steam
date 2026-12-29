# OmniSteam Signature Database

Harvested by CI, hosted on the **`data`** branch:

- CDN: `https://cdn.jsdelivr.net/gh/arisvia/omni-steam@data/signatures/<platform-dir>/<sha256>.toml`
- Raw: `https://raw.githubusercontent.com/arisvia/omni-steam/data/signatures/<platform-dir>/<sha256>.toml`

Platform dirs: `windows-x64`, `linux-x64`, `macos-universal`. No 32-bit namespace: CMake rejects
32-bit toolchains and harvest/derive treat a 32-bit image as a hard error. Inputs are selected by
location (`cmd/linux64`, `ubuntu12_64`, `steamrt64`), so nothing 32-bit enters the pipeline.

## Anchor map (`anchor-map-windows.json`, on `main`)

Maps `(RTTI class name, vtable slot)`. Virtual method order comes from the class definition, so it is
identical under MSVC and Itanium — one map replays onto all three platforms. Names are translated from
MSVC (`.?AVCFoo@@`) to Itanium (`4CFoo`).

A stripped client does not store vtable pointers in the file image, so they must be resolved first:

| Format | Real target lives in |
| :--- | :--- |
| PE | the stored qword (preferred VA) |
| ELF (PIE) | `R_X86_64_RELATIVE` / `R_AARCH64_RELATIVE` addend in `.rela.dyn` |
| Mach-O | `LC_DYLD_INFO` rebase stream, or a `LC_DYLD_CHAINED_FIXUPS` chain entry |

## Callee fingerprints (non-virtual members)

`CPackageInfoCache` has only destructor slots, so no anchor map entry can name `GetPackageInfo`.
`derive_signatures.py` anchors a **caller** by string literal and selects the direct callee matching a
structural fingerprint of the utlrbtree it walks:

| Clause | Meaning |
| :--- | :--- |
| load `[this+0x20]` | root node index |
| load `[this+0x38]` | node array base |
| `shl …, 5` | 32-byte node stride |
| `cmp` against `[node+0x10]` | the uint32 key |
| at least one `call` | create/insert path for a missing id |

The last clause is required: macOS emits the pure `Find` helper as a separate call-free function with
an identical lookup head. Needs `capstone`; without it the tier is skipped, never guessed.

## License subsystem caller anchors

`CUtlMemoryGrow`, `MarkLicenseAsChanged` and `ProcessPendingLicenseUpdates` have no unique literal and
no RTTI class. Two **callers** are anchorable by qualified VProf literals (Windows keeps the `CUser::`
prefix, GCC/Clang emit the bare name):

| Anchor | Windows | Linux | macOS |
| :--- | :--- | :--- | :--- |
| `BUpdateLicenses` | `0x998fcb` | `0x1632fe0` | `0xa75220` |
| `OnLicensesUpdated` | `0x59f730` | `0x102de80` | `0x69e1b0` |

The `CInternalCallback<CUserAppManager, LicensesUpdated_t>` route is a dead end — its `Run()` is
ICF-merged with three sibling callbacks into one generic dispatcher.

## steamui is its own module

Each job publishes a TOML keyed by **that module's own hash** (`steamui.dll` / `.dylib` / `.so`).
PatternLoader validates with `DeclaresMatchingHash`, so a steamui-keyed file is never applied to the
steamclient base. The cache key covers **both** modules, so an update to either invalidates the set.

On Linux `steamui.so` comes from the bootstrapped desktop client — steamcmd has none — so a host that
never booted the desktop client leaves that attach optional.

## Two-mechanism CI gate

`tools/validate_signatures.py` cross-checks every target reachable by two independent mechanisms and
fails on disagreement.

| Target | Mechanism A | Mechanism B |
| :--- | :--- | :--- |
| `RecvPkt`, `BBuildAndAsyncSendFrame` | vtable slot transfer | qualified VProf string xref |
| `GetPackageInfo` | callee fingerprint from `CheckAppOwnership` | `package_info_print` ConCommand registration → handler → tail call with `accessToken = 0` |

The ConCommand check is ABI-aware: MSVC passes the callback in `r8` before the help text, SysV in `rdx`
after it, so the handler is the only LEA in the constructor block targeting executable code. MSVC
inlines the package creation path into that handler, so Windows reports `n/a` rather than failing a
check it cannot run.

## Offset semantics: the layout gate (`tools/verify_abi_layout.py`)

Correct RVAs are half the contract. Hooks also **write into client-owned structures** at offsets
transcribed from the Windows client (`AppOwnership::bOwnsLicense` +0x24, `PackageId` +0x00,
`ReleaseState` +0x04, `CNetPacket::m_pubData`/`m_cubData` +0x10/+0x18). If those drift, nothing fails
loudly — the hook attaches at a correct RVA, the client survives, and the unlock silently does
nothing. A `static_assert` cannot see that: our struct always agrees with itself.

Each harvest job runs the gate over the binaries it derived RVAs from:

```
tools/verify_abi_layout.py --scan-root <64-bit images> --signatures <out> --strict --negative-control
```

It disassembles the client's own `CheckAppOwnership` at the published RVA, follows the third argument
register (MSVC `r8`, SysV `rdx`, AAPCS `x2`) through its prologue copies, and requires the assumed
offsets to be touched at the assumed widths — plus two semantic shapes a coincidental width match
would not produce: +0x24 is loaded and branched on, and +0x04 is compared against `Released`(4).
AArch64 runs the same rules on the arm64 slice.

`--negative-control` shifts the whole assumed layout by one byte and requires every image to come back
`CONTRADICTED`; without it a green run could mean the rules never match anything.

`CNetPacket` is deliberately **not** covered: `RecvPkt` reaches the payload only through the packet's
own vtable on all three platforms, so the concrete class is not statically identifiable and a
"+0x10 pointer / +0x18 length" pair there would belong to some unrelated struct. It is proven at
runtime instead — `Hooks_NetPacket` cross-checks the two fields on every real packet, `Hooks_Package`
re-reads the struct the client filled, and `tools/smoke_status.py` fails on a probe that observed
objects and decoded none.

## Symbol tier (`harvest_signatures.py`)

Reads symbol tables. Official clients are stripped (Linux/macOS entirely; the Windows export table
carries only C-level `SteamClient`/`SteamAPI_*`), so a production harvest resolves **0 targets on every
platform** — expected. Its purpose is symbol-bearing internal builds, where its resolutions are an
independent third opinion. Its scan step **fails** if a non-empty scan root yields no library, so
"the inputs were never opened" cannot masquerade as "the client has no symbols".

## Idle anchors

`CloseAppCloud` (CUserRemoteStorage slot 24) is published on all three platforms but has **no runtime
consumer** — cloud-popup suppression happens at the protocol layer (`Cloud.*` RPC interception in
Hooks_NetPacket). Kept as a verified reference for future remote-storage work; it does not gate smoke.
