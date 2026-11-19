"""Gera o executável "Inter Loki.exe" (PyInstaller, arquivo único, sem console).

Uso:        python gerar_exe.py
Requisitos: pip install pyinstaller pillow pyserial

O .exe sai nesta pasta (Firmware/interface/). Ele usa o projeto PlatformIO da pasta
acima (Firmware/) para gravar o firmware. Arquivos temporários do build ficam em build/.
"""

import subprocess
import sys
from pathlib import Path

from PIL import Image

PASTA = Path(__file__).parent
LOGO = PASTA / "Hana-Electronics_logo.png"
BUILD = PASTA / "build"
ICONE = BUILD / "icone.ico"
NOME = "Inter Loki"


def gerar_icone():
    """Centraliza o logo (largo) num quadrado transparente e salva .ico com vários tamanhos."""
    logo = Image.open(LOGO).convert("RGBA")
    logo = logo.crop(logo.getbbox())                 # tira a margem transparente
    lado = max(logo.size)
    quadrado = Image.new("RGBA", (lado, lado), (0, 0, 0, 0))
    quadrado.paste(logo, ((lado - logo.width) // 2, (lado - logo.height) // 2), logo)
    BUILD.mkdir(exist_ok=True)
    quadrado.save(ICONE, sizes=[(16, 16), (24, 24), (32, 32), (48, 48), (64, 64), (128, 128), (256, 256)])


def main():
    gerar_icone()
    sep = ";"                                         # separador do --add-data no Windows
    cmd = [
        sys.executable, "-m", "PyInstaller", "--noconfirm", "--clean",
        "--onefile", "--windowed", "--name", NOME,
        "--icon", str(ICONE),
        "--add-data", f"{LOGO}{sep}.",
        "--add-data", f"{ICONE}{sep}.",
        "--distpath", str(PASTA),
        "--workpath", str(BUILD / "work"),
        "--specpath", str(BUILD),
        str(PASTA / "inter_loki.py"),
    ]
    subprocess.run(cmd, check=True)
    print(f"\nPronto: {PASTA / (NOME + '.exe')}")


if __name__ == "__main__":
    main()
