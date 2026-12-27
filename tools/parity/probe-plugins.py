"""Dump the loaded plugin IDs from a staged NatronRenderer (P3-D).

    NatronRenderer -t tools/parity/probe-plugins.py

Prints one line `PARITY_PLUGIN_IDS_JSON:[...]` with sorted, unique IDs, then
exits. Compare the three platforms' lists with a small script or diff; the
2026-12-25 check on the P1 macOS bundle vs the Windows zip found the only
difference was `fr.inria.openfx.RunScript` (newer openfx-io 407918b on macOS;
resolves when P1-B moves macOS to the pinned openfx-io 31ebb48 + patch).
"""
import json
import os
import sys

try:
    import NatronEngine

    ids = sorted(set(NatronEngine.natron.getPluginIDs()))
    print("PARITY_PLUGIN_IDS_JSON:" + json.dumps(ids))
except Exception as e:  # noqa: BLE001
    print("PARITY_PLUGIN_ERROR:" + repr(e))
try:
    sys.stdout.flush()
    sys.stderr.flush()
except Exception:
    pass
os._exit(0)
