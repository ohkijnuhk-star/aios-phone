param(
  [string]$Root = 'D:\hermese\llm-asm-study\lcsrc\llama.cpp-b13523',
  [string]$OutSo = 'D:\hermese\llm-asm-study\neon-ternary\build\libggml-cpu-android_armv8.0_1.so'
)
$ErrorActionPreference = 'Continue'
$ndkbin = 'D:\hermese\sandbox\ndk\android-ndk-r27b\toolchains\llvm\prebuilt\windows-x86_64\bin'
$cc  = Join-Path $ndkbin 'aarch64-linux-android29-clang.cmd'
$cxx = Join-Path $ndkbin 'aarch64-linux-android29-clang++.cmd'

$gsrc = Join-Path $Root 'ggml\src'
$objdir = Join-Path (Split-Path $OutSo) 'obj'
New-Item -ItemType Directory -Force -Path $objdir | Out-Null

$srcs = @(
  'ggml-cpu\ggml-cpu.c',
  'ggml-cpu\ggml-cpu.cpp',
  'ggml-cpu\repack.cpp',
  'ggml-cpu\hbm.cpp',
  'ggml-cpu\quants.c',
  'ggml-cpu\traits.cpp',
  'ggml-cpu\binary-ops.cpp',
  'ggml-cpu\unary-ops.cpp',
  'ggml-cpu\vec.cpp',
  'ggml-cpu\ops.cpp',
  'ggml-cpu\arch\arm\quants.c',
  'ggml-cpu\arch\arm\repack.cpp',
  'ggml-cpu\arch\arm\cpu-feats.cpp',
  'ggml-cpu\tiled\tiled.cpp',
  'ggml-cpu\tiled\tiled-kernel.cpp',
  'ggml-cpu\llamafile\sgemm.cpp'
)

$incs = @('-I', $gsrc, '-I', (Join-Path $gsrc 'ggml-cpu'), '-I', (Join-Path $Root 'ggml\include'), '-I', (Join-Path $Root 'include'))
$defs = @('-D_GNU_SOURCE', '-DGGML_BACKEND_DL', '-DGGML_BACKEND_BUILD', '-DGGML_BACKEND_SHARED', '-DGGML_USE_CPU_REPACK', '-DGGML_USE_LLAMAFILE')
$arch = @('-march=armv8-a', '-O3', '-fPIC', '-ffunction-sections', '-fdata-sections')

$objs = @()
$fail = 0
foreach ($s in $srcs) {
  $full = Join-Path $gsrc $s
  $obj = Join-Path $objdir (($s -replace '[\\/]', '_') + '.o')
  $objs += $obj
  $isCpp = $s -like '*.cpp'
  $compiler = if ($isCpp) { $cxx } else { $cc }
  $std = if ($isCpp) { '-std=gnu++17' } else { '-std=gnu11' }
  $out = & $compiler @arch $std @defs @incs -c $full -o $obj 2>&1 | Out-String
  if ($LASTEXITCODE -ne 0) {
    "FAIL $s"
    ($out -split "`n" | Select-Object -First 12) | ForEach-Object { "   $_" }
    $fail++
  } else {
    "ok   $s"
  }
}
"编译失败数: $fail"
if ($fail -eq 0) {
  $baseLib = 'D:\hermese\llm-asm-study\dl\x-arm64\llama-b13523'
  $linkOut = & $cxx @arch -shared -o $OutSo @objs ('-L' + $baseLib) -lggml-base 2>&1 | Out-String
  if ($LASTEXITCODE -ne 0) { "LINK FAIL"; ($linkOut -split "`n" | Select-Object -First 25) | ForEach-Object { "   $_" } }
  else { "LINK OK: {0:N2} MB" -f ((Get-Item $OutSo).Length/1MB) }
}


