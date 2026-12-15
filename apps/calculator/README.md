<img src="src/logo.svg" width="96" alt="">

# Kalkylator

A small, fast replacement for the Windows Calculator. Plain C and Win32: one ~260 KB `kalkylator.exe`, no installer, no runtime dependencies, ~2 MB of memory, starts in well under 100 ms.

## Features

- **Standard** mode (Alt+1) evaluates left to right like Windows Calculator: `2 + 3 × 4 = 20`.
- **Scientific** mode (Alt+2) respects operator precedence and parentheses: `2 + 3 × 4 = 14`.
- Functions: x², x³, √x, ∛x, xʸ, ʸ√x, 10ˣ, 2ˣ, eˣ, log, ln, logᵧx, 1/x, |x|, n! (gamma for non-integers), mod, exp notation, π, e, sin/cos/tan with inverse (2nd) and hyperbolic (HYP) variants in degrees, radians or gradians.
- `%`, repeated `=`, operator replacement, CE / C / backspace, +/− — same behavior as Windows Calculator.
- Memory: MC, MR, M+, M−, MS.
- History panel (Ctrl+H): click an entry to reuse its result.
- Copy / paste (Ctrl+C / Ctrl+V). Pasting an expression such as `12+5*3=` types it in.
- Uses your locale's decimal and digit-grouping symbols. Remembers mode, angle unit, window position and history panel.

Results are IEEE double precision, shown to 15 significant digits.

## Keyboard

| Key | Action | Key | Action |
|---|---|---|---|
| `0-9` `.` `,` | digits, decimal | `Enter` `=` | equals |
| `+ - * /` | operators | `Esc` / `Del` | C / CE |
| `^` / `y` | xʸ / ʸ√x | `Backspace` | delete digit |
| `%` | percent (std) / mod (sci) | `F9` | +/− |
| `( )` | parentheses | `!` | n! |
| `q` / `#` / `@` | x² / x³ / √x | `r` | 1/x |
| `s` `o` `t` | sin cos tan | `l` / `n` | log / ln |
| `p` | π | `e` `x` | exp |
| `F3` `F4` `F5` | deg / rad / grad | `Ctrl+M R P Q L` | MS MR M+ M− MC |

## Build

Requires Visual Studio 2022 (or Build Tools) with the C++ workload.

```
build.bat
```

Runs the engine self-test (`src/test.c`), then writes `build\kalkylator.exe`.

## Layout

- `src/engine.c` — calculator logic, no Win32
- `src/main.c` — window, buttons, keyboard, clipboard
- `src/test.c` — engine self-test
