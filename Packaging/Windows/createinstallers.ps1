$VersionMajorMatch=Select-String "^#define\s*VKQUAKE_VERSION_MAJOR\s*([0-9.]*)" "../../Quake/quakever.h"
$VersionMajor=$VersionMajorMatch.Matches.groups[1].value
$VersionMinorMatch=Select-String "^#define\s*VKQUAKE_VERSION_MINOR\s*([0-9.]*)" "../../Quake/quakever.h"
$VersionMinor=$VersionMinorMatch.Matches.groups[1].value
$PatchVersionMatch=Select-String "^#define\s*VKQUAKE_VER_PATCH\s*([0-9.]*)" "../../Quake/quakever.h"
$PatchVersion=$PatchVersionMatch.Matches.groups[1].value
$SuffixMatch=Select-String "^#define\s*VKQUAKE_VER_SUFFIX\s*`"([^`"]*)" "../../Quake/quakever.h"
$Suffix=$SuffixMatch.Matches.groups[1].value
$Version=$VersionMajor + '.' + $VersionMinor + '.' + $PatchVersion + $Suffix
$SrcDirX64="..\..\Windows\VisualStudio\Build-vkQuake\x64\Release"

# Cleanup
Del "vkQuake-*.exe"
Del "vkQuake-*.zip"

# Clean & build binaries
msbuild ..\..\Windows\VisualStudio\vkquake.sln /target:Clean /target:Build /property:Configuration=Release /property:Platform=x64
if ($LASTEXITCODE -ne 0) { throw "The build failed" }

# Create NSIS exe installers
$Nsis="C:\Program Files (x86)\NSIS\Bin\makensis.exe"
$NsisArguments = '-V4 -DSRCDIR="' + $SrcDirX64 + '" -DPLATFORM=windows_x64 -DVERSION=' + $Version + ' vkQuake.nsi'
$Process = Start-Process -Wait -NoNewWindow -PassThru -FilePath $Nsis -ArgumentList $NsisArguments
if ($Process.ExitCode -ne 0) { throw "The installer could not be built" }

# Create zip files
$compress = @{
  Path = "$SrcDirX64\*.exe", "$SrcDirX64\vkQuake.pdb", "$SrcDirX64\*.dll", "..\..\LICENSE.txt", "..\..\Windows\codecs\LICENSE.opus.txt"
  CompressionLevel = "Optimal"
  DestinationPath = "vkQuake-" + $Version + "_windows_x64.zip"
}
Compress-Archive @compress
