[CmdletBinding()]
param(
    [switch]$TestOnly,
    [switch]$ArmVerify,
    [switch]$Clean,
    [switch]$Release,
    [string]$LegacyRoot = $env:SMOOTHAF_LEGACY_ROOT,
    [string]$SymbolSource = $env:SMOOTHAF_SYMBOL_SOURCE,
    [string]$ArmVerifyDestination = $env:SMOOTHAF_ARM_VERIFY_DESTINATION
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

if ($TestOnly -and ($ArmVerify -or $Clean -or $Release)) { throw 'Incompatible options: -TestOnly cannot be combined with -ArmVerify, -Clean or -Release.' }
if ($ArmVerify -and ($Clean -or $Release)) { throw 'Incompatible options: -ArmVerify cannot be combined with -Clean or -Release.' }
if ($Clean -and $Release) { throw 'Incompatible options: -Clean cannot be combined with -Release.' }

$ProjectRoot = (Resolve-Path -LiteralPath $PSScriptRoot).Path
$Dockerfile = Join-Path $ProjectRoot 'docker\Dockerfile'
$Image = 'smoothaf-legacy-build:bookworm'
$OutputRoot = Join-Path $ProjectRoot 'artifacts'
$ModulePath = Join-Path $OutputRoot 'versions\v0.8\smoothaf.mo'
if (-not [string]::IsNullOrWhiteSpace($ArmVerifyDestination) -and
    -not [IO.Path]::IsPathRooted($ArmVerifyDestination)) {
    throw "-ArmVerifyDestination must be an absolute path: $ArmVerifyDestination"
}
$ArmVerifyRoot = if ([string]::IsNullOrWhiteSpace($ArmVerifyDestination)) {
    Join-Path $OutputRoot 'arm-verify'
} elseif (Test-Path -LiteralPath $ArmVerifyDestination) {
    (Resolve-Path -LiteralPath $ArmVerifyDestination).Path
} else {
    [IO.Path]::GetFullPath($ArmVerifyDestination)
}
$ArmVerifyRoot = [IO.Path]::GetFullPath($ArmVerifyRoot)
if ((Split-Path -Leaf $ArmVerifyRoot) -ne 'arm-verify') {
    throw "-ArmVerifyDestination must name an arm-verify directory: $ArmVerifyRoot"
}
$ArmVerifyModulePath = Join-Path $ArmVerifyRoot 'smoothaf.mo'
$ArmVerifyArtifactsRoot = Split-Path -Parent $ArmVerifyRoot
$ShortCommit = (& git -c core.autocrlf=true -C $ProjectRoot rev-parse --short=12 HEAD).Trim()
if ($LASTEXITCODE -ne 0 -or [string]::IsNullOrWhiteSpace($ShortCommit)) { throw 'Unable to determine source commit for Build ID.' }
$Dirty = (& git -c core.autocrlf=true -C $ProjectRoot status --porcelain)
$BuildSuffix = if ($Dirty) { '-dirty' } else { '' }

if ([string]::IsNullOrWhiteSpace($LegacyRoot)) {
    $legacyCandidates = @(
        (Join-Path $ProjectRoot 'docs\references\magic-lantern-branch-lua_fix'),
        (Join-Path $ProjectRoot 'docs\references\magic-lantern')
    )
    foreach ($candidate in $legacyCandidates) {
        if (Test-Path -LiteralPath $candidate -PathType Container) {
            $LegacyRoot = $candidate
            break
        }
    }
}

if ([string]::IsNullOrWhiteSpace($SymbolSource)) {
    $symbolCandidates = @()
    if (-not [string]::IsNullOrWhiteSpace($LegacyRoot)) {
        $symbolCandidates += Join-Path $LegacyRoot '600D_102.SYM'
    }
    $symbolCandidates += Join-Path $ProjectRoot 'docs\references\600D_102.SYM'
    foreach ($candidate in $symbolCandidates) {
        if (Test-Path -LiteralPath $candidate -PathType Leaf) {
            $SymbolSource = $candidate
            break
        }
    }
}

function Require-Command([string]$Name) {
    if (-not (Get-Command $Name -ErrorAction SilentlyContinue)) { throw "Command not found: $Name" }
}

function Run-Docker([string[]]$Arguments) {
    & docker @Arguments
    if ($LASTEXITCODE -ne 0) { throw "Docker failed with exit code $LASTEXITCODE." }
}

function Invoke-ArtifactsValidation([string]$ArtifactsRoot = $OutputRoot) {
    Require-Command 'python'
    & python -B (Join-Path $ProjectRoot 'tools\validate_artifacts.py') --artifacts-root $ArtifactsRoot --repo-root $ProjectRoot
    if ($LASTEXITCODE -ne 0) { throw "Artifacts policy validation failed for $ArtifactsRoot." }
}

function Get-FileSha256([string]$Path) {
    return (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant()
}

function Publish-ArmVerifyArtifact([string]$SourceModule, [string]$BuildId, [string]$Commit) {
    $sourceFullPath = (Resolve-Path -LiteralPath $SourceModule).Path
    if (-not (Test-Path -LiteralPath $sourceFullPath -PathType Leaf)) {
        throw "ARM build output not found: $SourceModule"
    }
    $sourceBytes = [IO.File]::ReadAllBytes($sourceFullPath)
    $sourceSha = Get-FileSha256 $sourceFullPath
    $sourceSize = $sourceBytes.Length
    New-Item -ItemType Directory -Path $ArmVerifyRoot -Force | Out-Null
    New-Item -ItemType Directory -Path $ArmVerifyArtifactsRoot -Force | Out-Null

    if (Test-Path -LiteralPath $ArmVerifyModulePath -PathType Leaf) {
        $oldSha = Get-FileSha256 $ArmVerifyModulePath
        $oldMetadata = Join-Path $ArmVerifyRoot 'ARTIFACT_METADATA.md'
        $oldBuildId = 'unknown'
        if (Test-Path -LiteralPath $oldMetadata -PathType Leaf) {
            $oldText = Get-Content -LiteralPath $oldMetadata -Raw
            $oldMatch = [regex]::Match($oldText, '(?m)^- Build ID:\s*(.+)$')
            if ($oldMatch.Success) { $oldBuildId = $oldMatch.Groups[1].Value.Trim() }
        }
        $backupKey = ($oldBuildId -replace '[^A-Za-z0-9_.-]', '_')
        if ([string]::IsNullOrWhiteSpace($backupKey) -or $backupKey -eq 'unknown') { $backupKey = $oldSha }
        $backupRoot = Join-Path $ArmVerifyArtifactsRoot (Join-Path 'backups\arm-verify' $backupKey)
        if (Test-Path -LiteralPath $backupRoot) {
            $backupRoot = Join-Path $ArmVerifyArtifactsRoot (Join-Path 'backups\arm-verify' ($backupKey + '-' + $oldSha.Substring(0, 12)))
        }
        New-Item -ItemType Directory -Path $backupRoot -Force | Out-Null
        $backupModule = Join-Path $backupRoot 'smoothaf.mo'
        if (Test-Path -LiteralPath $backupModule) {
            throw "Refusing to overwrite existing ARM backup: $backupModule"
        }
        Copy-Item -LiteralPath $ArmVerifyModulePath -Destination $backupModule
        if (Test-Path -LiteralPath $oldMetadata -PathType Leaf) {
            $backupMetadata = Join-Path $backupRoot 'ARTIFACT_METADATA.md'
            if (Test-Path -LiteralPath $backupMetadata) {
                throw "Refusing to overwrite existing ARM backup metadata: $backupMetadata"
            }
            Copy-Item -LiteralPath $oldMetadata -Destination $backupMetadata
        }
        Set-Content -LiteralPath (Join-Path $backupRoot 'BACKUP_PROVENANCE.md') -Encoding utf8 -Value @(
            '# ARM verification backup', '',
            "- Source path: $ArmVerifyModulePath",
            "- Previous SHA-256: $oldSha",
            "- Previous Build ID: $oldBuildId",
            "- Preserved before publishing: $BuildId",
            '- Status: historical backup; not an installation candidate'
        )
    }

    Copy-Item -LiteralPath $sourceFullPath -Destination $ArmVerifyModulePath -Force
    $publishedSha = Get-FileSha256 $ArmVerifyModulePath
    if ($publishedSha -ne $sourceSha) { throw "Published ARM artifact hash mismatch: $publishedSha != $sourceSha" }
    Write-ArtifactMetadata -ArtifactPath $ArmVerifyModulePath -BuildId $BuildId -Commit $Commit -Target 'Canon 600D / 600D.102' -Obs 'ON' -Size $sourceSize -Sha256 $publishedSha -Status 'ARM verification build; physical execution not established; not a public release'
    return @{ Size = $sourceSize; Sha256 = $publishedSha; Path = $ArmVerifyModulePath }
}

function Write-ArtifactMetadata(
    [string]$ArtifactPath,
    [string]$BuildId,
    [string]$Commit,
    [string]$Target,
    [string]$Obs,
    [int]$Size,
    [string]$Sha256,
    [string]$Status
) {
    $metadataPath = Join-Path (Split-Path -Parent $ArtifactPath) 'ARTIFACT_METADATA.md'
    Set-Content -LiteralPath $metadataPath -Encoding utf8 -Value @(
        '# Artifact metadata',
        '',
        "- Build ID: $BuildId",
        "- Commit: $Commit",
        "- Target: $Target",
        "- OBS: $Obs",
        "- Size: $Size",
        "- SHA-256: $Sha256",
        "- Status: $Status"
    )
}

$ValidationArtifactsRoot = if ([string]::IsNullOrWhiteSpace($ArmVerifyDestination)) {
    $OutputRoot
} else {
    $ArmVerifyArtifactsRoot
}
Invoke-ArtifactsValidation $ValidationArtifactsRoot
Require-Command 'docker'
& docker info --format '{{.ServerVersion}}' *> $null
if ($LASTEXITCODE -ne 0) { throw 'Docker Desktop is not running.' }

Run-Docker @('build', '-t', $Image, '-f', $Dockerfile, $ProjectRoot)

if ($TestOnly) {
    $mount = "type=bind,source=$ProjectRoot,target=/src"
    Run-Docker @('run', '--rm', '--mount', $mount, '--workdir', '/tmp', $Image, 'sh', '-c', 'gcc -std=c99 -Wall -Wextra -Werror -O2 -o /tmp/test_smoothaf_authorization /src/tests/test_smoothaf_authorization.c && /tmp/test_smoothaf_authorization && gcc -std=c99 -Wall -Wextra -Werror -O2 -o /tmp/test_smoothaf_start_af_presentation /src/tests/test_smoothaf_start_af_presentation.c && /tmp/test_smoothaf_start_af_presentation && gcc -std=c99 -Wall -Wextra -O2 -o /tmp/test_smoothaf_runtime /src/tests/test_smoothaf_runtime.c && /tmp/test_smoothaf_runtime && gcc -std=c99 -Wall -Wextra -O2 -o /tmp/test_smoothaf_d1 /src/tests/test_smoothaf_d1.c && /tmp/test_smoothaf_d1 && gcc -std=c99 -Wall -Wextra -O2 -o /tmp/test_smoothaf_production_seams /src/tests/test_smoothaf_production_seams.c && /tmp/test_smoothaf_production_seams && gcc -std=c99 -Wall -Wextra -O2 -o /tmp/test_smoothaf_core /src/tests/test_smoothaf_core.c && /tmp/test_smoothaf_core && gcc -std=c99 -Wall -Wextra -O2 -o /tmp/test_smoothaf_algorithm /src/tests/test_smoothaf_algorithm.c && /tmp/test_smoothaf_algorithm && gcc -std=c99 -Wall -Wextra -O2 -o /tmp/test_smoothaf_monitor /src/tests/test_smoothaf_monitor.c && /tmp/test_smoothaf_monitor && gcc -std=c99 -Wall -Wextra -O2 -o /tmp/test_smoothaf_episode /src/tests/test_smoothaf_episode.c && /tmp/test_smoothaf_episode && gcc -std=c99 -Wall -Wextra -O2 -o /tmp/test_smoothaf_diagnostics /src/tests/test_smoothaf_diagnostics.c && /tmp/test_smoothaf_diagnostics && gcc -std=c99 -Wall -Wextra -Werror -O2 -o /tmp/test_smoothaf_overlay /src/tests/test_smoothaf_overlay.c && /tmp/test_smoothaf_overlay && gcc -std=c99 -Wall -Wextra -Werror -O2 -I/src/src -o /tmp/test_smoothaf_observability /src/tests/test_smoothaf_observability.c /src/src/smoothaf_observability.c && /tmp/test_smoothaf_observability && gcc -std=c99 -Wall -Wextra -Werror -O2 -I/src/src -o /tmp/test_smoothaf_observability_wire /src/tests/test_smoothaf_observability_wire.c /src/src/smoothaf_observability.c && python3 -B /src/tests/check_smoothaf_observability_wire.py /tmp/test_smoothaf_observability_wire && gcc -std=c99 -Wall -Wextra -Werror -O2 -I/src/src -o /tmp/test_smoothaf_observability_identity /src/tests/test_smoothaf_observability_identity.c /src/src/smoothaf_observability.c && /tmp/test_smoothaf_observability_identity && gcc -std=c99 -Wall -Wextra -O2 -pthread -DSMOOTHAF_HOST_TEST -I/src/src -o /tmp/test_smoothaf_logger /src/tests/test_smoothaf_logger.c /src/src/smoothaf_logger.c /src/src/smoothaf_logger_fio.c && /tmp/test_smoothaf_logger && gcc -std=c99 -Wall -Wextra -Werror -O2 -DSMOOTHAF_HOST_TEST -I/src/src -o /tmp/test_smoothaf_logger_tsv /src/tests/test_smoothaf_logger_tsv.c /src/src/smoothaf_logger.c /src/src/smoothaf_logger_fio.c && /tmp/test_smoothaf_logger_tsv > /tmp/smoothaf_c_tsv.log && python3 -B /src/tests/check_smoothaf_logger_tsv.py /tmp/smoothaf_c_tsv.log && gcc -std=c99 -Wall -Wextra -O2 -I/src/src -o /tmp/test_smoothaf_fio_layout /src/tests/test_smoothaf_fio_layout.c && /tmp/test_smoothaf_fio_layout && gcc -std=c99 -Wall -Wextra -O2 -o /tmp/benchmark_smoothaf /src/tests/benchmark_smoothaf.c && /tmp/benchmark_smoothaf && python3 -B /src/tests/test_smoothaf_menu_regression.py && python3 -B /src/tests/test_smoothaf_loader_contract.py && python3 -B /src/tests/test_smoothaf_log_fixtures.py && python3 -B /src/tests/test_smoothaf_b1.py && python3 -B /src/tests/test_smoothaf_b2a.py --out /src/tests/fixtures/SMTH001.b2a.out && python3 -B /src/tests/test_smoothaf_d1.py && python3 -B -m unittest discover -s /src/tests -p test_*.py')
    exit 0
}

if ($ArmVerify) {
    if ([string]::IsNullOrWhiteSpace($LegacyRoot)) { throw 'Set -LegacyRoot to a compatible Magic Lantern Legacy Lua Fix tree.' }
    if ([string]::IsNullOrWhiteSpace($SymbolSource)) { throw 'Set -SymbolSource to the private 600D_102.SYM file.' }
    if (-not (Test-Path -LiteralPath $LegacyRoot -PathType Container)) { throw "Legacy tree not found: $LegacyRoot" }
    if (-not (Test-Path -LiteralPath $SymbolSource -PathType Leaf)) { throw "Symbol table not found: $SymbolSource" }

    $stage = Join-Path ([IO.Path]::GetTempPath()) ('smoothaf-arm-verify-' + [guid]::NewGuid().ToString('N'))
    New-Item -ItemType Directory -Path $stage | Out-Null
    try {
        $legacyStage = Join-Path $stage 'legacy'
        Copy-Item -LiteralPath $LegacyRoot -Destination $legacyStage -Recurse -Force
        $integration = Join-Path $legacyStage 'modules\smoothaf'
        New-Item -ItemType Directory -Path $integration -Force | Out-Null
        $sourceFiles = @(
            'smoothaf.c', 'smoothaf_core.h', 'smoothaf_algorithm.h', 'smoothaf_controller.h', 'smoothaf_direction.h',
            'smoothaf_recovery.h', 'smoothaf_af_lifecycle.h', 'smoothaf_build_id.h', 'smoothaf_logger.h', 'smoothaf_logger.c',
            'smoothaf_observability.h', 'smoothaf_observability.c', 'smoothaf_logger_fio.h',
            'smoothaf_logger_fio.c', 'smoothaf_menu_toggle.h', 'smoothaf_task_lifecycle.h',
            'smoothaf_d1.h', 'smoothaf_stage.h', 'smoothaf_measurement.h', 'smoothaf_measure_task.h',
            'smoothaf_start_af_presentation.h', 'smoothaf_overlay.h',
            'smoothaf_diagnostics.h', 'smoothaf_monitor.h', 'smoothaf_episode.h', 'smoothaf_authorization.h'
        )
        foreach ($sourceFile in $sourceFiles) {
            Copy-Item (Join-Path $ProjectRoot ("src\$sourceFile")) $integration -Force
        }
        Copy-Item (Join-Path $ProjectRoot 'integration\Makefile') $integration -Force
        Copy-Item (Join-Path $ProjectRoot 'integration\README.rst') $integration -Force
        Copy-Item (Join-Path $ProjectRoot 'docker\generate-strings.py') $integration -Force
        Copy-Item (Join-Path $ProjectRoot 'docker\checkdep_py3.py') (Join-Path $legacyStage 'modules') -Force
        $buildId = "${ShortCommit}${BuildSuffix}-600D.102-obs-on"
        Set-Content -LiteralPath (Join-Path $integration 'smoothaf_build_id.h') -Value @(
            '#ifndef SMOOTHAF_BUILD_ID_H', '#define SMOOTHAF_BUILD_ID_H',
            "#define SMOOTHAF_BUILD_ID `"$buildId`"",
            '#define SMOOTHAF_BUILD_CONFIG "600D.102"',
            'static inline const char *smoothaf_build_id_value(void)', '{',
            '    return SMOOTHAF_BUILD_ID;', '}', '#endif'
        ) -Encoding ascii
        Copy-Item -LiteralPath $SymbolSource -Destination (Join-Path $legacyStage 'platform\600D.102\magiclantern.sym') -Force
        $mount = "type=bind,source=$stage,target=/src"
        Run-Docker @('run', '--rm', '--mount', $mount, '--workdir', '/src/legacy/modules/smoothaf', $Image, 'sh', '-c', 'make clean all PYTHON=python3 V=1 CFLAG_USER=-DSMOOTHAF_OBSERVABILITY_ENABLED=1')
        $built = Join-Path $integration 'smoothaf.mo'
        if (-not (Test-Path -LiteralPath $built -PathType Leaf)) { throw 'ARM verification completed without producing smoothaf.mo.' }
        $published = Publish-ArmVerifyArtifact -SourceModule $built -BuildId $buildId -Commit $ShortCommit
        Invoke-ArtifactsValidation $ArmVerifyArtifactsRoot
        Write-Output "ARM_VERIFY_SIZE=$($published.Size)"
        Write-Output "ARM_VERIFY_SHA256=$($published.Sha256)"
        Write-Output "ARM_VERIFY_BUILD_ID=$buildId"
        Write-Output "ARM_VERIFY_PATH=$($published.Path)"
        Write-Output "ARM_VERIFY_ARTIFACTS_ROOT=$ArmVerifyArtifactsRoot"
        Write-Output 'ARM_VERIFY=PASS'
    }
    finally {
        if (Test-Path -LiteralPath $stage) { Remove-Item -LiteralPath $stage -Recurse -Force }
    }
    exit 0
}

if ([string]::IsNullOrWhiteSpace($LegacyRoot)) { throw 'Set -LegacyRoot to a compatible Magic Lantern Legacy Lua Fix tree.' }
if ([string]::IsNullOrWhiteSpace($SymbolSource)) { throw 'Set -SymbolSource to the private 600D_102.SYM file.' }
if (-not (Test-Path -LiteralPath $LegacyRoot -PathType Container)) { throw "Legacy tree not found: $LegacyRoot" }
if (-not (Test-Path -LiteralPath $SymbolSource -PathType Leaf)) { throw "Symbol table not found: $SymbolSource" }

if ($Clean -and (Test-Path -LiteralPath $OutputRoot)) {
    Get-ChildItem -LiteralPath $OutputRoot -Filter '*.tmp' -File -ErrorAction SilentlyContinue | Remove-Item -Force
    if (Test-Path -LiteralPath $ModulePath) { Remove-Item -LiteralPath $ModulePath -Force }
}

$stage = Join-Path ([IO.Path]::GetTempPath()) ('smoothaf-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $stage | Out-Null
try {
    $legacyStage = Join-Path $stage 'legacy'
    Copy-Item -LiteralPath $LegacyRoot -Destination $legacyStage -Recurse -Force

    $integration = Join-Path $legacyStage 'modules\smoothaf'
    New-Item -ItemType Directory -Path $integration -Force | Out-Null
    Copy-Item (Join-Path $ProjectRoot 'src\smoothaf.c') $integration -Force
    Copy-Item (Join-Path $ProjectRoot 'src\smoothaf_core.h') $integration -Force
    Copy-Item (Join-Path $ProjectRoot 'src\smoothaf_algorithm.h') $integration -Force
    Copy-Item (Join-Path $ProjectRoot 'src\smoothaf_controller.h') $integration -Force
    Copy-Item (Join-Path $ProjectRoot 'src\smoothaf_direction.h') $integration -Force
    Copy-Item (Join-Path $ProjectRoot 'src\smoothaf_recovery.h') $integration -Force
    Copy-Item (Join-Path $ProjectRoot 'src\smoothaf_af_lifecycle.h') $integration -Force
    Copy-Item (Join-Path $ProjectRoot 'src\smoothaf_build_id.h') $integration -Force
    Copy-Item (Join-Path $ProjectRoot 'src\smoothaf_logger.h') $integration -Force
    Copy-Item (Join-Path $ProjectRoot 'src\smoothaf_logger.c') $integration -Force
    Copy-Item (Join-Path $ProjectRoot 'src\smoothaf_observability.h') $integration -Force
    Copy-Item (Join-Path $ProjectRoot 'src\smoothaf_observability.c') $integration -Force
    Copy-Item (Join-Path $ProjectRoot 'src\smoothaf_logger_fio.h') $integration -Force
    Copy-Item (Join-Path $ProjectRoot 'src\smoothaf_logger_fio.c') $integration -Force
    Copy-Item (Join-Path $ProjectRoot 'src\smoothaf_menu_toggle.h') $integration -Force
    Copy-Item (Join-Path $ProjectRoot 'src\smoothaf_task_lifecycle.h') $integration -Force
    Copy-Item (Join-Path $ProjectRoot 'src\smoothaf_d1.h') $integration -Force
    Copy-Item (Join-Path $ProjectRoot 'src\smoothaf_stage.h') $integration -Force
    Copy-Item (Join-Path $ProjectRoot 'src\smoothaf_measurement.h') $integration -Force
    Copy-Item (Join-Path $ProjectRoot 'src\smoothaf_measure_task.h') $integration -Force
    Copy-Item (Join-Path $ProjectRoot 'src\smoothaf_authorization.h') $integration -Force
    $commit = $ShortCommit
    $buildId = "${commit}${BuildSuffix}-600D.102"
    Set-Content -LiteralPath (Join-Path $integration 'smoothaf_build_id.h') -Value @("#ifndef SMOOTHAF_BUILD_ID_H", "#define SMOOTHAF_BUILD_ID_H", "#define SMOOTHAF_BUILD_ID `"$buildId`"", "#define SMOOTHAF_BUILD_CONFIG `"600D.102`"", "static inline const char *smoothaf_build_id_value(void)", "{", "    return SMOOTHAF_BUILD_ID;", "}", "#endif") -Encoding ascii
    Copy-Item (Join-Path $ProjectRoot 'src\smoothaf_start_af_presentation.h') $integration -Force
    Copy-Item (Join-Path $ProjectRoot 'src\smoothaf_overlay.h') $integration -Force
    Copy-Item (Join-Path $ProjectRoot 'src\smoothaf_diagnostics.h') $integration -Force
    Copy-Item (Join-Path $ProjectRoot 'src\smoothaf_monitor.h') $integration -Force
    Copy-Item (Join-Path $ProjectRoot 'src\smoothaf_episode.h') $integration -Force
    Copy-Item (Join-Path $ProjectRoot 'src\smoothaf_authorization.h') $integration -Force
    Copy-Item (Join-Path $ProjectRoot 'integration\Makefile') $integration -Force
    Copy-Item (Join-Path $ProjectRoot 'integration\README.rst') $integration -Force
    Copy-Item (Join-Path $ProjectRoot 'docker\generate-strings.py') $integration -Force
    Copy-Item (Join-Path $ProjectRoot 'docker\checkdep_py3.py') (Join-Path $legacyStage 'modules') -Force

    $symbolTarget = Join-Path $legacyStage 'platform\600D.102\magiclantern.sym'
    $symbolDir = Split-Path -Parent $symbolTarget
    if (-not (Test-Path -LiteralPath $symbolDir -PathType Container)) { throw "Legacy symbol directory not found: $symbolDir" }
    Copy-Item -LiteralPath $SymbolSource -Destination $symbolTarget -Force

    $mount = "type=bind,source=$stage,target=/src"
    Run-Docker @('run', '--rm', '--mount', $mount, '--workdir', '/src/legacy/modules/smoothaf', $Image, 'sh', '-c', 'make clean all PYTHON=python3 V=1')

    $built = Join-Path $integration 'smoothaf.mo'
    if (-not (Test-Path -LiteralPath $built -PathType Leaf)) { throw 'Legacy build completed without producing smoothaf.mo.' }
    New-Item -ItemType Directory -Path (Split-Path -Parent $ModulePath) -Force | Out-Null
    Copy-Item -LiteralPath $built -Destination $ModulePath -Force

    $bytes = [IO.File]::ReadAllBytes($ModulePath)
    $sha = ([BitConverter]::ToString(([Security.Cryptography.SHA256]::Create().ComputeHash($bytes))).Replace('-', '').ToLowerInvariant())
    $size = $bytes.Length
    Write-ArtifactMetadata -ArtifactPath $ModulePath -BuildId $buildId -Commit $ShortCommit -Target 'Canon 600D / 600D.102' -Obs 'OFF' -Size $size -Sha256 $sha -Status 'Build completed; physical execution not established; not a public release'
    Write-Output "SIZE=$size"
    Write-Output "SHA256=$sha"
    Write-Output "BUILD_ID=$buildId"
    $elf = Join-Path $integration 'smoothaf.elf'
    if (Test-Path -LiteralPath $elf -PathType Leaf) {
        $fileInfo = & docker @('run', '--rm', '--mount', $mount, $Image, 'sh', '-c', 'file /src/legacy/modules/smoothaf/smoothaf.elf')
        Write-Output "ELF=$fileInfo"
        $undefined = & docker @('run', '--rm', '--mount', $mount, $Image, 'sh', '-c', 'arm-none-eabi-nm -u /src/legacy/modules/smoothaf/smoothaf.elf')
        Write-Output 'UNDEFINED_SYMBOLS_BEGIN'
        $undefined | Write-Output
        Write-Output 'UNDEFINED_SYMBOLS_END'
    } else {
        Write-Output 'ELF=NOT_EMITTED_BY_LEGACY_BUILD'
        Write-Output 'UNDEFINED_SYMBOLS=NOT_AVAILABLE'
    }
    $strings = & docker @('run', '--rm', '--mount', $mount, $Image, 'sh', '-c', "strings -a /src/legacy/modules/smoothaf/smoothaf.mo | grep -F '$buildId'")
    if ($LASTEXITCODE -ne 0 -or -not ($strings -match [regex]::Escape($buildId))) { throw 'Final module does not contain the expected Build ID.' }
    $depPath = Join-Path $integration 'smoothaf.dep'
    if (-not (Test-Path -LiteralPath $depPath -PathType Leaf)) {
        throw "ARM build completed without producing smoothaf.dep."
    }
    $depCount = @(
        Get-Content -LiteralPath $depPath |
            Where-Object { -not [string]::IsNullOrWhiteSpace($_) }
    ).Count
    Write-Output "DEP=$depCount"

    if ($Release) {
        $releaseDir = Join-Path $OutputRoot ("releases\smoothaf-$sha")
        New-Item -ItemType Directory -Path $releaseDir -Force | Out-Null
        Copy-Item -LiteralPath $ModulePath -Destination (Join-Path $releaseDir 'smoothaf.mo') -Force
        Set-Content -LiteralPath (Join-Path $releaseDir 'SHA256.txt') -Value "$sha  smoothaf.mo" -Encoding ascii
        Write-Output "RELEASE=$releaseDir"
    }
    Invoke-ArtifactsValidation
}
finally {
    if (Test-Path -LiteralPath $stage) { Remove-Item -LiteralPath $stage -Recurse -Force }
}
