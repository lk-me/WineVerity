#!/usr/bin/env python3
"""
Automatically generates WineVerity's Apple-style squircle SVG vector icon and
multi-resolution hicolor PNG icons (16, 32, 48, 64, 128, 256, 512 px).

Uses ImageMagick `convert` (or a compiled Qt5 renderer if provided via --qt-renderer)
to render sharp supersampled PNG icons from the master vector artwork.
"""

import argparse
import shutil
import subprocess
import sys
from pathlib import Path

SVG_CONTENT = """<?xml version="1.0" encoding="UTF-8"?>
<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 512 512" width="512" height="512">
  <defs>
    <linearGradient id="appleBg" x1="0%" y1="0%" x2="100%" y2="100%">
      <stop offset="0%" stop-color="#24A8FF"/>
      <stop offset="46%" stop-color="#0A7AFF"/>
      <stop offset="100%" stop-color="#5E5CE6"/>
    </linearGradient>
    <radialGradient id="auroraGlow" cx="26%" cy="86%" r="62%">
      <stop offset="0%" stop-color="#30D158" stop-opacity="0.42"/>
      <stop offset="55%" stop-color="#32ADE6" stop-opacity="0.16"/>
      <stop offset="100%" stop-color="#32ADE6" stop-opacity="0"/>
    </radialGradient>
    <linearGradient id="glassSheen" x1="0%" y1="0%" x2="0%" y2="100%">
      <stop offset="0%" stop-color="#FFFFFF" stop-opacity="0.30"/>
      <stop offset="100%" stop-color="#FFFFFF" stop-opacity="0.02"/>
    </linearGradient>
    <linearGradient id="shieldFill" x1="0%" y1="0%" x2="0%" y2="100%">
      <stop offset="0%" stop-color="#FFFFFF" stop-opacity="0.32"/>
      <stop offset="100%" stop-color="#FFFFFF" stop-opacity="0.13"/>
    </linearGradient>
    <radialGradient id="liveDot" cx="35%" cy="35%" r="70%">
      <stop offset="0%" stop-color="#5CEE80"/>
      <stop offset="100%" stop-color="#28C755"/>
    </radialGradient>
    <clipPath id="squircleClip">
      <path d="M 133.5,28.5 L 378.5,28.5
               C 458.5,28.5 478.5,48.5 478.5,128.5
               L 478.5,373.5
               C 478.5,453.5 458.5,473.5 378.5,473.5
               L 133.5,473.5
               C 53.5,473.5 33.5,453.5 33.5,373.5
               L 33.5,128.5
               C 33.5,48.5 53.5,28.5 133.5,28.5 Z"/>
    </clipPath>
    <filter id="softShadow" x="-12%" y="-10%" width="124%" height="128%">
      <feDropShadow dx="0" dy="10" stdDeviation="12" flood-color="#0C1838" flood-opacity="0.28"/>
    </filter>
    <filter id="emblemShadow" x="-15%" y="-15%" width="130%" height="135%">
      <feDropShadow dx="0" dy="8" stdDeviation="7" flood-color="#081644" flood-opacity="0.28"/>
    </filter>
  </defs>

  <!-- Apple Squircle Glass Body -->
  <g filter="url(#softShadow)">
    <path d="M 133.5,28.5 L 378.5,28.5
             C 458.5,28.5 478.5,48.5 478.5,128.5
             L 478.5,373.5
             C 478.5,453.5 458.5,473.5 378.5,473.5
             L 133.5,473.5
             C 53.5,473.5 33.5,453.5 33.5,373.5
             L 33.5,128.5
             C 33.5,48.5 53.5,28.5 133.5,28.5 Z"
          fill="url(#appleBg)"/>
  </g>

  <!-- Clipped Inner Glass Layers -->
  <g clip-path="url(#squircleClip)">
    <rect x="33.5" y="28.5" width="445" height="445" fill="url(#auroraGlow)"/>
    <path d="M 10,10 L 502,10 L 502,224 Q 256,288 10,190 Z" fill="url(#glassSheen)"/>

    <!-- Frosted Glass Verification Shield -->
    <g filter="url(#emblemShadow)">
      <path d="M 256,113
               C 311,119 361,135 381,152
               L 381,240
               C 381,323 316,370 256,395
               C 196,370 131,323 131,240
               L 131,152
               C 151,135 201,119 256,113 Z"
            fill="url(#shieldFill)"
            stroke="#FFFFFF"
            stroke-opacity="0.78"
            stroke-width="9"
            stroke-linejoin="round"/>
    </g>

    <!-- Luminous Crisp Checkmark -->
    <path d="M 198,255 L 243,303 L 321,208"
          fill="none"
          stroke="#061C56"
          stroke-opacity="0.28"
          stroke-width="38"
          stroke-linecap="round"
          stroke-linejoin="round"
          transform="translate(0, 8)"/>
    <path d="M 198,255 L 243,303 L 321,208"
          fill="none"
          stroke="#FFFFFF"
          stroke-width="35"
          stroke-linecap="round"
          stroke-linejoin="round"/>

    <!-- Apple Live Verified Green Badge Dot -->
    <circle cx="346" cy="334" r="31" fill="url(#liveDot)" stroke="#FFFFFF" stroke-width="9"/>
  </g>

  <!-- Subtle Inner Specular Rim -->
  <path d="M 135,31.5 L 377,31.5
           C 455,31.5 475.5,52 475.5,130
           L 475.5,372
           C 475.5,450 455,470.5 377,470.5
           L 135,470.5
           C 57,470.5 36.5,450 36.5,372
           L 36.5,130
           C 36.5,52 57,31.5 135,31.5 Z"
        fill="none"
        stroke="#FFFFFF"
        stroke-opacity="0.38"
        stroke-width="5"/>
</svg>
"""

SIZES = [16, 32, 48, 64, 128, 256, 512]


def main() -> int:
    parser = argparse.ArgumentParser(description="Generate WineVerity Apple-style SVG & multi-size PNG icons.")
    parser.add_argument(
        "--out-dir",
        default=str(Path(__file__).resolve().parents[1] / "assets" / "icons"),
        help="Output root directory for icons",
    )
    parser.add_argument(
        "--qt-renderer",
        default="",
        help="Optional path to wineverity binary supporting --export-icon <size> <path>",
    )
    args = parser.parse_args()

    out_dir = Path(args.out_dir)
    scalable_dir = out_dir / "hicolor" / "scalable" / "apps"
    scalable_dir.mkdir(parents=True, exist_ok=True)

    svg_master = out_dir / "wineverity.svg"
    svg_scalable = scalable_dir / "wineverity.svg"
    svg_master.write_text(SVG_CONTENT, encoding="utf-8")
    svg_scalable.write_text(SVG_CONTENT, encoding="utf-8")
    print(f"GENERATED SVG: {svg_master}")

    qt_renderer = Path(args.qt_renderer) if args.qt_renderer else None
    convert_bin = shutil.which("convert")
    rsvg_bin = shutil.which("rsvg-convert")

    for sz in SIZES:
        png_dir = out_dir / "hicolor" / f"{sz}x{sz}" / "apps"
        png_dir.mkdir(parents=True, exist_ok=True)
        dest = png_dir / "wineverity.png"

        if qt_renderer and qt_renderer.is_file():
            env = dict(**__import__("os").environ)
            env.setdefault("QT_QPA_PLATFORM", "offscreen")
            subprocess.run(
                [str(qt_renderer), "--export-icon", str(sz), str(dest)],
                check=True,
                env=env,
            )
        elif rsvg_bin:
            subprocess.run([rsvg_bin, "-w", str(sz), "-h", str(sz), str(svg_master), "-o", str(dest)], check=True)
        elif convert_bin:
            subprocess.run(
                [convert_bin, "-background", "none", "-density", "384", str(svg_master), "-resize", f"{sz}x{sz}", str(dest)],
                check=True,
            )
        else:
            raise RuntimeError("No icon renderer found (--qt-renderer, rsvg-convert, or ImageMagick convert)")
        print(f"GENERATED PNG ({sz}x{sz}): {dest} ({dest.stat().st_size} bytes)")

    top_png = out_dir / "wineverity.png"
    shutil.copy2(out_dir / "hicolor" / "256x256" / "apps" / "wineverity.png", top_png)
    print(f"GENERATED TOP PNG: {top_png}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
