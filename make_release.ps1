<#
Makes a MusicReader release: a zip of the files a user needs, and, with -Publish,
the GitHub release at https://github.com/rlabbe/MusicReader/releases.

Steps for a new release

  1. Raise the version in MusicReader.rc. Four defines hold it: VER_FILEVERSION,
     VER_FILEVERSION_STR, VER_PRODUCTVERSION and VER_PRODUCTVERSION_STR.
  2. Commit and push init. The extern\ submodules must point at pushed commits.
  3. Open MusicReader.sln (not MusicReaderDev.sln), so the build uses the extern\
     submodules. Build Release x64. The post-build step copies MusicReader.exe
     and mupdf.dll into bin\. See BUILD.md.
  4. Make the zip, from a PowerShell prompt in the repository root:

         .\make_release.ps1

     The version comes from VER_FILEVERSION in MusicReader.rc, with trailing zero
     parts dropped down to major.minor: 2,0,0,0 gives MusicReader_2.0.zip in the
     repository root. Git ignores *.zip. The script stops if MusicReader.exe does
     not carry the same version, which catches a build made before the change to
     MusicReader.rc.
  5. Unzip it into an empty directory and run MusicReader.exe from there.
  6. Publish:

         .\make_release.ps1 -Publish

     gh creates the tag (2.0) on GitHub at the pushed head of init, and uploads
     the zip. gh must be installed and logged in (gh auth login). Edit the notes
     on the release page afterwards, or pass -Notes.

What the zip holds

  The files go under a MusicReader\ directory in the zip, so unzipping makes one
  directory.

  MusicReader.exe  Qt and the C runtime are linked statically (/MT), so no Qt
                   DLLs and no Visual C++ redistributable are needed.
  mupdf.dll        mupdf is a DLL so that its harfbuzz cannot collide with the
                   harfbuzz inside the static Qt. See BUILD.md.
  Bravura.otf      The music symbol font, taken from bin\. Music symbol
                   annotations require Bravura to be installed; the user
                   installs it from this file.
  documentation\   The images and tour.dat that the tour dialog reads. They are
                   taken from the source documentation\ directory with the
                   patterns the post-build step copies (*.png, *.svg, *.dat), so
                   old files left in bin\documentation are not shipped.

  Not shipped:
    PolyMetronome.exe, MarginEditor.exe  separate programs
    PolyMetronomeLib.dll                 the metronome is linked statically
    MusicReader.log, MusicReader.config  MusicReader creates them on first start
    todo.txt

Earlier releases: 1.1 (2025-10-06) and V1.0 (2025-09-23) shipped Qt as DLLs.
#>

param(
    [switch] $Publish,
    [string] $Notes = "Unzip into a directory to install, and create a shortcut to MusicReader.exe if you like. Install Bravura.otf to use the music symbols."
)

$ErrorActionPreference = 'Stop'
Set-Location $PSScriptRoot

$bin = Join-Path $PSScriptRoot 'bin'
$exe = Join-Path $bin 'MusicReader.exe'

# The post-build step writes the exe and the DLL, so a missing one means the build failed or was not run.
$files = @(
    $exe
    Join-Path $bin 'mupdf.dll'
    Join-Path $bin 'Bravura.otf'
)
foreach ($file in $files) {
    if (-not (Test-Path $file)) { throw "Missing $file" }
}

$rc = Get-Content (Join-Path $PSScriptRoot 'MusicReader.rc') -Raw
if ($rc -notmatch '#define\s+VER_FILEVERSION\s+(\d+),(\d+),(\d+),(\d+)') {
    throw "VER_FILEVERSION not found in MusicReader.rc"
}
$wanted = [version]"$($Matches[1]).$($Matches[2]).$($Matches[3]).$($Matches[4])"

# A mismatch means the exe was built before the last change to MusicReader.rc.
$built = [version](Get-Item $exe).VersionInfo.FileVersion
if ($built -ne $wanted) {
    throw "MusicReader.exe is version $built, but MusicReader.rc is $wanted. Rebuild Release x64."
}

# The tag and zip name drop trailing zero parts but keep major.minor: 2.0.0.0 is 2.0, 2.0.1.0 is 2.0.1.
$parts = [System.Collections.Generic.List[int]]@($wanted.Major, $wanted.Minor, $wanted.Build, $wanted.Revision)
while ($parts.Count -gt 2 -and $parts[-1] -eq 0) { $parts.RemoveAt($parts.Count - 1) }
$Version = $parts -join '.'
$zip = Join-Path $PSScriptRoot "MusicReader_$Version.zip"

$documentation = Get-ChildItem (Join-Path $PSScriptRoot 'documentation') -File |
    Where-Object { $_.Extension -in '.png', '.svg', '.dat' }

Add-Type -AssemblyName System.IO.Compression.FileSystem
if (Test-Path $zip) { Remove-Item $zip }
$archive = [System.IO.Compression.ZipFile]::Open($zip, 'Create')
try {
    foreach ($file in $files) {
        $entry = 'MusicReader/' + (Split-Path $file -Leaf)
        [System.IO.Compression.ZipFileExtensions]::CreateEntryFromFile($archive, $file, $entry, 'Optimal') | Out-Null
    }
    foreach ($file in $documentation) {
        $entry = 'MusicReader/documentation/' + $file.Name
        [System.IO.Compression.ZipFileExtensions]::CreateEntryFromFile($archive, $file.FullName, $entry, 'Optimal') | Out-Null
    }
}
finally {
    $archive.Dispose()
}
Write-Host ("Wrote {0}, {1:N1} MB, {2} files" -f $zip, ((Get-Item $zip).Length / 1MB), ($files.Count + $documentation.Count))

if (-not $Publish) {
    Write-Host "Unzip and test it, then run again with -Publish."
    exit 0
}

# gh tags the head of init on GitHub, so the build must come from that same commit.
$head = git rev-parse HEAD
$pushed = git rev-parse origin/init
if ($head -ne $pushed) {
    throw "HEAD ($head) is not origin/init ($pushed). Push init, rebuild, and run again."
}
if (git status --porcelain --untracked-files=no) {
    throw "The working tree has uncommitted changes. Commit and push them, rebuild, and run again."
}

gh release create $Version $zip --repo rlabbe/MusicReader --target init --title "Release $Version" --notes $Notes
if ($LASTEXITCODE -ne 0) { throw "gh release create failed" }
