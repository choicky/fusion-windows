# R77 · Windows candidate colour trial on 7700

**Stop at step 1.** Both software targets exceed the 15 MB private-byte limit even after warming an ordinary candidate window. This is trial evidence only. No product, build, assertion or upstream change. No installation or real input.

## Box diagnosis

With the R75 DrawTextW flags at a 22 px em, enhanced metafile font records showed fallback from Microsoft YaHei UI to Segoe UI Emoji for both U+1F3F3 and U+1F464. IDWriteFontFace::GetGlyphIndices on the selected faces gave these local glyph IDs in that order:

|Face|White flag|Bust|
|---|---:|---:|
|Microsoft YaHei UI|0|0|
|Segoe UI Emoji|0x42e|0x4e8|
|Segoe UI Symbol|0xf16|0xdc5|

Drawing 0x42e directly with ExtTextOutW and ETO_GLYPH_INDEX reproduced the wide hollow rectangle. Glyph zero gave a narrower missing-glyph box. 0x4e8 gave a silhouette. GDI exposes the monochrome outline, so the flag can look missing even though this font covers it. Explicit Segoe UI Symbol drew a flag with a pole. These IDs describe this machine only.

The pinned 051c59475a6d74837ac454b5d6be8410da822146 symbols map supplies U+1F3F3 without VS16. The shipped sc.dict dump had 23 exact yi'yi entries, zero single-code-point results and zero corresponding symbol keys. The other screenshot remains unidentified. No personal dictionary was inspected.

## Measurements

Windows x64, MSVC /O2 /MD C++20 on 7700. Base 51f7edac686b049d82d0b380f0cd89af478c1725. A scratch copy of r75_candidate_bench added synthetic fixtures, first-call and worst-case reporting. Baseline product sources were unchanged. Both prototypes used the same benchmark, display injection and owner cycle. The trial replaced only leading fixture emoji painting in a scratch panel translation unit. It left geometry, GDI measurement and the detail painter intact. Detail-on timings include the existing popup cost. These are feasibility measurements, not full-renderer acceptance.

Trial used a software ID2D1DCRenderTarget. The one improvement tried a 64×64 software WIC bitmap target and CopyPixels to avoid DC binding and intermediate surfaces. Both lazily resolved System32 D2D/DWrite factories, requested colour text and grayscale antialiasing on transparent premultiplied BGRA, used Segoe UI Emoji with VS16 on text-default fixtures, and AlphaBlend with a 32-entry FIFO. Pixel probes found chromatic and partial-alpha pixels. Plain runs ended with neither DLL loaded. Both emoji paths loaded d3d11.dll and the WIC probe also observed d3d10warp.dll and dxgi.dll. Module presence does not establish hardware GPU use. No hardware target was requested.

[All timing cells in ms](r77-trial.csv) include median, nearest-rank p95 and worst. Fixed runs used ten entries with and without detail. Varying runs used five, without detail. The fixture set led with U+1F3F3, U+1F464, U+1F442, U+2600, U+1F441, U+1F600, U+1F34E, U+1F41F, U+1F408 and U+1F415. Varying appended 1–4 ideographs after emoji versus 1–8 on plain pages, plus 11 vertically. The first exploratory 1–8 emoji run hit the width cap. All measured builds used the shorter range with the original changing-width assertion intact.

Each configuration used 124 cycles, owner interval 20, work area 2000×600, 96 and 192 dpi. Per metric and layout, cold in the CSV means the first four cycles, warm the remaining 120. Show includes first paint. Paint is independently forced. Across 36 warm comparisons per content type:

|Gate|DC|WIC|
|---|---|---|
|Plain median within max(5%, 0.05 ms)|33/36, missed 192 dpi scroll fixed detail show and paint and varying show|36/36|
|Emoji median delta ≤2 ms, p95 delta ≤4 ms|36/36, maxima +1.873 / +3.982 ms|36/36, maxima −0.139 / +3.178 ms|
|Fresh process first emoji ≤80 ms, target 40 ms|Within limit, missed target|Within limit, missed target|
|Private bytes after 200 ≤15 MB|Failed|Failed|

In the table below, cold is the first horizontal emoji show through paint in a new process at 96 dpi (ms). Memory is the increase in PrivateUsage (MiB). The mem probe draws directly at 32 px. The view probe first shows six plain pages, then changes the first candidate and paints the real panel each time. Each block repeats the same 200 distinct scalars U+1F300–U+1F3C7. Medians show no sustained growth across five passes, but already exceed the cap in the first. With n ≤10 the nearest-rank p95 equals the maximum. Base is GDI, trial is DC, wic is the single revision.

|Build|Probe|Draws|Processes|Median|p95|Worst|
|---|---|---:|---:|---:|---:|---:|
| base | cold | 0 | 10 | 10.182 | 13.400 | 13.400 |
| trial | cold | 0 | 10 | 64.179 | 66.428 | 66.428 |
| trial | mem | 200 | 10 | 25.898 | 28.828 | 28.828 |
| trial | mem | 400 | 10 | 26.145 | 29.715 | 29.715 |
| trial | mem | 600 | 10 | 26.047 | 29.715 | 29.715 |
| trial | mem | 800 | 10 | 25.828 | 29.758 | 29.758 |
| trial | mem | 1000 | 10 | 25.906 | 28.180 | 28.180 |
| trial | view | 200 | 5 | 26.691 | 27.703 | 27.703 |
| trial | view | 400 | 5 | 26.723 | 28.082 | 28.082 |
| trial | view | 600 | 5 | 26.734 | 28.746 | 28.746 |
| trial | view | 800 | 5 | 26.738 | 28.336 | 28.336 |
| trial | view | 1000 | 5 | 26.363 | 28.352 | 28.352 |
| wic | cold | 0 | 10 | 61.327 | 77.188 | 77.188 |
| wic | mem | 200 | 10 | 26.174 | 27.672 | 27.672 |
| wic | mem | 400 | 10 | 26.303 | 27.840 | 27.840 |
| wic | mem | 600 | 10 | 26.143 | 27.922 | 27.922 |
| wic | mem | 800 | 10 | 26.113 | 26.988 | 26.988 |
| wic | mem | 1000 | 10 | 25.852 | 27.598 | 27.598 |
| wic | view | 200 | 5 | 28.336 | 29.156 | 29.156 |
| wic | view | 400 | 5 | 27.516 | 29.223 | 29.223 |
| wic | view | 600 | 5 | 27.598 | 28.191 | 28.191 |
| wic | view | 800 | 5 | 27.750 | 28.363 | 28.363 |
| wic | view | 1000 | 5 | 27.777 | 28.469 | 28.469 |

## Owner decision pending

The smallest box-only experiment would select Segoe UI Symbol for an isolated U+1F3F3 in candidate body measurement and drawing in both surfaces, restoring the original GDI font immediately. Leave sequences, ordinary text and commit bytes alone. Verify the font and glyph locally and retain today's fallback if unavailable. This would give a monochrome flag. It does not solve colour or the unidentified yi yi case. No fallback has been implemented.

## DirectWrite-only trial · owner follow-up

**Stopped again at the performance gate.** The original baseline and both earlier targets remain in [the CSV](r77-trial.csv). The three dw columns use the same units and configuration. The new probe reused the R75 harness, Release flags, owner cycle, synthetic pages and unchanged GDI detail path described above. It replaced only the scratch leading-emoji painter. No test-only code entered the product tree.

|Gate|DirectWrite result|
|---|---|
|Plain median|36/36 within max(5%, 0.05 ms). No dwrite.dll loaded. No plain cell triggered interleaved reruns.|
|First emoji, 10 fresh processes|12.789 ms median, 17.7231 ms p95 and worst. Within 40 ms target.|
|Warm emoji median|36/36 within +2 ms. Largest delta −0.03545 ms.|
|Warm emoji p95|35/36 within +4 ms. One +4.321 ms miss.|
|Private bytes, 200 distinct emoji|Well below 15 MB in both probes across five passes.|
|Appearance|Inspected the full-size synthetic PNG below. Complete outlines, no obvious fringe or clipped edge.|

The miss was horizontal, fixed, 192 dpi, detail on, 120 warm samples each. Times in ms:

|Metric|Base median / p95 / worst|DirectWrite median / p95 / worst|
|---|---|---|
|Show through paint|4.343 / 5.3473 / 14.1096|3.7476 / 9.6683 / 12.5855|
|Paint only|3.18785 / 3.7246 / 5.2179|2.6526 / 3.173 / 11.5563|

This identifies the missed threshold without establishing causation. The paint-only p95 decreased. No outlier exclusion, relaxed threshold or fallback.

### Private bytes and module inventory

Cumulative private-byte deltas in new test processes. dw-break uses the 32 px drawing probe. dw-view warms the real CandidateView with six ordinary shows. LOAD and FACTORY start immediately before LoadLibraryExW. FIRSTMEM and subsequent counts start at the beginning of the drawing loop, including lazy loading. The 200 distinct scalars repeat over five passes. Nearest-rank p95 equals worst for these sample counts.

|Probe|Stage|Processes|Median bytes|p95 bytes|Worst bytes|
|---|---|---:|---:|---:|---:|
| dw-break | LOAD | 10 | 73728 | 73728 | 73728 |
| dw-break | FACTORY | 10 | 143360 | 151552 | 151552 |
| dw-break | FIRSTMEM | 10 | 385024 | 389120 | 389120 |
| dw-break | MEM 200 | 10 | 536576 | 548864 | 548864 |
| dw-break | MEM 400 | 10 | 546816 | 552960 | 552960 |
| dw-break | MEM 600 | 10 | 546816 | 552960 | 552960 |
| dw-break | MEM 800 | 10 | 546816 | 552960 | 552960 |
| dw-break | MEM 1000 | 10 | 546816 | 552960 | 552960 |
| dw-view | LOAD | 5 | 73728 | 73728 | 73728 |
| dw-view | FACTORY | 5 | 151552 | 184320 | 184320 |
| dw-view | FIRSTMEM | 5 | 278528 | 360448 | 360448 |
| dw-view | MEM 200 | 5 | 462848 | 745472 | 745472 |
| dw-view | MEM 400 | 5 | 462848 | 749568 | 749568 |
| dw-view | MEM 600 | 5 | 466944 | 749568 | 749568 |
| dw-view | MEM 800 | 5 | 495616 | 778240 | 778240 |
| dw-view | MEM 1000 | 5 | 495616 | 778240 | 778240 |

Module snapshots before lazy loading and after 200 draws found dwrite.dll and bcryptPrimitives.dll newly present for dw-view. The isolated drawing probe also added TextShaping.dll and combase.dll. The independent image probe additionally observed RPCRT4.dll and msvcrt.dll. No new Direct2D, Direct3D, DXGI or WindowsCodecs module was observed. PNG encoding happened in a separate process.

### Drawing evidence

IDWriteTextLayout shaped each whole fixture. A test IDWriteTextRenderer enumerated TranslateColorGlyphRun layers in order, using the role foreground for palette index 0xFFFF. IDWriteGlyphRunAnalysis supplied grayscale coverage, multiplied by layer alpha and composed source-over into a premultiplied BGRA DIB. A 32-entry cache supplied GDI AlphaBlend.

![DirectWrite fixture rendering at 80 px on light, dark and accent](r77-directwrite.png)

From left, white flag, bust, ear, family, thumb with skin tone, US regional pair and keycap. The flat layer counts were 2, 4, 2, 45, 2, 0 and 2. The white flag has a distinct pole and pale fill. The dark bust has relatively low contrast against dark grey. The family remained grouped. The regional pair produced DWRITE_E_NOCOLOR and two letters in the foreground colour, consistent with the local font's lack of colour layers for this pair. This is a renderer probe, not a production screenshot.

### Owner decision pending

The owner declined the monochrome-only proposal from the first trial. The +4.321 ms show p95 result exceeds the unchanged limit. No product implementation, fallback or release. The unidentified yi yi case remains open.
