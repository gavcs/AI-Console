"""python3 -m aiconsole_plugin check <plugin folder> [--probes]"""
import sys

from .cli import main

sys.exit(main())
