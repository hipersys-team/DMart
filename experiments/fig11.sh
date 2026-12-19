#!/usr/bin/env bash
# Figure 11. Short name for fig11/run.sh; every option passes through.
exec "$(cd "$(dirname "$0")" && pwd)/fig11/run.sh" "$@"
