"""ml.synth: synthetic QR / Code 128 frames with a camera degradation model.

Stable API (see README.md):
    render_sample(rng, symbology, conditions, size=(W, H)) -> (img uint8[H, W], labels)
    CONDITIONS          bucket name -> condition overrides (docs/07 buckets)
    make_bench_set(out_dir, seed, suite="quick")
    random_conditions(rng, size)   training augmentation mix (docs/05)
"""
from .bench import SUITES, contact_sheet, make_bench_set
from .code128 import code128_modules, codewords, encode_code128
from .conditions import BENCH_BUCKETS, CONDITIONS, random_conditions
from .encoders import SYMBOLOGIES, escape_text, random_text, symbol_matrix
from .render import DEFAULTS, render_sample

__all__ = ["render_sample", "CONDITIONS", "BENCH_BUCKETS", "make_bench_set", "random_conditions", "DEFAULTS",
           "SUITES", "contact_sheet", "encode_code128", "code128_modules", "codewords", "symbol_matrix",
           "random_text", "escape_text", "SYMBOLOGIES"]
__version__ = "1.0"
