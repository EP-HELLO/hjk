# sync_bridge_header.ps1
#
# Copies the canonical unreal_bridge_shared.h from OpenJK (this repo, the source of truth)
# to the UE5 plugin, which needs a byte-identical copy. Run manually, or automatically as a
# POST_BUILD step on the SP renderer target (see code/rd-vanilla/CMakeLists.txt).
#
# ⚠ EDIT THE OPENJK COPY ONLY. The UE5 copy is overwritten by this script and locked
# read-only afterwards precisely so an edit there fails loudly instead of being silently
# clobbered on the next build.
#
# ---------------------------------------------------------------------------------------
# ⚠⚠ WHY THIS SCRIPT FORCES THE DESTINATION TIMESTAMP (2026-09-08)
# ---------------------------------------------------------------------------------------
# Copy-Item PRESERVES LastWriteTime, so without the explicit stamp below the UE5 copy
# inherits the mtime of the OpenJK original rather than the time it was synced. UBT does
# dependency checking by timestamp.
#
# That is harmless in the normal flow — edit the header at T, build OpenJK (copy carries T),
# build UE; T is newer than the previous UE build, so UBT rebuilds. Correct-order builds
# have always worked, which is exactly why this went unnoticed for months.
#
# It becomes a TRAP the moment UE is built out of order, even once. Building UE before
# OpenJK writes plugin binaries NEWER than the not-yet-synced header. When the sync finally
# runs, the copy lands carrying the older source mtime — so UBT sees a header older than its
# own output, concludes nothing changed, and SKIPS THE REBUILD. The build reports success
# and produces nothing.
#
# The failure mode is what makes it expensive: both repos build clean, so the bridge behaves
# as if mismatched with no error anywhere. Worse, THE STANDARD FIX STOPS WORKING — rebuilding
# in the correct order cannot recover it, because the header's mtime never advances past the
# stale binary. It stays stuck until someone touches the file.
#
# Observed cost: most of a session (pillar_07b Ghoul2 hit-surface lane), presenting first as
# "impact decals broke" and then as "UE input no longer reaches JKA" — because the fields
# that shifted sit before `input` and `shell` in the shared block, so the lanes AHEAD of the
# change kept working and it never looked like an ABI problem.
# ---------------------------------------------------------------------------------------

$source = Join-Path $PSScriptRoot "unreal_bridge_shared.h"
$dest   = "D:\JKA_mod_project\unrealJK_IPCbridge_test\unrealJK_IPCbridge\Plugins\unrealJKBridge\Source\unrealJKBridge\Public\unreal_bridge_shared.h"

if (-not (Test-Path $source)) {
    Write-Error "Source not found: $source"
    exit 1
}

$destDir = Split-Path $dest -Parent
if (-not (Test-Path $destDir)) {
    # Not fatal: the renderer is buildable without the UE5 plugin checked out beside it.
    Write-Host "UE5 plugin not found at $destDir - skipping bridge header sync." -ForegroundColor Yellow
    exit 0
}

# Unlock destination before overwriting (this script locks it read-only at the end)
if (Test-Path $dest) {
    Set-ItemProperty -Path $dest -Name IsReadOnly -Value $false
}

Copy-Item -Path $source -Destination $dest -Force

# ⚠ LOAD-BEARING - see the header note above. Copy-Item preserves the source mtime; UBT then
# skips the rebuild whenever that is older than the existing plugin binaries. Stamping the
# copy with the sync time makes "synced" always look newer than any prior build output.
(Get-Item $dest).LastWriteTime = Get-Date

# Lock destination to prevent accidental edits
Set-ItemProperty -Path $dest -Name IsReadOnly -Value $true

Write-Host "Synced unreal_bridge_shared.h to UE5 plugin. (Stamped $((Get-Item $dest).LastWriteTime.ToString('HH:mm:ss')), locked read-only)" -ForegroundColor Green
