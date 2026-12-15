# Pure planning helpers for cold CI builds. tools/test.ps1 feeds them the output of
# `ninja -t targets all`; tools/test-runner-check.ps1 checks them with fixtures.
# A whole aggregate target must not land in one 900s stage, so its compiler outputs
# are enumerated here and cut into bounded, non-overlapping batches.

# Compiler outputs under CMakeFiles/<owner>.dir, where <owner> matches a regex
# fragment (an executable or an OBJECT/STATIC library). Everything else in the
# listing - link steps, phony targets, other targets - is dropped.
function Get-CiCompiledObjects([string[]]$TargetLines, [string]$OwnerPattern) {
    if ([string]::IsNullOrWhiteSpace($OwnerPattern)) { throw 'No target owner pattern given; refusing an empty build plan.' }
    $pattern = '^(?:.*/)?CMakeFiles/(?:' + $OwnerPattern + ')\.dir/[^:]+\.obj: CXX_COMPILER__\S+$'
    $objects = @($TargetLines |
        Where-Object { $_ -and $_ -match $pattern } |
        ForEach-Object { ($_ -split ': ', 2)[0] } |
        Sort-Object -Unique)
    return $objects
}

# Only accept compiler outputs belonging to the launcher.
function Get-CiLauncherObjects([string[]]$TargetLines) {
    $objects = @(Get-CiCompiledObjects $TargetLines 'WTFMinecraftLauncher')
    if ($objects.Count -eq 0) { throw 'Ninja listed no launcher compiler outputs; refusing an empty build plan.' }
    return $objects
}

# Aggregate test targets carry their weight in the libraries below, not in their own
# main.cpp: `verify` links the core_cases_* OBJECT libraries, `ui_check` and
# `mw_check` link the legacy case STATIC libraries.
function Get-CiTestTargetObjects([string[]]$TargetLines, [string]$Target) {
    $owner = switch ($Target) {
        'verify' { 'core_cases_\w+' }
        'ui_check' { 'ui_legacy_cases' }
        'mw_check' { 'mw_legacy_cases' }
        default { throw "No object batch plan for build target '$Target'." }
    }
    $objects = @(Get-CiCompiledObjects $TargetLines $owner)
    if ($objects.Count -eq 0) { throw "Ninja listed no compiler outputs for $Target; refusing an empty build plan." }
    return $objects
}

# Cut the plan into fixed-size batches in listing order: no overlap, nothing dropped.
function Split-CiObjectBatches([string[]]$Objects, [int]$Size) {
    $all = @($Objects | Where-Object { $_ })
    if ($all.Count -eq 0) { throw 'Refusing to batch an empty object list.' }
    if ($Size -lt 1) { throw "Batch size must be at least 1, got $Size." }
    $batches = [Collections.Generic.List[object]]::new()
    for ($offset = 0; $offset -lt $all.Count; $offset += $Size) {
        $last = [math]::Min($offset + $Size - 1, $all.Count - 1)
        $batches.Add([string[]]@($all[$offset..$last]))
    }
    return $batches.ToArray()
}
