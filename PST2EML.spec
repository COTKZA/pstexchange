# -*- mode: python ; coding: utf-8 -*-
import os

block_cipher = None

engine_bin = os.path.join('bin', 'pststream.exe')
binaries = [(engine_bin, '.')] if os.path.isfile(engine_bin) else []
fonts_dir = os.path.join('desktop', 'fonts')
datas = [(fonts_dir, os.path.join('desktop', 'fonts'))] if os.path.isdir(fonts_dir) else []

a = Analysis(
    ['pst2eml.py'],
    pathex=['.'],
    binaries=binaries,
    datas=datas,
    hiddenimports=['desktop', 'desktop.main', 'desktop.theme', 'desktop.widgets', 'desktop.engine_runner'],
    hookspath=[],
    hooksconfig={},
    runtime_hooks=[],
    excludes=['tkinter', 'matplotlib', 'numpy', 'scipy', 'pandas'],
    win_no_prefer_redirects=False,
    win_private_assemblies=False,
    cipher=block_cipher,
    noarchive=False,
)

pyz = PYZ(a.pure, a.zipped_data, cipher=block_cipher)

exe = EXE(
    pyz,
    a.scripts,
    [],
    exclude_binaries=True,
    name='PST2EML',
    debug=False,
    bootloader_ignore_signals=False,
    strip=False,
    upx=False,
    console=False,
)

coll = COLLECT(
    exe,
    a.binaries,
    a.zipfiles,
    a.datas,
    strip=False,
    upx=False,
    name='PST2EML',
)
