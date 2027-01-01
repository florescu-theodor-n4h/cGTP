#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 cGTP contributors
# Stands in for npx in the lazy start test; arguments are ignored.
exec python3 "$(dirname "$0")/fake_mcp.py"
