#!/usr/bin/env python3
"""Moved: the Ghidra bridge is part of the Reverse engineering plugin that comes with the app
(plugins/gavcs.reverse-engineering/ghidra_bridge.py). This runs it, for Ghidra servers set up
before it moved (their command names ${APP_PYTHON}/ghidra_bridge.py)."""
import os
import runpy
import sys

here = os.path.dirname(os.path.abspath(__file__))
bridge = os.path.join(here, "..", "plugins", "gavcs.reverse-engineering", "ghidra_bridge.py")
sys.argv[0] = bridge
runpy.run_path(bridge, run_name="__main__")
