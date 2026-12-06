# Benchmark dataset licenses

`bench/datasets/` is gitignored. `bench/fetch.sh` fills it. v1 needs datasets with **QR or Code 128** decode
ground truth whose terms allow commercial use (docs/00: Apache-2.0 project; derived weights must be redistributable).
Last reviewed: 2026-11-26 (agent C).

## Used (fetched / generated automatically)
| Set | Dir | Content | License | Status |
|---|---|---|---|---|
| zxing-cpp blackbox samples | `zxing-samples/` (`zxing-qrcode-{1..4}`, `zxing-code128-{1,2}`, `zxing-none-{1,2}`) | 136 QR + 22 Code128 stills with expected text, 46 no-code stills | Apache-2.0 (vendored in `third_party/zxing-cpp/test/samples`) | **auto** (copied + converted to gray PNG by `fetch.sh`) |
| ml/synth bench sets | `synth-quick/`, `synth-full/` | procedural, fixed seed | ours (Apache-2.0). Uses only `segno` (BSD-3-Clause) as the QR encoder and procedural backgrounds | **auto** (`python3 -m ml.synth --bench quick\|full`) |

## Researched, not downloaded ("manual")
The license entries marked *(index)* come from the community index https://github.com/BenSouchet/barcode-datasets and were
**not** confirmed on the upstream page. Confirm them upstream before any download.

| Set | Symbologies | Size | URL | License | Decision |
|---|---|---|---|---|---|
| WWU Muenster BarcodeDB | EAN-13 / UPC-A | 1055 | https://www.uni-muenster.de/PRIA/en/forschung/index.shtml | CC BY-NC-ND 4.0 *(index)* | **excluded**: non-commercial, and no QR/C128 |
| ArTe-Lab Medium Barcode 1D #1/#2, Hough 1D | EAN-13 | 215 / 215 / 366 | http://artelab.dista.uninsubria.it/downloads/datasets/barcode/medium_barcode_1d/medium_barcode_1d.html | CC BY 3.0 (stated on the ArTe-Lab downloads page) | **manual**: the terms are clear but the set is EAN-only (out of v1 scope). Useful later for 1D localizer recall |
| Dubská QR datasets #1/#2 (BUT FIT) | QR | 410 / 400 | http://www.fit.vutbr.cz/research/groups/graph/pclines/pub_page.php?id=2012-JRTIP-MatrixCode | CC BY 4.0 *(index)* | **manual**: confirm upstream; detection masks only, no decode text |
| Szentandrási QR (BUT FIT) | QR | 116 | http://www.fit.vutbr.cz/research/groups/graph/pclines/pub_page.php?id=2012-SCCG-QRtiles | CC BY 4.0 *(index)* | **manual** |
| ParcelBar (CMU) | Code 128 | 844 | https://cmu.to/BenchmarkBarcodeDatasets | CC BY 4.0 *(index)* | **manual, high value**: real Code128 parcels. Confirm license and ground-truth text |
| InventBar (CMU) | EAN-13, GS1-128 | 527 | https://cmu.to/BenchmarkBarcodeDatasets | CC BY 4.0 *(index)* | **manual, high value** for GS1-128 |
| BarBeR (UniMoRe) | 14 1D incl. Code 128, QR, DM, ... | 8748 | https://ditto.ing.unimore.it/barber | not stated (account required, aggregates other sets with mixed licenses) | **manual**: unclear terms |
| QR-DN1.0 | QR | 6750 | https://data.mendeley.com/datasets/t2bdr663ms/2 | CC BY 4.0 *(index)* | **manual** |
| Bodnár-Huawei Syn10k | QR (synthetic) | 10100 | http://www.inf.u-szeged.hu/~bodnaar/barcode_database/ | CC BY 4.0 *(index)* | **manual** (we have our own synth) |
| SBD synthetic | many, incl. QR + Code 128 | 100k | https://github.com/viplabB/SBD | CC BY 4.0 *(index)* | **manual** (synthetic, overlaps ml/synth) |
| SmartEngines (MIDV-style) barcodes | 1D incl. Code 128 | 51k | DOI 10.1117/12.2587628 | CC BY 4.0 *(index)* | **manual**: no download link found |

## Never
- Any set marked NC (non-commercial) or ND, for training. NC sets may only be used for private evaluation, and their numbers must not be published.
