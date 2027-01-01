# SPDX-FileCopyrightText: 2026 GRASS Development Team
# SPDX-License-Identifier: GPL-2.0-or-later

"""Tests for the GIS library resource directory API."""

import ctypes
import os
import subprocess
import sys
from pathlib import Path

import pytest

from grass.lib import gis

RESOURCE_GETTERS = [
    ("GRASS_COLORSDIR", "G_colors_dir"),
    ("GRASS_DOCDIR", "G_doc_dir"),
    ("GRASS_ETCBINDIR", "G_etcbin_dir"),
    ("GRASS_ETCDIR", "G_etc_dir"),
    ("GRASS_FONTSDIR", "G_fonts_dir"),
    ("GRASS_GRAPHICSDIR", "G_graphics_dir"),
    ("GRASS_GUIRESDIR", "G_gui_resource_dir"),
    ("GRASS_GUISCRIPTDIR", "G_gui_script_dir"),
    ("GRASS_GUIWXDIR", "G_gui_wx_dir"),
    ("GRASS_LOCALEDIR", "G_locale_dir"),
    ("GRASS_MISCDIR", "G_misc_dir"),
    ("GRASS_MKDOCSDIR", "G_mkdoc_dir"),
]
ENV_ONLY = {"GRASS_GUIRESDIR", "GRASS_GUIWXDIR"}


def normalize_path(path):
    """Return the normalized bytes and release the original C allocation."""
    normalize = ctypes.CFUNCTYPE(ctypes.c_void_p, ctypes.c_char_p)(
        ctypes.cast(gis.G_normalize_path, ctypes.c_void_p).value
    )
    pointer = normalize(path)
    if pointer is None:
        return None
    try:
        return ctypes.string_at(pointer)
    finally:
        gis.G_free(pointer)


@pytest.mark.parametrize(
    ("path", "expected"),
    [
        (b"", b""),
        (b".", b"."),
        (b"..", b".."),
        (b"/", b"/"),
        (b"///", b"/"),
        (b"a//b/", b"a/b"),
        (b"a/./b", b"a/b"),
        (b"a/../b", b"b"),
        (b"a/..", b"."),
        (b"/a/..", b"/"),
        (b"/../../a", b"/a"),
        (b"a/b/../../../c", b"../c"),
        (b"../a/../..", b"../.."),
        (b".../.hidden", b".../.hidden"),
        ("/árvíz/../tűz".encode(), "/tűz".encode()),
    ],
)
@pytest.mark.skipif(os.name == "nt", reason="POSIX path semantics")
def test_normalize_posix(path, expected):
    assert normalize_path(path) == expected
    assert normalize_path(expected) == expected


@pytest.mark.parametrize(
    ("path", "expected"),
    [
        (b"", b""),
        (b"C:\\\\", b"C:\\"),
        (b"C:/a/./b", b"C:\\a\\b"),
        (b"C:\\a\\..\\b", b"C:\\b"),
        (b"C:\\a\\..", b"C:\\"),
        (b"C:\\..\\a", b"C:\\a"),
        ("C:/árvíz/../tűz".encode(), "C:\\tűz".encode()),
    ],
)
@pytest.mark.skipif(os.name != "nt", reason="Windows path semantics")
def test_normalize_windows(path, expected):
    assert normalize_path(path) == expected
    assert normalize_path(expected) == expected


@pytest.mark.skipif(os.name != "nt", reason="Windows path semantics")
def test_normalize_windows_relative():
    expected = os.path.join(Path.cwd(), "resource").encode("utf-8")
    assert normalize_path(b"a/../resource") == expected


@pytest.mark.skipif(os.name != "nt", reason="Windows UTF-8 conversion")
def test_normalize_invalid_utf8():
    assert normalize_path(b"C:/\xff") is None


def run_isolated(code, env):
    """Run C API checks without changing the pytest process environment."""
    result = subprocess.run(
        [sys.executable, "-c", code],
        env=env,
        capture_output=True,
        text=True,
        check=False,
        timeout=30,
    )
    assert result.returncode == 0, result.stdout + result.stderr


def test_config_get():
    run_isolated(
        """
import ctypes
from grass.lib import gis

get = ctypes.CFUNCTYPE(ctypes.c_char_p, ctypes.c_char_p)(
    ctypes.cast(gis.G_config_get, ctypes.c_void_p).value
)
prefix = get(b"GRASS_PREFIX_RELATIVE")
assert prefix is not None
assert get(b"GRASS_PREFIX_RELATIVE") == prefix
assert get(b"__NONEXISTENT_TEST_CONFIG_KEY__") is None
""",
        os.environ.copy(),
    )


@pytest.mark.parametrize(("key", "getter"), RESOURCE_GETTERS)
def test_resource_environment_override(key, getter):
    env = os.environ.copy()
    env[key] = "test-resource/../override"
    run_isolated(
        f"""
import ctypes
from grass.lib import gis

get = ctypes.CFUNCTYPE(ctypes.c_char_p)(
    ctypes.cast(gis.{getter}, ctypes.c_void_p).value
)
assert get() == b"test-resource/../override"
assert get() == b"test-resource/../override"
""",
        env,
    )


@pytest.mark.parametrize(("key", "getter"), RESOURCE_GETTERS)
def test_resource_without_override(key, getter):
    env = os.environ.copy()
    env.pop(key, None)
    run_isolated(
        f"""
import ctypes
import os
from grass.lib import gis

get = ctypes.CFUNCTYPE(ctypes.c_char_p)(
    ctypes.cast(gis.{getter}, ctypes.c_void_p).value
)
path = get()
if {key in ENV_ONLY!r}:
    assert path is None
else:
    config_get = ctypes.CFUNCTYPE(ctypes.c_char_p, ctypes.c_char_p)(
        ctypes.cast(gis.G_config_get, ctypes.c_void_p).value
    )
    value = config_get({key.encode()!r})
    if not value:
        assert path is None
    else:
        assert path
        assert os.path.isabs(path), path
        assert os.path.normpath(path) == path, path
        assert get() == path
""",
        env,
    )
